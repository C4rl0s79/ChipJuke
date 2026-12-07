// vgmplay - chipstate: budowanie wzorca trackera dla PlayStation 1 PSF (24 glosy Sony SPU).
// Przebieg offline instancji upse_module_instance_t z probkowaniem s_chan[0..23] co rowTicks.
#include "vgmplay/chipstate.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>

extern "C" {
#include <upse-internal.h>
}
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

namespace vgmplay::chipstate {
namespace {

constexpr std::uint16_t kSpuVoices = 24;
constexpr std::uint64_t kMaxPsfPatternSeconds = 600; // maks. 10 min skanu offline w workerze
constexpr std::uint8_t kEffNoise = static_cast<std::uint8_t>('N' - 'A' + 10);
constexpr std::uint8_t kEffFMod = static_cast<std::uint8_t>('F' - 'A' + 10);

[[nodiscard]] std::int16_t spuPitchToMidi(int rawPitch) noexcept
{
    if (rawPitch <= 0) return kNoteNone;
    // W Sony SPU pitch = 0x1000 (4096) oznacza 1.0x (44100 Hz) -> mapujemy na C-4 (MIDI 60).
    const double semis = 12.0 * std::log2(static_cast<double>(rawPitch) / 4096.0);
    const long midi = std::lround(60.0 + semis);
    if (midi < 0) return 0;
    if (midi > 127) return 127;
    return static_cast<std::int16_t>(midi);
}

[[nodiscard]] std::uint8_t spuVolumeToTracker(int leftVol, int rightVol) noexcept
{
    const int peak = std::max(std::abs(leftVol), std::abs(rightVol));
    if (peak <= 0) return 0;
    // W libupse iLeftVolume/iRightVolume miesci sie typowo w 0..16384 (0x4000).
    const int scaled = (peak * 64 + 8192) / 16384;
    return static_cast<std::uint8_t>(std::clamp(scaled, 1, 64));
}

struct VoicePrev {
    bool active = false;
    std::int16_t note = kNoteNone;
    std::uint8_t vol = kValueNone;
    std::uint32_t startAddr = 0xFFFFFFFFu;
    int lastPitch = 0;
};

} // namespace

Result<Pattern> buildPsfPattern(std::span<const std::uint8_t> raw,
                                const format::GmeHeaderInfo& psfInfo,
                                std::uint16_t subtrack,
                                const PatternOptions& options)
{
    try {
        if (subtrack != 0)
            return makeError(ErrorCode::InvalidArgument, "PSF tracks do not have subtracks");
        if (options.rowTicks == 0)
            return makeError(ErrorCode::InvalidArgument, "rowTicks must be > 0");

        auto contRes = format::parsePsfContainer(raw);
        if (!contRes) return contRes.error();
        const format::PsfContainer& cont = contRes.value();
        if (cont.pc0 == 0)
            return makeError(ErrorCode::BadHeader, "PSF track has no executable entry point (missing _lib merge)");

        std::uint64_t durMs = format::kDefaultGmeDurationMs;
        if (!psfInfo.subtracks.empty() && psfInfo.subtracks[0].hasLength && psfInfo.subtracks[0].durationMs > 0)
            durMs = psfInfo.subtracks[0].durationMs;
        else if (!cont.info.subtracks.empty() && cont.info.subtracks[0].hasLength && cont.info.subtracks[0].durationMs > 0)
            durMs = cont.info.subtracks[0].durationMs;

        const std::uint64_t maxDurMs = kMaxPsfPatternSeconds * 1000ull;
        bool clamped = false;
        if (durMs > maxDurMs) {
            durMs = maxDurMs;
            clamped = true;
        }

        const std::uint64_t totalTicks =
            (durMs / 1000ull) * format::kVgmSampleRate +
            (durMs % 1000ull) * format::kVgmSampleRate / 1000ull;
        std::uint64_t rows = std::max<std::uint64_t>(1, (totalTicks + options.rowTicks - 1) / options.rowTicks);
        if (rows > options.maxRows) {
            rows = options.maxRows;
            clamped = true;
        }

        // Inicjalizacja instancji PS1 (wylacznie lokalna, zwalniana przez RAII).
        struct UpseGuard {
            std::unique_ptr<upse_module_instance_t> ins;
            ~UpseGuard()
            {
                if (ins) upse_ps1_shutdown(ins.get());
            }
        } guard;

        guard.ins = std::make_unique<upse_module_instance_t>();
        std::memset(guard.ins.get(), 0, sizeof(upse_module_instance_t));
        if (upse_ps1_init(guard.ins.get()) != 0) {
            guard.ins.reset();
            return makeError(ErrorCode::Internal, "failed to initialize libupse for PSF pattern");
        }
        upse_ps1_reset(guard.ins.get(), UPSE_PSX_REV_PS1);
        upse_ps1_set_vsync(guard.ins.get(), static_cast<int>(cont.refreshHz));

        if (cont.textSize > 0 && cont.exeBytes.size() >= 0x800u + cont.textSize) {
            upse_ps1_memory_load(guard.ins.get(), cont.textAddr, static_cast<s32>(cont.textSize),
                                 const_cast<unsigned char*>(cont.exeBytes.data() + 0x800u));
        }

        guard.ins->cpustate.pc = cont.pc0;
        guard.ins->cpustate.GPR.n.gp = cont.gp0;
        guard.ins->cpustate.GPR.n.sp = cont.sp0;

        if (PSXMu32(guard.ins.get(), 0xbc090) == BFLIP32(0x0802f040)) {
            PSXMu32(guard.ins.get(), 0xbc090) = BFLIP32(0);
            PSXMu32(guard.ins.get(), 0xbc094) = BFLIP32(0x0802f040);
            PSXMu32(guard.ins.get(), 0xbc098) = BFLIP32(0);
        }
        if (PSXMu32(guard.ins.get(), 0x118b8) == BFLIP32(0x1060fffd)) {
            PSXMu32(guard.ins.get(), 0x118b8) = BFLIP32(0);
        }
        if (PSXMu32(guard.ins.get(), 0x1FFFF8) == 0 && PSXMu32(guard.ins.get(), 0x1FFFFC) == 0) {
            PSXMu32(guard.ins.get(), 0x1FFFF8) = BFLIP32(0x0807FFFEu); // j 0x801FFFF8
            PSXMu32(guard.ins.get(), 0x1FFFFC) = BFLIP32(0x00000000u); // nop
        }
        auto* spu = static_cast<upse_spu_state_t*>(guard.ins->spu);
        spu->decaybegin = 0;
        spu->decayend = 0;

        Pattern pat;
        pat.rowTicks = options.rowTicks;
        pat.rowCount = rows;
        pat.channels.reserve(kSpuVoices);
        for (std::uint16_t c = 0; c < kSpuVoices; ++c) {
            PatternChannel ch;
            ch.type = ChipType::Unknown;
            ch.instance = 0;
            ch.channelIdx = c;
            ch.name = "SPU " + std::to_string(c + 1);
            ch.decoded = true;
            pat.channels.push_back(std::move(ch));
        }
        pat.cells.resize(static_cast<std::size_t>(rows) * kSpuVoices);
        if (clamped) {
            pat.warnings.push_back({WarningCode::Other, kNoOffset, "PSF pattern truncated to length limit"});
        }

        std::array<VoicePrev, kSpuVoices> prev{};
        std::unordered_map<std::uint32_t, std::uint8_t> instMap;
        std::uint8_t nextInst = 1;

        std::uint64_t producedSamples = 0;

        for (std::uint64_t r = 0; r < rows; ++r) {
            const std::uint64_t targetSamples = (r + 1) * options.rowTicks;
            constexpr int kMaxStepsPerRow = 100000;
            int steps = 0;
            while (producedSamples < targetSamples && steps < kMaxStepsPerRow) {
                ++steps;
                if (!upse_ps1_counter_run(guard.ins.get())) break;
                s16* buf = nullptr;
                const int got = upse_ps1_spu_finalize_count(spu, &buf);
                if (got > 0 && buf != nullptr) {
                    producedSamples += static_cast<std::uint64_t>(got);
                }
                if ((guard.ins->cpustate.pc & 3u) != 0 || PSXM(guard.ins.get(), guard.ins->cpustate.pc) == nullptr)
                    break;
                upse_r3000_cpu_execute_block(guard.ins.get());
            }

            Cell* rowCells = pat.cells.data() + static_cast<std::size_t>(r) * kSpuVoices;
            for (std::uint16_t c = 0; c < kSpuVoices; ++c) {
                const SPUCHAN& sc = spu->s_chan[c];
                VoicePrev& vp = prev[c];
                const bool active = (sc.bOn != 0) && (sc.bStop == 0);
                const std::int16_t note = active ? spuPitchToMidi(sc.iRawPitch) : kNoteNone;
                const std::uint8_t vol = active ? spuVolumeToTracker(sc.iLeftVolume, sc.iRightVolume) : 0;

                std::uint32_t startAddr = 0;
                if (sc.pStart >= spu->spuMemC) {
                    startAddr = static_cast<std::uint32_t>(sc.pStart - spu->spuMemC);
                }

                Cell& cell = rowCells[c];
                if (active) {
                    const bool retrigger = !vp.active ||
                                           startAddr != vp.startAddr ||
                                           (note != kNoteNone && note != vp.note);
                    if (retrigger) {
                        cell.note = note;
                        auto it = instMap.find(startAddr);
                        if (it == instMap.end()) {
                            const std::uint8_t id = nextInst;
                            if (nextInst < 254) ++nextInst;
                            it = instMap.emplace(startAddr, id).first;
                        }
                        cell.instrument = it->second;
                        cell.volume = vol;
                    } else if (vol != vp.vol) {
                        cell.volume = vol;
                    }
                    if (sc.bNoise) {
                        cell.effect = kEffNoise;
                        cell.effectParam = 1;
                    } else if (sc.bFMod == 1) {
                        cell.effect = kEffFMod;
                        cell.effectParam = 1;
                    }
                    vp.active = true;
                    vp.note = note;
                    vp.vol = vol;
                    vp.startAddr = startAddr;
                    vp.lastPitch = sc.iRawPitch;
                } else if (vp.active) {
                    cell.note = kNoteOff;
                    vp.active = false;
                    vp.note = kNoteNone;
                    vp.vol = 0;
                }
            }
        }

        return pat;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while building PSF pattern");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in buildPsfPattern");
    }
}

} // namespace vgmplay::chipstate
