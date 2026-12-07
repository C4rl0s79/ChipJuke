// vgmplay - engine: PsfDecoder (IDecoder) na libupse @ 0cc4884 (GPL-2.0, pre-Neill P.E.Op.S. SPU).
// Obsluguje PlayStation 1 PSF / MINIPSF (po scaleniu .psflib w loaderze), 24 glosy Sony SPU,
// natychmiastowe wyciszanie glosow bez zaklocania stanu ADSR, przewijanie i resampling.
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include <upse-internal.h>
}

#include "vgmplay/format.hpp"
#include "vgmplay/timeline.hpp"

namespace vgmplay::engine {
namespace {

constexpr std::uint32_t kMinRate = 8000;
constexpr std::uint32_t kMaxRate = 192000;
constexpr std::uint32_t kNativeRate = 44100;
constexpr std::uint16_t kSpuVoices = 24;
constexpr float kInvInt16 = 1.0f / 32768.0f;

class PsfDecoder final : public IDecoder {
public:
    ~PsfDecoder() override { close(); }

    Result<TrackInfo> open(std::span<const std::uint8_t> raw, const DecoderConfig& cfg) override
    {
        try {
            return openImpl(raw, cfg);
        } catch (const std::bad_alloc&) {
            close();
            return makeError(ErrorCode::OutOfMemory, "out of memory in PsfDecoder::open");
        } catch (...) {
            close();
            return makeError(ErrorCode::Internal, "unexpected exception in PsfDecoder::open");
        }
    }

    Result<void> start() override
    {
        if (!ins_) return makeError(ErrorCode::InvalidArgument, "PsfDecoder not open");
        mask_ = {};
        started_ = true;
        ended_ = !tl_.infinite && pos_ >= tl_.totalFrames;
        return {};
    }

    RenderResult render(float* interleavedLR, std::uint32_t maxFrames, ScopeBlock* scope) override
    {
        RenderResult res{};
        if (scope) scope->frames = 0;
        if (!ins_ || !started_ || ended_ || maxFrames == 0) {
            res.ended = ended_;
            return res;
        }
        const std::uint32_t want = std::min<std::uint32_t>(maxFrames, cfg_.maxBlockFrames);

        if (!tl_.infinite && pos_ >= tl_.totalFrames) {
            ended_ = true;
            res.ended = true;
            return res;
        }
        std::uint32_t toProduce = want;
        if (!tl_.infinite && pos_ + toProduce > tl_.totalFrames) {
            toProduce = static_cast<std::uint32_t>(tl_.totalFrames - pos_);
        }

        if (scope) {
            scope->extraStreamCount = static_cast<std::uint8_t>(kSpuVoices);
            for (std::uint16_t ch = 0; ch < kSpuVoices; ++ch)
                scope->extraDesc[ch] = ScopeStreamDesc{0, ch, kScopeStreamAvailable};
        }

        if (cfg_.sampleRate == kNativeRate) {
            ensureNativeFrames(toProduce);
            for (std::uint32_t i = 0; i < toProduce; ++i) {
                const float l = static_cast<float>(fifo_[fifoRead_ * 2]) * kInvInt16 * volume_;
                const float r = static_cast<float>(fifo_[fifoRead_ * 2 + 1]) * kInvInt16 * volume_;
                if (scope && i < kMaxBlockFrames) {
                    const float* chRow = chanFifo_.data() + fifoRead_ * kSpuVoices;
                    for (std::uint16_t ch = 0; ch < kSpuVoices; ++ch)
                        scope->extra[ch][i] = chRow[ch];
                }
                ++fifoRead_;
                interleavedLR[i * 2] = std::clamp(l, -1.0f, 1.0f);
                interleavedLR[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
            }
            compactFifo();
        } else {
            const double step = static_cast<double>(kNativeRate) / static_cast<double>(cfg_.sampleRate);
            for (std::uint32_t i = 0; i < toProduce; ++i) {
                const std::size_t idx = static_cast<std::size_t>(resampFrac_);
                const double frac = resampFrac_ - static_cast<double>(idx);
                ensureNativeFrames(idx + 2);
                const std::size_t f0 = fifoRead_ + idx;
                const std::size_t f1 = f0 + 1;
                const float l0 = static_cast<float>(fifo_[f0 * 2]);
                const float r0 = static_cast<float>(fifo_[f0 * 2 + 1]);
                const float l1 = static_cast<float>(fifo_[f1 * 2]);
                const float r1 = static_cast<float>(fifo_[f1 * 2 + 1]);
                const float l = static_cast<float>(l0 + (l1 - l0) * frac) * kInvInt16 * volume_;
                const float r = static_cast<float>(r0 + (r1 - r0) * frac) * kInvInt16 * volume_;
                interleavedLR[i * 2] = std::clamp(l, -1.0f, 1.0f);
                interleavedLR[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
                if (scope && i < kMaxBlockFrames) {
                    const float* c0 = chanFifo_.data() + f0 * kSpuVoices;
                    const float* c1 = chanFifo_.data() + f1 * kSpuVoices;
                    const float f = static_cast<float>(frac);
                    for (std::uint16_t ch = 0; ch < kSpuVoices; ++ch)
                        scope->extra[ch][i] = c0[ch] + (c1[ch] - c0[ch]) * f;
                }
                resampFrac_ += step;
                const std::size_t consume = static_cast<std::size_t>(resampFrac_);
                if (consume > 0) {
                    fifoRead_ += consume;
                    resampFrac_ -= static_cast<double>(consume);
                }
            }
            compactFifo();
        }

        // Wygladzanie konca (quadratic fade jak w GmeDecoder / SidDecoder) i manualne fadeOut().
        for (std::uint32_t i = 0; i < toProduce; ++i) {
            float g = 1.0f;
            const SampleTime f = pos_ + i;
            if (!tl_.infinite && tl_.fadeFrames > 0 && f >= tl_.fadeStartFrame) {
                const double t = static_cast<double>(f - tl_.fadeStartFrame) /
                                 static_cast<double>(tl_.fadeFrames);
                const double rem = std::clamp(1.0 - t, 0.0, 1.0);
                g *= static_cast<float>(rem * rem);
            }
            if (manualFadeLen_ > 0) {
                if (manualFadePos_ >= manualFadeLen_) {
                    g = 0.0f;
                } else {
                    const double rem = 1.0 - static_cast<double>(manualFadePos_) /
                                                 static_cast<double>(manualFadeLen_);
                    g *= static_cast<float>(rem * rem);
                    ++manualFadePos_;
                }
            }
            interleavedLR[i * 2] *= g;
            interleavedLR[i * 2 + 1] *= g;
        }

        if (scope) {
            const std::uint32_t n = std::min<std::uint32_t>(toProduce, kMaxBlockFrames);
            for (std::uint32_t i = 0; i < n; ++i) {
                scope->masterL[i] = interleavedLR[i * 2];
                scope->masterR[i] = interleavedLR[i * 2 + 1];
            }
            scope->frames = n;
        }

        pos_ += toProduce;
        if ((!tl_.infinite && pos_ >= tl_.totalFrames) ||
            (manualFadeLen_ > 0 && manualFadePos_ >= manualFadeLen_)) {
            ended_ = true;
        }
        res.frames = toProduce;
        res.ended = ended_;
        return res;
    }

    Result<void> seek(SampleTime targetFrame) override
    {
        if (!ins_) return makeError(ErrorCode::InvalidArgument, "PsfDecoder not open");
        if (!tl_.infinite && targetFrame > tl_.totalFrames) targetFrame = tl_.totalFrames;

        if (targetFrame < pos_) {
            if (!resetEmulator())
                return makeError(ErrorCode::Internal, "failed to reset PS1 emulator for seek");
            pos_ = 0;
        }

        const SampleTime deltaOut = targetFrame - pos_;
        if (deltaOut > 0) {
            const std::uint64_t targetNative =
                (deltaOut * static_cast<std::uint64_t>(kNativeRate)) / cfg_.sampleRate;
            std::uint64_t skipped = 0;
            while (skipped < targetNative) {
                const std::size_t avail = availableNativeFrames();
                if (avail > 0) {
                    const std::size_t drop = static_cast<std::size_t>(
                        std::min<std::uint64_t>(avail, targetNative - skipped));
                    fifoRead_ += drop;
                    skipped += drop;
                    compactFifo();
                    continue;
                }
                if (!pumpNativeChunk()) {
                    break;
                }
            }
            pos_ = targetFrame;
        }

        resampFrac_ = 0.0;
        manualFadeLen_ = 0;
        manualFadePos_ = 0;
        ended_ = !tl_.infinite && pos_ >= tl_.totalFrames;
        return {};
    }

    void setMute(DeviceId device, MuteMask mask) override
    {
        if (device == 0) mask_ = mask;
    }

    void fadeOut() override
    {
        if (cfg_.fadeMs == 0) {
            ended_ = true;
            return;
        }
        manualFadeLen_ = std::max<std::uint64_t>(
            1, (static_cast<std::uint64_t>(cfg_.fadeMs) * cfg_.sampleRate) / 1000ull);
        manualFadePos_ = 0;
    }

    [[nodiscard]] SampleTime positionFrames() const override { return pos_; }
    [[nodiscard]] const ChipStateSnapshot* chipState() const override { return nullptr; }
    [[nodiscard]] std::vector<CoreInfo> availableCores(ChipType) const override { return {}; }
    [[nodiscard]] bool channelIsolatable(DeviceId, std::uint16_t) const override { return false; }

    void close() override
    {
        if (ins_) {
            upse_ps1_shutdown(ins_.get());
            ins_.reset();
        }
        exeBytes_.clear();
        fifo_.clear();
        chanFifo_.clear();
        pendingChan_.clear();
        fifoRead_ = 0;
        started_ = false;
        ended_ = false;
        pos_ = 0;
        manualFadeLen_ = 0;
        manualFadePos_ = 0;
    }

private:
    Result<TrackInfo> openImpl(std::span<const std::uint8_t> raw, const DecoderConfig& cfg)
    {
        close();
        if (cfg.sampleRate < kMinRate || cfg.sampleRate > kMaxRate)
            return makeError(ErrorCode::InvalidArgument, "sample rate out of range");
        if (cfg.maxBlockFrames == 0 || cfg.maxBlockFrames > kMaxBlockFrames)
            return makeError(ErrorCode::InvalidArgument, "maxBlockFrames out of range");
        if (cfg.subtrack != 0)
            return makeError(ErrorCode::InvalidArgument, "PSF tracks do not have subtracks");

        auto contRes = format::parsePsfContainer(raw);
        if (!contRes) return contRes.error();
        format::PsfContainer cont = std::move(contRes).value();

        if (cont.pc0 == 0)
            return makeError(ErrorCode::BadHeader, "PSF track has no executable entry point (missing _lib merge)");

        cfg_ = cfg;
        pc0_ = cont.pc0;
        gp0_ = cont.gp0;
        sp0_ = cont.sp0;
        textAddr_ = cont.textAddr;
        textSize_ = cont.textSize;
        refreshHz_ = cont.refreshHz;
        volume_ = cont.volume;
        exeBytes_ = std::move(cont.exeBytes);

        if (!resetEmulator())
            return makeError(ErrorCode::Internal, "failed to initialize libupse PS1 emulator");

        const format::GmeSubtrackInfo& st = cont.info.subtracks[0];
        tl_ = computeGmeTimeline(st, cfg_.loopCount, cfg_.sampleRate, cfg_.fadeMs, cfg_.defaultTrackSeconds);

        TrackInfo info;
        info.format = "PSF";
        info.tags = std::move(cont.info.tags);
        info.warnings = std::move(cont.info.warnings);
        info.introFrames = tl_.introFrames;
        info.loopFrames = tl_.loopFrames;
        info.totalFrames = tl_.onePassFrames;

        DeviceDesc dd;
        dd.id = 0;
        dd.type = ChipType::Unknown;
        dd.instance = 0;
        dd.name = "Sony SPU";
        dd.channelCount = kSpuVoices;
        dd.mainChannelCount = kSpuVoices;
        dd.channelNames.reserve(kSpuVoices);
        for (std::uint16_t c = 0; c < kSpuVoices; ++c) {
            dd.channelNames.push_back("Voice " + std::to_string(c + 1));
            info.layout.channels.push_back(ChannelRef{0, c});
        }
        info.layout.devices.push_back(std::move(dd));

        return info;
    }

    bool resetEmulator() noexcept
    {
        try {
            if (ins_) {
                upse_ps1_shutdown(ins_.get());
                ins_.reset();
            }
            ins_ = std::make_unique<upse_module_instance_t>();
            std::memset(ins_.get(), 0, sizeof(upse_module_instance_t));

            if (upse_ps1_init(ins_.get()) != 0) {
                ins_.reset();
                return false;
            }
            upse_ps1_reset(ins_.get(), UPSE_PSX_REV_PS1);
            upse_ps1_set_vsync(ins_.get(), static_cast<int>(refreshHz_));

            if (textSize_ > 0 && exeBytes_.size() >= 0x800u + textSize_) {
                upse_ps1_memory_load(ins_.get(), textAddr_, static_cast<s32>(textSize_),
                                     exeBytes_.data() + 0x800u);
            }

            ins_->cpustate.pc = pc0_;
            ins_->cpustate.GPR.n.gp = gp0_;
            ins_->cpustate.GPR.n.sp = sp0_;

            // Patche kompatybilnosci ripow PSF1 (CaitSith2 i NaughtyDog — jak w upse_loader_psf1.c).
            if (PSXMu32(ins_.get(), 0xbc090) == BFLIP32(0x0802f040)) {
                PSXMu32(ins_.get(), 0xbc090) = BFLIP32(0);
                PSXMu32(ins_.get(), 0xbc094) = BFLIP32(0x0802f040);
                PSXMu32(ins_.get(), 0xbc098) = BFLIP32(0);
            }
            if (PSXMu32(ins_.get(), 0x118b8) == BFLIP32(0x1060fffd)) {
                PSXMu32(ins_.get(), 0x118b8) = BFLIP32(0);
            }

            // Guard przeciwko przejsciu strumienia NOP-ow poza 2 MiB RAM (gdzie PSXM == NULL):
            // jesli ostatnie 8 B RAM (za domyslnym stosem 0x801FFF00) sa puste, wstawiamy bezpieczna petle j self; nop.
            if (PSXMu32(ins_.get(), 0x1FFFF8) == 0 && PSXMu32(ins_.get(), 0x1FFFFC) == 0) {
                PSXMu32(ins_.get(), 0x1FFFF8) = BFLIP32(0x0807FFFEu); // j 0x801FFFF8
                PSXMu32(ins_.get(), 0x1FFFFC) = BFLIP32(0x00000000u); // nop
            }

            // Wewnetrzny decay SPU zostawiamy wylaczony (0) — dlugosc i fade kontroluje timeline.
            auto* spu = static_cast<upse_spu_state_t*>(ins_->spu);
            spu->decaybegin = 0;
            spu->decayend = 0;

            fifo_.clear();
            chanFifo_.clear();
            pendingChan_.clear();
            fifoRead_ = 0;
            resampFrac_ = 0.0;
            return true;
        } catch (...) {
            if (ins_) {
                upse_ps1_shutdown(ins_.get());
                ins_.reset();
            }
            return false;
        }
    }

    [[nodiscard]] std::size_t availableNativeFrames() const noexcept
    {
        return (fifo_.size() / 2) - fifoRead_;
    }

    void compactFifo() noexcept
    {
        if (fifoRead_ == 0) return;
        const std::size_t totalFrames = fifo_.size() / 2;
        if (fifoRead_ >= totalFrames) {
            fifo_.clear();
            chanFifo_.clear();
            fifoRead_ = 0;
            return;
        }
        if (fifoRead_ >= 2048) {
            const std::size_t rem = totalFrames - fifoRead_;
            std::memmove(fifo_.data(), fifo_.data() + fifoRead_ * 2, rem * 2 * sizeof(std::int16_t));
            fifo_.resize(rem * 2);
            std::memmove(chanFifo_.data(), chanFifo_.data() + fifoRead_ * kSpuVoices,
                         rem * kSpuVoices * sizeof(float));
            chanFifo_.resize(rem * kSpuVoices);
            fifoRead_ = 0;
        }
    }

    bool pumpNativeChunk() noexcept
    {
        if (!ins_ || !ins_->spu) return false;
        auto* spu = static_cast<upse_spu_state_t*>(ins_->spu);
        std::array<int, kSpuVoices> savedL{};
        std::array<int, kSpuVoices> savedR{};
        std::array<float, kSpuVoices> chSample{};

        // Ogranicznik bezpieczenstwa przed zawieszeniem na uszkodzonych/fuzzowanych obrazach PS-X EXE.
        constexpr int kMaxStepsPerChunk = 250000;
        for (int step = 0; step < kMaxStepsPerChunk; ++step) {
            const std::uint32_t m = mask_.main;
            // Krokuj SPU maksymalnie po 768 cykli (= 1 probka @ 44100 Hz), zeby przechwytywac
            // prawdziwy, gladki przebieg 44100 Hz dla kazdego z 24 glosow (nawet po dlugim
            // przeskoku licznika w upse_ps1_counter_sleep(), bez efektu schodkow/kwadratow).
            auto* ctr = static_cast<upse_psx_counter_state_t*>(ins_->ctrstate);
            u32 pendingCycles = 0;
            if (ins_->cpustate.cycle < ctr->last)
                pendingCycles = (0xFFFFFFFFu - ctr->last) + ins_->cpustate.cycle;
            else
                pendingCycles = ins_->cpustate.cycle - ctr->last;

            int keepGoing = 1;
            if (pendingCycles >= 16u) {
                constexpr u32 kCyclesPerSample = 768u;
                while (pendingCycles >= 16u) {
                    const u32 chunk = pendingCycles > kCyclesPerSample ? kCyclesPerSample : pendingCycles;
                    if (m != 0) {
                        for (int ch = 0; ch < kSpuVoices; ++ch) {
                            if ((m >> ch) & 1u) {
                                savedL[ch] = spu->s_chan[ch].iLeftVolume;
                                savedR[ch] = spu->s_chan[ch].iRightVolume;
                                spu->s_chan[ch].iLeftVolume = 0;
                                spu->s_chan[ch].iRightVolume = 0;
                            }
                        }
                    }

                    const std::size_t prevSpuFrames =
                        static_cast<std::size_t>(spu->pS - reinterpret_cast<s16*>(spu->pSpuBuffer)) / 2u;
                    keepGoing = upse_ps1_spu_render(spu, chunk);
                    const std::size_t curSpuFrames =
                        static_cast<std::size_t>(spu->pS - reinterpret_cast<s16*>(spu->pSpuBuffer)) / 2u;

                    if (m != 0) {
                        for (int ch = 0; ch < kSpuVoices; ++ch) {
                            if ((m >> ch) & 1u) {
                                spu->s_chan[ch].iLeftVolume = savedL[ch];
                                spu->s_chan[ch].iRightVolume = savedR[ch];
                            }
                        }
                    }

                    if (curSpuFrames > prevSpuFrames) {
                        for (int ch = 0; ch < kSpuVoices; ++ch) {
                            const SPUCHAN& sc = spu->s_chan[ch];
                            float v = 0.0f;
                            if (sc.bOn != 0 && sc.bStop == 0) {
                                const int ml = (sc.sval * sc.iLeftVolume) >> 15;
                                const int mr = (sc.sval * sc.iRightVolume) >> 15;
                                v = std::clamp(static_cast<float>(ml + mr) * (0.5f * kInvInt16) * volume_, -1.0f, 1.0f);
                            }
                            chSample[static_cast<std::size_t>(ch)] = v;
                        }
                        try {
                            const std::size_t delta = curSpuFrames - prevSpuFrames;
                            const std::size_t oldSz = pendingChan_.size();
                            pendingChan_.resize(oldSz + delta * kSpuVoices);
                            for (std::size_t d = 0; d < delta; ++d) {
                                std::memcpy(pendingChan_.data() + oldSz + d * kSpuVoices,
                                            chSample.data(), kSpuVoices * sizeof(float));
                            }
                        } catch (...) {
                        }
                    }

                    pendingCycles -= chunk;
                    if (!keepGoing) break;

                    // Jesli bufor SPU jest juz gotowy do sfinalizowania, zaktualizuj ctr->last i oddaj chunk
                    // (bez przepełnienia pSpuBuffer przy bardzo dlugim skoku counter_sleep).
                    if ((reinterpret_cast<u8*>(spu->pS) - reinterpret_cast<u8*>(spu->pSpuBuffer)) > 1024) {
                        break;
                    }
                }
                ctr->last = ins_->cpustate.cycle - pendingCycles;
            }

            if (!keepGoing) return false;

            s16* samples = nullptr;
            const int rendered = upse_ps1_spu_finalize_count(spu, &samples);
            if (rendered > 0 && samples != nullptr) {
                try {
                    const std::size_t rFrames = static_cast<std::size_t>(rendered);
                    const std::size_t oldSz = fifo_.size();
                    fifo_.resize(oldSz + rFrames * 2u);
                    std::memcpy(fifo_.data() + oldSz, samples, rFrames * 2u * sizeof(std::int16_t));

                    // Zsynchronizuj chanFifo_ dokladnie do liczby klatek w fifo_.
                    pendingChan_.resize(rFrames * kSpuVoices, 0.0f);
                    const std::size_t oldChSz = chanFifo_.size();
                    chanFifo_.resize(oldChSz + rFrames * kSpuVoices);
                    std::memcpy(chanFifo_.data() + oldChSz, pendingChan_.data(),
                                rFrames * kSpuVoices * sizeof(float));
                    pendingChan_.clear();
                } catch (...) {
                    return false;
                }
                return true;
            }

            if ((ins_->cpustate.pc & 3u) != 0 || PSXM(ins_.get(), ins_->cpustate.pc) == nullptr)
                return false;
            upse_r3000_cpu_execute_block(ins_.get());
        }
        return false;
    }

    void ensureNativeFrames(std::size_t needed) noexcept
    {
        while (availableNativeFrames() < needed) {
            if (!pumpNativeChunk()) {
                try {
                    const std::size_t missing = needed - availableNativeFrames();
                    fifo_.resize(fifo_.size() + missing * 2u, 0);
                    chanFifo_.resize(chanFifo_.size() + missing * kSpuVoices, 0.0f);
                } catch (...) {
                }
                break;
            }
        }
    }

    DecoderConfig cfg_;
    std::unique_ptr<upse_module_instance_t> ins_;
    ByteBuffer exeBytes_;
    std::uint32_t pc0_ = 0;
    std::uint32_t gp0_ = 0;
    std::uint32_t sp0_ = 0x801FFF00u;
    std::uint32_t textAddr_ = 0;
    std::uint32_t textSize_ = 0;
    std::uint32_t refreshHz_ = 60;
    float volume_ = 1.0f;

    PlaybackTimeline tl_;
    MuteMask mask_;
    std::vector<std::int16_t> fifo_;
    std::vector<float> chanFifo_;
    std::vector<float> pendingChan_;
    std::size_t fifoRead_ = 0;
    double resampFrac_ = 0.0;

    SampleTime pos_ = 0;
    std::uint64_t manualFadeLen_ = 0;
    std::uint64_t manualFadePos_ = 0;
    bool started_ = false;
    bool ended_ = false;
};

} // namespace

std::unique_ptr<IDecoder> makePsfDecoder()
{
    return std::make_unique<PsfDecoder>();
}

} // namespace vgmplay::engine
