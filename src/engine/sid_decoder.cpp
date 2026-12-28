// vgmplay - engine: SidDecoder (IDecoder) na libsidplayfp + libresidfp (GPL-2.0+).
// Obsluguje Commodore 64 PSID / RSID v1..v4, 1SID / 2SID / 3SID, deterministyczny start dla
// ChannelScopeBank, natychmiastowe wyciszanie glosow 1..3 + kanalu Digi oraz przewijanie.
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

#ifndef HAVE_CXX20
#define HAVE_CXX20 1
#endif

#include <residfp/residfp.h>
#include <sidemu.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/sidbuilder.h>
#include <sidplayfp/sidplayfp.h>

#include "vgmplay/format.hpp"
#include "vgmplay/timeline.hpp"

namespace vgmplay::engine {
namespace {

constexpr std::uint32_t kMinRate = 8000;
constexpr std::uint32_t kMaxRate = 192000;
constexpr float kInvInt16 = 1.0f / 32768.0f;
constexpr unsigned int kCyclesPerStep = 4096;

// Wrapper na reSIDfp::residfp z pelnym cieniem rejestrow SID i natychmiastowym wyciszaniem glosow
// (takze w trakcie trwajacej nuty) oraz szybkim trybem cyfrowym dla zamrozonych ukladow w ChannelScopeBank.
class MuteAwareReSIDfpEmu final : public libsidplayfp::sidemu {
public:
    explicit MuteAwareReSIDfpEmu(sidbuilder* builder)
        : sidemu(builder)
    {
        // libresidfp 1.3.0: SID::Params ma niezainicjalizowane pola filterCurve6581/filterRange6581/
        // filterCurve8580/caps6581; bez jawnego ustawienia saveState()/restoreState() (przy wyciszaniu
        // glosu 3 w ChannelScopeBank) zapisuje smieci ze sterty do globalnego singletona
        // FilterModelConfig6581, co psuje filtr 6581 we wszystkich instancjach SID (takze w glownym audio).
        sid_.setFilter6581Curve(0.5);
        sid_.setFilter6581Range(0.5);
        sid_.setFilter8580Curve(0.5);
        sid_.set6581caps(reSIDfp::CAPS470);
        ref_.setFilter6581Curve(0.5);
        ref_.setFilter6581Range(0.5);
        ref_.setFilter8580Curve(0.5);
        ref_.set6581caps(reSIDfp::CAPS470);
        reset(0);
    }

    ~MuteAwareReSIDfpEmu() override
    {
        delete[] m_buffer;
    }

    void reset(std::uint8_t volume) override
    {
        m_accessClk = 0;
        std::memset(shadow_, 0, sizeof(shadow_));
        shadow_[0x18] = volume;
        slowVol_ = prevSlowVol_ = static_cast<std::uint8_t>(volume & 0x0Fu);
        haveVolWrite_ = false;
        sid_.reset();
        sid_.write(0x18, volume);
        // Po resecie cien startuje z tego samego stanu bez kopiowania (restoreState przelicza tablice FIR).
        ref_.reset();
        ref_.write(0x18, volume);
        refActive_ = (voiceMask_ & 0x04u) != 0;
        applyVoiceMask(voiceMask_);
    }

    std::uint8_t read(uint_least8_t addr) override
    {
        clock();
        const std::uint8_t reg = static_cast<std::uint8_t>(addr & 0x1Fu);
        // OSC3 / ENV3 przy wyciszonym glosie 3 z ukladu-cienia: utwor czytajacy je jako zrodlo losowosci
        // lub modulacji gra wtedy tak samo jak bez wyciszenia.
        if (refActive_ && (reg == 0x1B || reg == 0x1C)) return ref_.read(reg);
        return sid_.read(addr);
    }

    void write(uint_least8_t addr, std::uint8_t data) override
    {
        clock();
        const std::uint8_t reg = static_cast<std::uint8_t>(addr & 0x1Fu);
        shadow_[reg] = data;
        if (refActive_) ref_.write(reg, data);

        if (reg == 0x04 || reg == 0x0B || reg == 0x12) {
            const unsigned v = reg / 7u;
            if ((voiceMask_ >> v) & 1u) {
                // Zachowujemy bity Test/Ring/Sync dla modulacji sasiednich glosow, ale zerujemy Gate i fale.
                sid_.write(reg, static_cast<std::uint8_t>(data & 0x0Eu));
                return;
            }
        } else if (reg == 0x06 || reg == 0x0D || reg == 0x14) {
            const unsigned v = (reg - 0x06u) / 7u;
            if ((voiceMask_ >> v) & 1u) {
                sid_.write(reg, 0x00);
                return;
            }
        } else if (reg == 0x18) {
            // Probki Digi to szybkie zapisy $D418 (kilka kHz); rzadkie zapisy to zwykle zmiany glosnosci
            // (np. wyciszanie utworu), ktore przechodza bez zmian takze przy wyciszonym kanale Digi.
            const libsidplayfp::event_clock_t now = eventScheduler->getTime(libsidplayfp::EVENT_CLOCK_PHI1);
            const bool sampleWrite = haveVolWrite_ && (now - lastVolClk_) < kDigiWriteGapCycles;
            haveVolWrite_ = true;
            lastVolClk_ = now;
            if (!sampleWrite) {
                prevSlowVol_ = slowVol_;
                slowVol_ = static_cast<std::uint8_t>(data & 0x0Fu);
            } else if ((voiceMask_ & 0x08u) != 0) {
                // Poprzedni "rzadki" zapis byl juz pierwsza probka serii, wiec glosnosc bierzemy sprzed niego.
                const std::uint8_t held = prevSlowVol_ != 0 ? prevSlowVol_ : 0x0Fu;
                sid_.write(0x18, static_cast<std::uint8_t>((data & 0xF0u) | held));
                return;
            }
        }
        sid_.write(reg, data);
    }

    void clock() override
    {
        const libsidplayfp::event_clock_t cycles =
            eventScheduler->getTime(libsidplayfp::EVENT_CLOCK_PHI1) - m_accessClk;
        if (cycles <= 0) return;
        m_accessClk += cycles;
        if (refActive_) ref_.clockDigital(static_cast<unsigned int>(cycles));

        if (fastForward_) {
            // Przewijanie: tylko czesc cyfrowa (bez filtra i resamplera), cisza w liczbie probek z proporcji
            // zegarow. Wszystkie uklady licza tak samo, wiec Player::play dostaje rowne bufory.
            sid_.clockDigital(static_cast<unsigned int>(cycles));
            ffAcc_ += static_cast<double>(cycles);
            const int n = static_cast<int>(ffAcc_ / cyclesPerSample_);
            ffAcc_ -= static_cast<double>(n) * cyclesPerSample_;
            if (n > 0) std::memset(m_buffer + m_bufferpos, 0, static_cast<std::size_t>(n) * sizeof(short));
            m_bufferpos += n;
            return;
        }

        if (frozen_ || (voiceMask_ & 0x0Fu) == 0x0Fu) {
            // Pelna cisza ukladu: taktujemy czesc cyfrowa (OSC3/ENV3 dla C64) i wytwarzamy dokladnie tyle
            // zerowych probek, ile wyprodukowalby resampler (zachowanie lockstepu ChannelScopeBank!).
            const int produced = sid_.clock(static_cast<unsigned int>(cycles), m_buffer + m_bufferpos);
            if (produced > 0) std::memset(m_buffer + m_bufferpos, 0, static_cast<std::size_t>(produced) * sizeof(short));
            m_bufferpos += produced;
            return;
        }
        m_bufferpos += sid_.clock(static_cast<unsigned int>(cycles), m_buffer + m_bufferpos);
    }

    void sampling(float systemclock, float freq, SidConfig::sampling_method_t method) override
    {
        const reSIDfp::SamplingMethod sm =
            (method == SidConfig::RESAMPLE_INTERPOLATE) ? reSIDfp::RESAMPLE : reSIDfp::DECIMATE;
        if (!sid_.setSamplingParameters(systemclock, sm, freq)) {
            m_status = false;
            m_error = ERR_UNSUPPORTED_FREQ;
            return;
        }
        cyclesPerSample_ = static_cast<double>(systemclock) / static_cast<double>(freq);
        delete[] m_buffer;
        const int bufSize = static_cast<int>(std::ceil((freq / 1000.0f) * 25.0f)) + 64;
        m_buffer = new short[static_cast<std::size_t>(bufSize)]();
        m_status = true;
    }

    void model(SidConfig::sid_model_t m, bool digiboost) override
    {
        if (m == SidConfig::MOS8580) {
            sid_.setChipModel(reSIDfp::CSG8580);
            ref_.setChipModel(reSIDfp::CSG8580);
            sid_.input(digiboost ? -32768 : 0);
        } else {
            sid_.setChipModel(reSIDfp::MOS6581);
            ref_.setChipModel(reSIDfp::MOS6581);
            sid_.input(0);
        }
        sid_.noiseLevel(0); // brak sztucznego szumu tla, zeby wyciszone kanaly mialy zerowe RMS
        m_status = true;
    }

    void applyVoiceMask(std::uint8_t mask) noexcept
    {
        const bool voice3Muted = (mask & 0x04u) != 0;
        if (voice3Muted && !refActive_) {
            // Stan sprzed wyciszenia (zapis/odczyt stanu reSIDfp) - cien dalej liczy OSC3/ENV3 bez maskowania.
            try {
                std::vector<char> st(static_cast<std::size_t>(sid_.stateSize()));
                const int n = sid_.saveState(st.data(), static_cast<int>(st.size()));
                ref_.restoreState(st.data(), n);
                refActive_ = true;
            } catch (...) {
                refActive_ = false; // bez cienia: OSC3/ENV3 jak w libsidplayfp (z wyciszonego ukladu)
            }
        } else if (!voice3Muted) {
            refActive_ = false;
        }

        voiceMask_ = static_cast<std::uint8_t>(mask & 0x0Fu);
        for (unsigned v = 0; v < 3; ++v) {
            const std::uint8_t ctrlReg = static_cast<std::uint8_t>(v * 7u + 4u);
            const std::uint8_t srReg = static_cast<std::uint8_t>(v * 7u + 6u);
            if ((voiceMask_ >> v) & 1u) {
                sid_.write(srReg, 0x00);
                sid_.write(ctrlReg, static_cast<std::uint8_t>(shadow_[ctrlReg] & 0x0Eu));
            } else {
                sid_.write(srReg, shadow_[srReg]);
                sid_.write(ctrlReg, shadow_[ctrlReg]);
            }
        }
        // Glosnosc zawsze ostatnia zapisana; trwajaca seria probek Digi poprawi ja przy nastepnym zapisie.
        sid_.write(0x18, shadow_[0x18]);
    }

    void setFrozen(bool f) noexcept { frozen_ = f; }

    void setFastForward(bool on) noexcept
    {
        fastForward_ = on;
        ffAcc_ = 0.0;
    }

private:
    // Odstep zapisow $D418 ponizej ~2 ms (500 Hz) traktujemy jako probki Digi; zmiany glosnosci
    // (takze w odtwarzaczach multispeed do 8x) sa rzadsze.
    static constexpr libsidplayfp::event_clock_t kDigiWriteGapCycles = 2000;

    reSIDfp::residfp sid_;
    reSIDfp::residfp ref_;          // cien do odczytu OSC3/ENV3, aktywny tylko przy wyciszonym glosie 3
    std::uint8_t shadow_[32] = {};
    std::uint8_t voiceMask_ = 0;
    std::uint8_t slowVol_ = 0x0F;     // glosnosc z ostatniego rzadkiego zapisu $D418
    std::uint8_t prevSlowVol_ = 0x0F; // ... i z poprzedniego
    libsidplayfp::event_clock_t lastVolClk_ = 0;
    bool haveVolWrite_ = false;
    bool refActive_ = false;
    bool frozen_ = false;
    bool fastForward_ = false;
    double cyclesPerSample_ = 22.3;
    double ffAcc_ = 0.0;
};

class MuteAwareSidBuilder final : public sidbuilder {
public:
    MuteAwareSidBuilder() : sidbuilder("ChipJuke-reSIDfp") {}
    ~MuteAwareSidBuilder() override { remove(); }

    MuteAwareReSIDfpEmu* emuAt(std::size_t idx) const noexcept
    {
        return idx < emus_.size() ? emus_[idx] : nullptr;
    }

    void resetTracking() noexcept { emus_.clear(); }

    const char* getCredits() const override { return "reSIDfp 1.3 (GPL-2.0+)"; }

protected:
    libsidplayfp::sidemu* create() override
    {
        auto* e = new MuteAwareReSIDfpEmu(this);
        emus_.push_back(e);
        return e;
    }

private:
    std::vector<MuteAwareReSIDfpEmu*> emus_;
};

class SidDecoder final : public IDecoder {
public:
    SidDecoder() = default;
    ~SidDecoder() override { closeImpl(); }

    Result<TrackInfo> open(std::span<const std::uint8_t> raw, const DecoderConfig& cfg) override
    {
        closeImpl();
        try {
            return openImpl(raw, cfg);
        } catch (const std::bad_alloc&) {
            closeImpl();
            return makeError(ErrorCode::OutOfMemory, "out of memory opening SID track");
        } catch (const std::exception& e) {
            closeImpl();
            return makeError(ErrorCode::DecoderFailure, std::string("exception opening SID track: ") + e.what());
        }
    }

    Result<void> start() override
    {
        if (!player_ || !tune_)
            return makeError(ErrorCode::InvalidArgument, "start() before open()");
        if (started_) return {};
        started_ = true;
        pos_ = 0;
        ended_ = false;
        fifoHead_ = 0;
        fifoL_.clear();
        fifoR_.clear();
        for (std::size_t i = 0; i < sidCount_; ++i) {
            masks_[i] = MuteMask{};
            frozen_[i] = false;
            applySidState(i);
        }
        return {};
    }

    RenderResult render(float* out, std::uint32_t maxFrames, ScopeBlock* scope) override
    {
        RenderResult res;
        if (!started_ || ended_ || !out || maxFrames == 0) {
            res.ended = ended_;
            return res;
        }
        const std::uint32_t cap = std::min(maxFrames, cfg_.maxBlockFrames);
        const std::uint32_t want = tl_.infinite
            ? cap
            : static_cast<std::uint32_t>(std::min<SampleTime>(
                  cap, tl_.totalFrames > pos_ ? tl_.totalFrames - pos_ : 0));
        if (want == 0) {
            ended_ = true;
            res.ended = true;
            return res;
        }

        try {
            while (fifoAvailable() < want && !halted_) {
                if (!stepEmulation()) {
                    halted_ = true;
                    break;
                }
            }

            const std::size_t avail = fifoAvailable();
            const std::uint32_t copyN = static_cast<std::uint32_t>(std::min<std::size_t>(want, avail));
            for (std::uint32_t i = 0; i < copyN; ++i) {
                float l = fifoL_[fifoHead_ + i];
                float r = fifoR_[fifoHead_ + i];
                const float g = envelopeGain(pos_ + i);
                l *= g;
                r *= g;
                out[2 * i + 0] = l;
                out[2 * i + 1] = r;
                if (scope) {
                    scope->masterL[i] = l;
                    scope->masterR[i] = r;
                }
            }
            fifoHead_ += copyN;
            compactFifoIfNeeded();

            // Jesli CPU 6510 zatrzymal sie wczesniej (instrukcja HLT), dopelniamy zerami do tl_.totalFrames,
            // by ChannelScopeBank zachowal dokladny lockstep klatek.
            for (std::uint32_t i = copyN; i < want; ++i) {
                out[2 * i + 0] = 0.0f;
                out[2 * i + 1] = 0.0f;
                if (scope) {
                    scope->masterL[i] = 0.0f;
                    scope->masterR[i] = 0.0f;
                }
            }

            if (scope) {
                scope->frames = want;
                scope->extraStreamCount = 0;
            }
            pos_ += want;
            res.frames = want;
            if (!tl_.infinite && pos_ >= tl_.totalFrames) {
                ended_ = true;
                res.ended = true;
            }
        } catch (const std::bad_alloc&) {
            ended_ = true;
            res.ended = true;
            lastError_ = "out of memory in SidDecoder::render";
        } catch (const std::exception& e) {
            ended_ = true;
            res.ended = true;
            lastError_ = std::string("exception in SidDecoder::render: ") + e.what();
        }
        return res;
    }

    Result<void> seek(SampleTime frame) override
    {
        if (!started_ || !player_)
            return makeError(ErrorCode::InvalidArgument, "seek() before start()");
        try {
            const SampleTime target = tl_.infinite ? frame : std::min(frame, tl_.totalFrames);
            SampleTime cur = 0;
            if (target >= pos_) {
                // Do przodu: bez resetu C64, najpierw zuzywamy probki juz policzone w FIFO.
                const std::size_t fromFifo =
                    static_cast<std::size_t>(std::min<SampleTime>(target - pos_, fifoAvailable()));
                fifoHead_ += fromFifo;
                compactFifoIfNeeded();
                cur = pos_ + fromFifo;
            } else {
                if (!player_->reset())
                    return makeError(ErrorCode::DecoderFailure, std::string("libsidplayfp reset failed: ") + player_->error());
                player_->buffers(sidBufs_);
                fifoHead_ = 0;
                fifoL_.clear();
                fifoR_.clear();
                halted_ = false;
                for (std::size_t i = 0; i < sidCount_; ++i) applySidState(i);
            }

            // Szybki przebieg do zadanej probki bez toru analogowego (clockDigital), z pelna emulacja
            // ~2048 probek przed celem dla ustabilizowania filtra analogowego reSIDfp.
            const SampleTime warmFrames = 2048;
            const SampleTime fastUntil = target > warmFrames ? (target - warmFrames) : 0;

            bool unfroze = cur >= fastUntil;
            setFastForwardAll(!unfroze);

            while (cur < target && !halted_) {
                if (!unfroze && cur >= fastUntil) {
                    setFastForwardAll(false);
                    unfroze = true;
                }
                const int produced = player_->play(kCyclesPerStep);
                if (produced <= 0) {
                    halted_ = true;
                    break;
                }
                const SampleTime nextCur = cur + static_cast<SampleTime>(produced);
                if (nextCur > target) {
                    const int keepOffset = static_cast<int>(target - cur);
                    appendMixedSamples(keepOffset, produced - keepOffset);
                }
                cur = std::min(nextCur, target);
            }
            if (!unfroze) setFastForwardAll(false);

            pos_ = target;
            ended_ = (!tl_.infinite && pos_ >= tl_.totalFrames);
            return {};
        } catch (const std::bad_alloc&) {
            setFastForwardAll(false);
            return makeError(ErrorCode::OutOfMemory, "out of memory in SidDecoder::seek");
        } catch (const std::exception& e) {
            setFastForwardAll(false);
            return makeError(ErrorCode::DecoderFailure, std::string("exception in SidDecoder::seek: ") + e.what());
        }
    }

    // Kopie oscyloskopow przewijaja sie porcjami po 1 s (seek do przodu jest przyrostowy), zeby nie
    // blokowac watku silnika na sekundy przy dalekiej pozycji.
    SampleTime maxSyncSeekFrames() const override { return cfg_.sampleRate; }

    void fadeOut() override
    {
        // Jak GmeDecoder: wyciszenie konczy utwor (takze przy nieskonczonej petli).
        if (!started_ || ended_) return;
        const std::uint64_t fade = msToFrames(cfg_.fadeMs, cfg_.sampleRate);
        tl_.infinite = false;
        tl_.fadeStartFrame = pos_;
        tl_.fadeFrames = fade;
        tl_.totalFrames = pos_ + fade;
    }

    void setMute(DeviceId device, MuteMask mask) override
    {
        if (device >= sidCount_) return;
        masks_[device] = mask;
        applySidState(device);
    }

    bool channelIsolatable(DeviceId device, std::uint16_t channel) const override
    {
        return started_ && device < sidCount_ && channel < 4;
    }

    void setDeviceFrozen(DeviceId device, bool frozen) override
    {
        if (device >= sidCount_) return;
        frozen_[device] = frozen;
        applySidState(device);
    }

    SampleTime positionFrames() const override { return pos_; }
    const ChipStateSnapshot* chipState() const override { return nullptr; }
    std::vector<CoreInfo> availableCores(ChipType) const override { return {}; }
    void close() override { closeImpl(); }

    std::optional<Error> takeLastError() override
    {
        if (lastError_.empty()) return std::nullopt;
        Error e = makeError(ErrorCode::DecoderFailure, std::move(lastError_));
        lastError_.clear();
        return e;
    }

private:
    void closeImpl() noexcept
    {
        player_.reset();
        builder_.reset();
        tune_.reset();
        sidBufs_[0] = sidBufs_[1] = sidBufs_[2] = nullptr;
        sidCount_ = 0;
        fifoHead_ = 0;
        fifoL_.clear();
        fifoR_.clear();
        started_ = false;
        ended_ = false;
        halted_ = false;
        pos_ = 0;
        lastError_.clear();
    }

    [[nodiscard]] std::size_t fifoAvailable() const noexcept
    {
        return fifoL_.size() - fifoHead_;
    }

    void compactFifoIfNeeded()
    {
        if (fifoHead_ >= 4096) {
            fifoL_.erase(fifoL_.begin(), fifoL_.begin() + static_cast<std::ptrdiff_t>(fifoHead_));
            fifoR_.erase(fifoR_.begin(), fifoR_.begin() + static_cast<std::ptrdiff_t>(fifoHead_));
            fifoHead_ = 0;
        }
    }

    void setFastForwardAll(bool on) noexcept
    {
        if (!builder_) return;
        for (std::size_t i = 0; i < sidCount_; ++i) {
            if (auto* e = builder_->emuAt(i)) e->setFastForward(on);
        }
    }

    void applySidState(std::size_t idx) noexcept
    {
        if (!builder_) return;
        if (auto* e = builder_->emuAt(idx)) {
            e->setFrozen(frozen_[idx]);
            e->applyVoiceMask(static_cast<std::uint8_t>(masks_[idx].main & 0x0Fu));
        }
    }

    [[nodiscard]] float envelopeGain(SampleTime frame) const noexcept
    {
        if (tl_.infinite || tl_.fadeFrames == 0 || frame < tl_.fadeStartFrame) return 1.0f;
        const std::uint64_t into = frame - tl_.fadeStartFrame;
        if (into >= tl_.fadeFrames) return 0.0f;
        const float rem = static_cast<float>(tl_.fadeFrames - into) / static_cast<float>(tl_.fadeFrames);
        return rem * rem;
    }

    bool stepEmulation()
    {
        const int produced = player_->play(kCyclesPerStep);
        if (produced <= 0) return false;
        appendMixedSamples(0, produced);
        return true;
    }

    void appendMixedSamples(int offset, int count)
    {
        if (count <= 0) return;
        fifoL_.reserve(fifoL_.size() + static_cast<std::size_t>(count));
        fifoR_.reserve(fifoR_.size() + static_cast<std::size_t>(count));

        if (sidCount_ == 1) {
            const short* b0 = sidBufs_[0] + offset;
            for (int i = 0; i < count; ++i) {
                const float s = static_cast<float>(b0[i]) * kInvInt16;
                fifoL_.push_back(s);
                fifoR_.push_back(s);
            }
        } else if (sidCount_ == 2) {
            const short* b0 = sidBufs_[0] + offset;
            const short* b1 = sidBufs_[1] + offset;
            for (int i = 0; i < count; ++i) {
                const float s0 = static_cast<float>(b0[i]) * kInvInt16;
                const float s1 = static_cast<float>(b1[i]) * kInvInt16;
                fifoL_.push_back(std::clamp(0.75f * s0 + 0.25f * s1, -1.0f, 1.0f));
                fifoR_.push_back(std::clamp(0.25f * s0 + 0.75f * s1, -1.0f, 1.0f));
            }
        } else {
            const short* b0 = sidBufs_[0] + offset;
            const short* b1 = sidBufs_[1] + offset;
            const short* b2 = sidBufs_[2] + offset;
            for (int i = 0; i < count; ++i) {
                const float s0 = static_cast<float>(b0[i]) * kInvInt16;
                const float s1 = static_cast<float>(b1[i]) * kInvInt16;
                const float s2 = static_cast<float>(b2[i]) * kInvInt16;
                fifoL_.push_back(std::clamp(0.65f * s0 + 0.45f * s1 + 0.15f * s2, -1.0f, 1.0f));
                fifoR_.push_back(std::clamp(0.15f * s0 + 0.45f * s1 + 0.65f * s2, -1.0f, 1.0f));
            }
        }
    }

    Result<TrackInfo> openImpl(std::span<const std::uint8_t> raw, const DecoderConfig& cfg)
    {
        if (cfg.sampleRate < kMinRate || cfg.sampleRate > kMaxRate)
            return makeError(ErrorCode::InvalidArgument, "unsupported SID output sample rate");

        auto shRes = format::parseSidHeader(raw);
        if (!shRes) return shRes.error();
        format::GmeHeaderInfo sh = std::move(shRes).value();

        cfg_ = cfg;
        if (cfg_.maxBlockFrames == 0 || cfg_.maxBlockFrames > kMaxBlockFrames)
            cfg_.maxBlockFrames = kMaxBlockFrames;
        if (cfg_.subtrack >= sh.trackCount)
            return makeError(ErrorCode::InvalidArgument, "SID subtrack index out of range");

        tune_ = std::make_unique<SidTune>(raw.data(), static_cast<uint_least32_t>(raw.size()));
        if (!tune_->getStatus())
            return makeError(ErrorCode::BadHeader, std::string("SidTune rejected file: ") + tune_->statusString());
        // SidTune::selectSong przyjmuje indeks 1-based!
        tune_->selectSong(static_cast<unsigned int>(cfg_.subtrack) + 1u);

        const SidTuneInfo* ti = tune_->getInfo();
        if (!ti) return makeError(ErrorCode::DecoderFailure, "SidTune::getInfo returned null");

        builder_ = std::make_unique<MuteAwareSidBuilder>();

        player_ = std::make_unique<sidplayfp>();
        SidConfig sidCfg = player_->config();
        sidCfg.frequency = cfg_.sampleRate;
        sidCfg.samplingMethod = SidConfig::RESAMPLE_INTERPOLATE;
        sidCfg.defaultC64Model = SidConfig::PAL;
        sidCfg.defaultSidModel = SidConfig::MOS6581;
        sidCfg.digiBoost = false;
        sidCfg.sidEmulation = builder_.get();
        // Deterministyczny start zasilania C64: wymagany dla lockstepu kopii w ChannelScopeBank!
        sidCfg.powerOnDelay = 0;

        if (!player_->config(sidCfg))
            return makeError(ErrorCode::DecoderFailure, std::string("sidplayfp::config failed: ") + player_->error());
        builder_->resetTracking();
        if (!player_->load(tune_.get()))
            return makeError(ErrorCode::DecoderFailure, std::string("sidplayfp::load failed: ") + player_->error());

        sidCount_ = std::clamp<std::size_t>(player_->installedSIDs(), 1u, 3u);
        player_->buffers(sidBufs_);

        TrackInfo info;
        info.format = sh.formatLabel.empty() ? "SID" : sh.formatLabel;
        info.tags = sh.tags;
        info.warnings = sh.warnings;
        if (sh.trackCount > 1 && !info.tags.gameEn.empty()) {
            info.tags.trackEn = info.tags.gameEn + " #" + std::to_string(static_cast<unsigned>(cfg_.subtrack) + 1u);
            info.tags.present = true;
        }

        const format::GmeSubtrackInfo& st = sh.subtracks[cfg_.subtrack];
        tl_ = computeGmeTimeline(st, cfg_.loopCount, cfg_.sampleRate, cfg_.fadeMs, cfg_.defaultTrackSeconds);
        info.introFrames = tl_.introFrames;
        info.loopFrames = tl_.loopFrames;
        info.totalFrames = tl_.onePassFrames;

        static const char* const kChNames[4] = {"Voice 1", "Voice 2", "Voice 3", "Digi"};
        for (std::size_t s = 0; s < sidCount_; ++s) {
            const auto mdl = ti->sidModel(static_cast<unsigned int>(s));
            std::string baseName = (mdl == SidTuneInfo::SIDMODEL_8580) ? "CSG 8580 SID" : "MOS 6581 SID";
            if (sidCount_ > 1) baseName += " #" + std::to_string(s + 1u);

            DeviceDesc dd;
            dd.id = static_cast<DeviceId>(s);
            dd.type = ChipType::Unknown;
            dd.instance = static_cast<std::uint8_t>(s);
            dd.name = std::move(baseName);
            dd.channelCount = 4;
            dd.mainChannelCount = 4;
            for (std::uint16_t c = 0; c < 4; ++c) {
                dd.channelNames.emplace_back(kChNames[c]);
                info.layout.channels.push_back(ChannelRef{static_cast<DeviceId>(s), c});
            }
            info.layout.devices.push_back(std::move(dd));
        }

        return info;
    }

    DecoderConfig cfg_;
    std::unique_ptr<SidTune> tune_;
    std::unique_ptr<MuteAwareSidBuilder> builder_;
    std::unique_ptr<sidplayfp> player_;
    short* sidBufs_[3] = {};
    std::size_t sidCount_ = 0;
    MuteMask masks_[3] = {};
    bool frozen_[3] = {};
    PlaybackTimeline tl_;
    std::vector<float> fifoL_;
    std::vector<float> fifoR_;
    std::size_t fifoHead_ = 0;
    SampleTime pos_ = 0;
    std::string lastError_;
    bool started_ = false;
    bool ended_ = false;
    bool halted_ = false;
};

} // namespace

std::unique_ptr<IDecoder> makeSidDecoder()
{
    return std::make_unique<SidDecoder>();
}

} // namespace vgmplay::engine
