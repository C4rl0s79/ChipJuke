// vgmplay - modul chipstate: budowa wzorca (nuty, fale, glosnosci, efekty) dla Commodore 64 SID.
// Przebieg offline libsidplayfp + SIDLiteBuilder (szybka sciezka bez kosztu sinc-resamplera) z
// probkowaniem rejestrow $D400..$D418 kazdego zainstalowanego ukladu SID.
#include "vgmplay/chipstate.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/builders/sidlite.h>
#include <sidplayfp/sidplayfp.h>

namespace vgmplay::chipstate {
namespace {

constexpr std::uint32_t kTickRate = format::kVgmSampleRate; // 44100 Hz

// Czestotliwosc oscylatora SID: f_out = freq_reg * f_clk / 16777216.0.
[[nodiscard]] std::int16_t sidFreqToMidi(std::uint16_t freqReg, double clockHz) noexcept
{
    if (freqReg == 0 || clockHz <= 0.0) return kNoteNone;
    const double hz = static_cast<double>(freqReg) * clockHz / 16777216.0;
    if (hz < 16.0 || hz > 16000.0) return kNoteNone;
    const int midi = static_cast<int>(std::lround(69.0 + 12.0 * std::log2(hz / 440.0)));
    return static_cast<std::int16_t>(std::clamp(midi, 0, 120));
}

struct VoiceTracker {
    bool prevGate = false;
    std::int16_t activeNote = kNoteNone;
    std::uint8_t activeInst = kValueNone;
    std::uint8_t activeVol = kValueNone;
};

} // namespace

Result<Pattern> buildSidPattern(std::span<const std::uint8_t> raw,
                                const format::GmeHeaderInfo& sidInfo,
                                std::uint16_t subtrack,
                                const PatternOptions& options)
{
    try {
        if (sidInfo.format != format::TrackFormat::Sid || subtrack >= sidInfo.trackCount)
            return makeError(ErrorCode::InvalidArgument, "invalid SID pattern parameters");

        auto check = format::parseSidHeader(raw);
        if (!check) return check.error();

        SidTune tune(raw.data(), static_cast<uint_least32_t>(raw.size()));
        if (!tune.getStatus())
            return makeError(ErrorCode::BadHeader, tune.statusString());
        tune.selectSong(static_cast<unsigned int>(subtrack) + 1u);

        const SidTuneInfo* ti = tune.getInfo();
        if (!ti) return makeError(ErrorCode::DecoderFailure, "SidTune::getInfo returned null");

        SIDLiteBuilder builder("ChipJuke-PatternSID");

        sidplayfp player;
        SidConfig cfg = player.config();
        cfg.frequency = kTickRate;
        cfg.samplingMethod = SidConfig::INTERPOLATE;
        cfg.defaultC64Model = SidConfig::PAL;
        cfg.defaultSidModel = SidConfig::MOS6581;
        cfg.sidEmulation = &builder;
        cfg.powerOnDelay = 0;

        if (!player.config(cfg) || !player.load(&tune))
            return makeError(ErrorCode::DecoderFailure, player.error());

        const std::size_t sidCount = std::clamp<std::size_t>(player.installedSIDs(), 1u, 3u);
        const bool isNtsc = (ti->clockSpeed() == SidTuneInfo::CLOCK_NTSC);
        const double clockHz = isNtsc ? 1022730.0 : 985248.0;

        const std::uint32_t rowTicks = std::clamp<std::uint32_t>(options.rowTicks ? options.rowTicks : 2205u, 64u, kTickRate);
        const std::uint64_t durMs = (subtrack < sidInfo.subtracks.size() && sidInfo.subtracks[subtrack].hasLength)
                                        ? sidInfo.subtracks[subtrack].durationMs
                                        : format::kDefaultGmeDurationMs;
        const std::uint64_t totalTicks = durMs * kTickRate / 1000ull;
        std::uint64_t totalRows = std::max<std::uint64_t>(1, (totalTicks + rowTicks - 1u) / rowTicks);

        Pattern pat;
        pat.rowTicks = rowTicks;
        if (options.maxRows > 0 && totalRows > options.maxRows) {
            totalRows = options.maxRows;
            pat.warnings.push_back({WarningCode::LimitReached, kNoOffset, "SID pattern truncated to maxRows"});
        }
        pat.rowCount = totalRows;

        static const char* const kChNames[4] = {"Voice 1", "Voice 2", "Voice 3", "Digi"};
        const std::size_t chCount = sidCount * 4u;
        pat.channels.reserve(chCount);
        for (std::size_t s = 0; s < sidCount; ++s) {
            for (std::uint16_t c = 0; c < 4; ++c) {
                PatternChannel pc;
                pc.type = ChipType::Unknown;
                pc.instance = static_cast<std::uint8_t>(s);
                pc.channelIdx = c;
                pc.name = kChNames[c];
                pc.decoded = true;
                pat.channels.push_back(std::move(pc));
            }
        }
        pat.cells.assign(static_cast<std::size_t>(totalRows) * chCount, Cell{});

        VoiceTracker vt[3][3] = {};
        std::uint8_t lastMasterVol[3] = {0xFF, 0xFF, 0xFF};

        // Krok ~2 ms (~2000 cykli C64) wylapuje szybkie tabele fal/perkusji (np. szum -> puls) i sample $D418.
        constexpr unsigned int kSliceCycles = 2000;
        std::uint64_t producedTotal = 0;
        bool halted = false;

        for (std::uint64_t row = 0; row < totalRows && !halted; ++row) {
            const std::uint64_t rowEndSample = (row + 1u) * rowTicks;
            unsigned digiToggles[3] = {};

            do {
                if (producedTotal < rowEndSample) {
                    const int got = player.play(kSliceCycles);
                    if (got <= 0) {
                        halted = true;
                        break;
                    }
                    producedTotal += static_cast<std::uint64_t>(got);
                }

                for (std::size_t s = 0; s < sidCount; ++s) {
                    std::uint8_t regs[32] = {};
                    if (!player.getSidStatus(static_cast<unsigned int>(s), regs)) continue;

                    const std::uint8_t masterVol = static_cast<std::uint8_t>(regs[0x18] & 0x0Fu);
                    if (lastMasterVol[s] != 0xFF && lastMasterVol[s] != masterVol)
                        ++digiToggles[s];
                    lastMasterVol[s] = masterVol;

                    for (unsigned v = 0; v < 3; ++v) {
                        Cell& cell = pat.cells[static_cast<std::size_t>(row) * chCount + s * 4u + v];
                        VoiceTracker& trk = vt[s][v];
                        const std::size_t base = v * 7u;
                        const std::uint16_t freqReg = static_cast<std::uint16_t>(
                            regs[base + 0] | (static_cast<std::uint16_t>(regs[base + 1]) << 8));
                        const std::uint8_t ctrl = regs[base + 4];
                        const std::uint8_t sr = regs[base + 6];
                        const std::uint8_t wf = static_cast<std::uint8_t>((ctrl >> 4) & 0x0Fu);
                        const bool gate = (ctrl & 0x01u) != 0 && (ctrl & 0x08u) == 0 && wf != 0;

                        if (gate) {
                            // Dla czystego szumu (wf == 0x08) SID uzywa rejestru czestotliwosci jako zegara LFSR.
                            const std::int16_t note = sidFreqToMidi(freqReg, clockHz);
                            const std::uint8_t sustain = static_cast<std::uint8_t>((sr >> 4) & 0x0Fu);
                            const std::uint8_t effLevel = (sustain > 0) ? sustain : 0x0Fu;
                            const std::uint8_t vol = static_cast<std::uint8_t>(
                                ((static_cast<unsigned>(masterVol) * effLevel) * 64u + 112u) / 225u);

                            if (note != kNoteNone &&
                                (!trk.prevGate || note != trk.activeNote || wf != trk.activeInst)) {
                                cell.note = note;
                                cell.instrument = wf;
                                cell.volume = vol;
                                trk.activeNote = note;
                                trk.activeInst = wf;
                                trk.activeVol = vol;
                            } else if (vol != trk.activeVol && cell.note == kNoteNone) {
                                cell.volume = vol;
                                trk.activeVol = vol;
                            }

                            // Efekty specyficzne dla SID: R (27) = RingMod/Sync, F (15) = filtr na glosie.
                            const std::uint8_t rsBits = static_cast<std::uint8_t>((ctrl >> 1) & 0x03u);
                            if (rsBits != 0 && cell.effect == 0) {
                                cell.effect = 27; // 'R'
                                cell.effectParam = rsBits;
                            } else if (((regs[0x17] >> v) & 1u) != 0 && cell.effect == 0 && !trk.prevGate) {
                                const std::uint8_t cutoffHi = regs[0x16];
                                cell.effect = 15; // 'F'
                                cell.effectParam = cutoffHi;
                            }
                        } else if (trk.prevGate) {
                            if (cell.note == kNoteNone) cell.note = kNoteOff;
                            trk.activeNote = kNoteNone;
                        }
                        trk.prevGate = gate;
                    }
                }
            } while (producedTotal < rowEndSample);

            // Jesli w tym wierszu rejestr $D418 zmienil glosnosc >= 3 razy, sygnalizujemy aktywnosc kanalu Digi.
            for (std::size_t s = 0; s < sidCount; ++s) {
                if (digiToggles[s] >= 3) {
                    Cell& digiCell = pat.cells[static_cast<std::size_t>(row) * chCount + s * 4u + 3u];
                    digiCell.note = 60; // C-4
                    digiCell.instrument = 0x10;
                    digiCell.volume = 0x40;
                }
            }
        }

        return pat;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory building SID pattern");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in buildSidPattern");
    }
}

} // namespace vgmplay::chipstate
