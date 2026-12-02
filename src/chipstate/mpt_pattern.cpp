// vgmplay - modul chipstate: buildModulePattern (kontrakt: include/vgmplay/chipstate.hpp).
//
// Buduje wzorzec nut, instrumentow, glosnosci i efektow dla modulow trackerowych (MOD, XM, S3M, IT,
// MPTM...) przez szybki przebieg offline sekwencera libopenmpt z pominieciem ladowania probek PCM
// (load.skip_samples = 1). Kolejnosc i identyfikatory kanalow sa 1:1 zgodne z MptDecoder::open().
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <new>
#include <ostream>
#include <streambuf>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <libopenmpt/libopenmpt.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "cs_internal.hpp"

namespace vgmplay::chipstate {
namespace {

constexpr std::uint32_t kStepSampleRate = 8000;
constexpr std::size_t kStepSamples = 16;          // 2 ms na krok w przebiegu bez syntezy probek
constexpr std::uint16_t kChannelsPerDevice = 32;

class NullStreambuf final : public std::streambuf {
protected:
    int overflow(int c) override { return c; }
};

[[nodiscard]] std::uint64_t msToVgmTicks(std::uint64_t ms) noexcept
{
    return (ms / 1000ull) * format::kVgmSampleRate +
           (ms % 1000ull) * format::kVgmSampleRate / 1000ull;
}

[[nodiscard]] std::uint8_t parseEffectLetter(char ch) noexcept
{
    if (ch >= '0' && ch <= '9') return static_cast<std::uint8_t>(ch - '0');
    if (ch >= 'A' && ch <= 'Z') return static_cast<std::uint8_t>(10 + (ch - 'A'));
    if (ch >= 'a' && ch <= 'z') return static_cast<std::uint8_t>(10 + (ch - 'a'));
    return 0;
}

} // namespace

Result<Pattern> buildModulePattern(std::span<const std::uint8_t> raw,
                                   const format::GmeHeaderInfo& modInfo,
                                   std::uint16_t subtrack,
                                   const PatternOptions& options)
{
    try {
        if (modInfo.format != format::TrackFormat::Module || subtrack >= modInfo.subtracks.size())
            return makeError(ErrorCode::InvalidArgument, "invalid module metadata or subtrack");

        const std::uint32_t rowTicks = options.rowTicks ? options.rowTicks : 2205u;
        const std::uint64_t maxRows = options.maxRows ? options.maxRows : 1'000'000ull;

        NullStreambuf nullBuf;
        std::ostream nullLog(&nullBuf);
        const std::map<std::string, std::string> ctls{
            {"load.skip_samples", "1"},
            {"load.skip_plugins", "1"},
        };

        openmpt::module mod(raw.data(), raw.size(), nullLog, ctls);
        const std::int32_t rawChannels = mod.get_num_channels();
        if (rawChannels <= 0 || rawChannels > 128)
            return makeError(ErrorCode::BadHeader, "invalid module channel count");
        const auto numChannels = static_cast<std::size_t>(rawChannels);

        const std::int32_t numSubsongs = std::max<std::int32_t>(1, mod.get_num_subsongs());
        if (static_cast<std::int32_t>(subtrack) >= numSubsongs)
            return makeError(ErrorCode::InvalidArgument, "module subtrack out of range");

        mod.select_subsong(static_cast<std::int32_t>(subtrack));
        mod.set_repeat_count(0);
        mod.ctl_set_text("play.at_end", "stop");

        const format::GmeSubtrackInfo& st = modInfo.subtracks[subtrack];
        const std::uint64_t durMs = st.hasLength && st.durationMs > 0
                                        ? st.durationMs
                                        : format::kDefaultGmeDurationMs;
        const std::uint64_t totalTicks = std::max<std::uint64_t>(rowTicks, msToVgmTicks(durMs));

        Pattern out;
        out.rowTicks = rowTicks;
        std::uint64_t rows = (totalTicks + rowTicks - 1ull) / rowTicks;
        if (rows == 0) rows = 1;
        if (rows > maxRows) {
            rows = maxRows;
            out.warnings.push_back({WarningCode::Other, kNoOffset,
                "module pattern truncated to maxRows"});
        }
        out.rowCount = rows;
        if (st.loopMs > 0) {
            const std::uint64_t loopTick = msToVgmTicks(st.introMs);
            out.loopStartRow = std::min<std::uint64_t>(loopTick / rowTicks, out.rowCount - 1ull);
        }

        out.channels.reserve(numChannels);
        for (std::size_t ch = 0; ch < numChannels; ++ch) {
            PatternChannel pc;
            pc.type = ChipType::Unknown;
            pc.instance = static_cast<std::uint8_t>(ch / kChannelsPerDevice);
            pc.channelIdx = static_cast<std::uint16_t>(ch % kChannelsPerDevice);
            pc.name = "Ch " + std::to_string(ch + 1u);
            pc.decoded = true;
            out.channels.push_back(std::move(pc));
        }

        out.cells.assign(static_cast<std::size_t>(out.rowCount) * numChannels, Cell{});

        const std::uint64_t maxStepSamples =
            ((durMs + 1000ull) * kStepSampleRate) / 1000ull + kStepSamples;

        std::array<float, kStepSamples> scratch{};
        std::int32_t prevOrder = -1;
        std::int32_t prevPattern = -1;
        std::int32_t prevRow = -1;
        std::uint64_t steppedSamples = 0;

        auto emitRowCells = [&](std::int32_t pat, std::int32_t r, std::uint64_t samplePos) {
            const std::uint64_t tick =
                (samplePos / kStepSampleRate) * format::kVgmSampleRate +
                (samplePos % kStepSampleRate) * format::kVgmSampleRate / kStepSampleRate;
            const std::uint64_t dstRow = tick / rowTicks;
            if (dstRow >= out.rowCount) return;

            for (std::size_t ch = 0; ch < numChannels; ++ch) {
                const auto cIdx = static_cast<std::int32_t>(ch);
                const std::uint8_t rawNote = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_note);
                const std::uint8_t rawInst = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_instrument);
                const std::uint8_t volCmd = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_volumeffect);
                const std::uint8_t volVal = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_volume);
                const std::uint8_t rawFx = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_effect);
                const std::uint8_t fxParam = mod.get_pattern_row_channel_command(
                    pat, r, cIdx, openmpt::module::command_parameter);

                Cell& dst = out.cells[static_cast<std::size_t>(dstRow) * numChannels + ch];

                if (rawNote >= 1 && rawNote <= 128) {
                    dst.note = static_cast<std::int16_t>(rawNote - 1);
                } else if (rawNote >= 0xFD) {
                    // NOTE_FADE (0xFD), NOTE_NOTECUT (0xFE), NOTE_KEYOFF (0xFF) -> "==="
                    if (dst.note == kNoteNone) dst.note = kNoteOff;
                }

                if (rawInst >= 1 && rawInst <= 254) {
                    dst.instrument = rawInst;
                }

                // VOLCMD_VOLUME == 1 w OpenMPT; w formatach bez kolumny glosnosci (np. MOD) CMD_VOLUME == 13 (Cxx).
                if (volCmd == 1) {
                    dst.volume = std::min<std::uint8_t>(volVal, 0x40u);
                } else if (rawFx == 13 && dst.volume == kValueNone) {
                    dst.volume = std::min<std::uint8_t>(fxParam, 0x40u);
                }

                if (rawFx != 0) {
                    const std::string fxStr = mod.format_pattern_row_channel_command(
                        pat, r, cIdx, openmpt::module::command_effect);
                    if (!fxStr.empty() && fxStr[0] != '.' && fxStr[0] != ' ') {
                        const std::uint8_t code = parseEffectLetter(fxStr[0]);
                        if (code != 0 || fxParam != 0) {
                            dst.effect = code;
                            dst.effectParam = fxParam;
                        }
                    }
                }
            }
        };

        while (steppedSamples < maxStepSamples) {
            const std::uint64_t blockStart = steppedSamples;
            const std::size_t got = mod.read(
                static_cast<std::int32_t>(kStepSampleRate), kStepSamples, scratch.data());
            if (got == 0) break;

            const std::int32_t ord = mod.get_current_order();
            const std::int32_t pat = mod.get_current_pattern();
            const std::int32_t row = mod.get_current_row();
            if (pat >= 0 && row >= 0 && (ord != prevOrder || pat != prevPattern || row != prevRow)) {
                emitRowCells(pat, row, blockStart);
                prevOrder = ord;
                prevPattern = pat;
                prevRow = row;
            }

            steppedSamples += got;
            const std::uint64_t curTick =
                (steppedSamples / kStepSampleRate) * format::kVgmSampleRate +
                (steppedSamples % kStepSampleRate) * format::kVgmSampleRate / kStepSampleRate;
            if (curTick / rowTicks >= out.rowCount) break;
        }

        return out;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while building module pattern");
    } catch (const openmpt::exception& e) {
        return makeError(ErrorCode::BadHeader, std::string("libopenmpt rejected module in pattern builder: ") + e.what());
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in buildModulePattern");
    }
}

} // namespace vgmplay::chipstate
