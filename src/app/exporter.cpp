#include "exporter.hpp"
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace vgmplay::app {
namespace {

void putLe16(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void putLe32(std::uint8_t* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void putBe16(std::vector<std::uint8_t>& out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void putBe32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void putVlq(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    std::uint8_t buf[5];
    int n = 0;
    buf[n++] = static_cast<std::uint8_t>(v & 0x7Fu);
    while ((v >>= 7) > 0) {
        buf[n++] = static_cast<std::uint8_t>((v & 0x7Fu) | 0x80u);
    }
    for (int i = n - 1; i >= 0; --i) out.push_back(buf[i]);
}

Result<chipstate::Pattern> buildPatternForTrack(const loader::LoadedTrack& track, std::uint16_t subtrack)
{
    chipstate::PatternOptions po;
    po.rowTicks = 735; // 1/60 s (16 tickow MIDI przy 120 BPM / 480 TPQN)
    switch (track.formatKind) {
    case format::TrackFormat::Vgm:
    case format::TrackFormat::S98:
    case format::TrackFormat::Dro:
    case format::TrackFormat::Gym:
        return chipstate::buildPattern(track.raw(), track.header, track.stream, po);
    case format::TrackFormat::Nsf:
    case format::TrackFormat::Nsfe:
    case format::TrackFormat::Spc:
    case format::TrackFormat::Gbs:
    case format::TrackFormat::Hes:
    case format::TrackFormat::Ay:
    case format::TrackFormat::Kss:
    case format::TrackFormat::Sap:
        if (!track.gme) return makeError(ErrorCode::DecoderFailure, "missing GME header");
        return chipstate::buildGmePattern(track.raw(), *track.gme, subtrack, po);
    case format::TrackFormat::Module:
        if (!track.gme) return makeError(ErrorCode::DecoderFailure, "missing module header");
        return chipstate::buildModulePattern(track.raw(), *track.gme, subtrack, po);
    case format::TrackFormat::Sid:
        if (!track.gme) return makeError(ErrorCode::DecoderFailure, "missing SID header");
        return chipstate::buildSidPattern(track.raw(), *track.gme, subtrack, po);
    case format::TrackFormat::Psf:
        if (!track.gme) return makeError(ErrorCode::DecoderFailure, "missing PSF header");
        return chipstate::buildPsfPattern(track.raw(), *track.gme, subtrack, po);
    }
    return makeError(ErrorCode::InvalidArgument, "unsupported format for MIDI export");
}

} // namespace

Result<void> exportTrackToWav(const loader::LoadedTrack& track,
                              const std::filesystem::path& outPath,
                              const WavExportOptions& opts,
                              const CancelToken* cancel)
{
    auto dec = engine::makeDecoder(track.formatKind);
    if (!dec) return makeError(ErrorCode::DecoderFailure, "no decoder for track format");

    DecoderConfig dc;
    dc.sampleRate = opts.sampleRate;
    dc.loopCount = opts.loopCount;
    dc.fadeMs = opts.fadeMs;
    dc.subtrack = opts.subtrack;
    dc.cores = opts.cores;
    dc.romDirs = opts.romDirs;

    auto openRes = dec->open(track.raw(), dc);
    if (!openRes) return openRes.error();
    auto startRes = dec->start();
    if (!startRes) return startRes.error();

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) return makeError(ErrorCode::Io, "cannot open WAV output file");

    std::uint8_t hdr[44] = {};
    std::memcpy(hdr, "RIFF", 4);
    std::memcpy(hdr + 8, "WAVEfmt ", 8);
    putLe32(hdr + 16, 16u);
    putLe16(hdr + 20, 1u); // PCM
    putLe16(hdr + 22, 2u); // stereo
    putLe32(hdr + 24, dc.sampleRate);
    putLe32(hdr + 28, dc.sampleRate * 4u);
    putLe16(hdr + 32, 4u);
    putLe16(hdr + 34, 16u);
    std::memcpy(hdr + 36, "data", 4);
    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    if (!out) return makeError(ErrorCode::Io, "failed writing WAV header");

    // 10 Hz DC blocker (jak w Engine::OutputFilters)
    constexpr double kTwoPi = 6.283185307179586;
    const float dcR = static_cast<float>(1.0 - (kTwoPi * 10.0) / static_cast<double>(dc.sampleRate));
    float dcX1[2] = {0.0f, 0.0f};
    float dcY1[2] = {0.0f, 0.0f};

    constexpr std::uint32_t kBlockFrames = 2048;
    std::vector<float> fbuf(static_cast<std::size_t>(kBlockFrames) * 2u);
    std::vector<std::int16_t> sbuf(static_cast<std::size_t>(kBlockFrames) * 2u);
    std::uint64_t totalDataBytes = 0;

    // Limit bezpieczenstwa dla utworow z nieskonczona petla przy loopCount==0 -> max 10 min
    const std::uint64_t maxFrames = static_cast<std::uint64_t>(dc.sampleRate) * 600u;
    std::uint64_t renderedFrames = 0;

    while (renderedFrames < maxFrames) {
        if (cancel && cancel->isCancelled()) return makeError(ErrorCode::Cancelled, "WAV export cancelled");
        const auto r = dec->render(fbuf.data(), kBlockFrames, nullptr);
        if (r.frames == 0) break;
        for (std::uint32_t i = 0; i < r.frames; ++i) {
            for (int c = 0; c < 2; ++c) {
                const float x = fbuf[2u * i + static_cast<std::size_t>(c)];
                const float y = x - dcX1[c] + dcR * dcY1[c];
                dcX1[c] = x;
                dcY1[c] = y;
                const float clamped = std::clamp(y, -1.0f, 1.0f);
                sbuf[2u * i + static_cast<std::size_t>(c)] =
                    static_cast<std::int16_t>(std::lrintf(clamped * 32767.0f));
            }
        }
        const std::streamsize bytes = static_cast<std::streamsize>(r.frames) * 4;
        out.write(reinterpret_cast<const char*>(sbuf.data()), bytes);
        if (!out) return makeError(ErrorCode::Io, "failed writing WAV audio data");
        totalDataBytes += static_cast<std::uint64_t>(bytes);
        renderedFrames += r.frames;
        if (r.ended) break;
    }

    const std::uint32_t data32 = static_cast<std::uint32_t>(std::min<std::uint64_t>(totalDataBytes, 0xFFFFFF00ull));
    const std::uint32_t riff32 = 36u + data32;
    out.seekp(4);
    putLe32(hdr + 4, riff32);
    out.write(reinterpret_cast<const char*>(hdr + 4), 4);
    out.seekp(40);
    putLe32(hdr + 40, data32);
    out.write(reinterpret_cast<const char*>(hdr + 40), 4);
    out.flush();
    if (!out) return makeError(ErrorCode::Io, "failed finalizing WAV header");
    return {};
}

Result<MidiExportStats> exportTrackToMidi(const loader::LoadedTrack& track,
                                          std::uint16_t subtrack,
                                          const std::filesystem::path& outPath,
                                          const CancelToken* cancel)
{
    if (cancel && cancel->isCancelled()) return makeError(ErrorCode::Cancelled, "MIDI export cancelled");

    auto patRes = buildPatternForTrack(track, subtrack);
    if (!patRes) return patRes.error();
    const chipstate::Pattern& pat = patRes.value();

    std::vector<std::size_t> activeChs;
    std::size_t skipped = 0;
    for (std::size_t ch = 0; ch < pat.channels.size(); ++ch) {
        if (!pat.channels[ch].decoded) {
            ++skipped;
            continue;
        }
        bool hasNote = false;
        for (std::uint64_t r = 0; r < pat.rowCount; ++r) {
            const std::int16_t n = pat.at(r, ch).note;
            if (n >= 0 && n <= 127) {
                hasNote = true;
                break;
            }
        }
        if (hasNote) activeChs.push_back(ch);
        else ++skipped;
    }

    if (activeChs.empty()) {
        return makeError(ErrorCode::DecoderFailure, "no melodic MIDI notes decoded for this track");
    }

    // 120 BPM (500000 us/beat), 480 TPQN => 960 tickow/s; przy rowTicks=735 (60 Hz) => 16 tickow/wiersz.
    constexpr std::uint16_t kDivision = 480;
    const std::uint32_t ticksPerRow = std::max<std::uint32_t>(
        1u, static_cast<std::uint32_t>(std::llround(static_cast<double>(pat.rowTicks) * 960.0 / 44100.0)));

    std::vector<std::vector<std::uint8_t>> tracks;
    // Track 0: tempo map
    {
        std::vector<std::uint8_t> t0;
        putVlq(t0, 0);
        t0.push_back(0xFF);
        t0.push_back(0x51);
        t0.push_back(0x03);
        t0.push_back(0x07);
        t0.push_back(0xA1);
        t0.push_back(0x20); // 500000 us
        putVlq(t0, 0);
        t0.push_back(0xFF);
        t0.push_back(0x2F);
        t0.push_back(0x00);
        tracks.push_back(std::move(t0));
    }

    for (std::size_t idx = 0; idx < activeChs.size(); ++idx) {
        if (cancel && cancel->isCancelled()) return makeError(ErrorCode::Cancelled, "MIDI export cancelled");
        const std::size_t ch = activeChs[idx];
        // Pomin kanal 9 (GM perkusja)
        std::uint8_t midiCh = static_cast<std::uint8_t>(idx % 15u);
        if (midiCh >= 9u) ++midiCh;

        std::vector<std::uint8_t> trk;
        const std::string& nm = pat.channels[ch].name;
        if (!nm.empty()) {
            putVlq(trk, 0);
            trk.push_back(0xFF);
            trk.push_back(0x03);
            const std::uint8_t len = static_cast<std::uint8_t>(std::min<std::size_t>(nm.size(), 120));
            trk.push_back(len);
            trk.insert(trk.end(), nm.begin(), nm.begin() + len);
        }

        std::int16_t curNote = -1;
        std::uint8_t curVel = 100;
        std::uint64_t lastEventTick = 0;

        auto emitDelta = [&](std::uint64_t tick) {
            const std::uint32_t d = static_cast<std::uint32_t>(tick - lastEventTick);
            putVlq(trk, d);
            lastEventTick = tick;
        };

        for (std::uint64_t r = 0; r < pat.rowCount; ++r) {
            const chipstate::Cell& cell = pat.at(r, ch);
            const std::uint64_t tick = r * ticksPerRow;
            if (cell.volume != chipstate::kValueNone) {
                curVel = static_cast<std::uint8_t>(std::clamp<int>(
                    1 + (static_cast<int>(cell.volume) * 126) / 64, 1, 127));
            }
            if (cell.note == chipstate::kNoteOff) {
                if (curNote >= 0) {
                    emitDelta(tick);
                    trk.push_back(static_cast<std::uint8_t>(0x80u | midiCh));
                    trk.push_back(static_cast<std::uint8_t>(curNote));
                    trk.push_back(0);
                    curNote = -1;
                }
            } else if (cell.note >= 0 && cell.note <= 127) {
                if (curNote >= 0) {
                    emitDelta(tick);
                    trk.push_back(static_cast<std::uint8_t>(0x80u | midiCh));
                    trk.push_back(static_cast<std::uint8_t>(curNote));
                    trk.push_back(0);
                }
                emitDelta(tick);
                trk.push_back(static_cast<std::uint8_t>(0x90u | midiCh));
                trk.push_back(static_cast<std::uint8_t>(cell.note));
                trk.push_back(curVel);
                curNote = cell.note;
            }
        }

        if (curNote >= 0) {
            emitDelta(pat.rowCount * ticksPerRow);
            trk.push_back(static_cast<std::uint8_t>(0x80u | midiCh));
            trk.push_back(static_cast<std::uint8_t>(curNote));
            trk.push_back(0);
        }

        putVlq(trk, 0);
        trk.push_back(0xFF);
        trk.push_back(0x2F);
        trk.push_back(0x00);
        tracks.push_back(std::move(trk));
    }

    std::vector<std::uint8_t> smf;
    smf.insert(smf.end(), {'M', 'T', 'h', 'd'});
    putBe32(smf, 6u);
    putBe16(smf, 1u); // Type 1
    putBe16(smf, static_cast<std::uint16_t>(tracks.size()));
    putBe16(smf, kDivision);
    for (const auto& t : tracks) {
        smf.insert(smf.end(), {'M', 'T', 'r', 'k'});
        putBe32(smf, static_cast<std::uint32_t>(t.size()));
        smf.insert(smf.end(), t.begin(), t.end());
    }

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) return makeError(ErrorCode::Io, "cannot open MIDI output file");
    out.write(reinterpret_cast<const char*>(smf.data()), static_cast<std::streamsize>(smf.size()));
    out.flush();
    if (!out) return makeError(ErrorCode::Io, "failed writing MIDI output file");

    return MidiExportStats{activeChs.size(), skipped};
}

} // namespace vgmplay::app
