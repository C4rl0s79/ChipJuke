// Testy jednostkowe i integracyjne obslugi formatow S98, DRO i GYM (libvgm + chipstate).
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <zlib.h>

#include "../src/app/app_controller.h"
#include "vgmplay/channel_scopes.hpp"
#include "vgmplay/chipstate.hpp"
#include "vgmplay/engine.hpp"
#include "vgmplay/format.hpp"
#include "vgmplay/library.hpp"
#include "vgmplay/loader.hpp"
#include "vgmplay/pcm_ring.hpp"
#include "vgmplay/vgm_decoder.hpp"
#include "vgmplay_ui/pattern_view.h"

namespace {

using namespace vgmplay;
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

void putLe16(Bytes& b, std::size_t ofs, std::uint16_t v)
{
    b[ofs + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    b[ofs + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void putLe32(Bytes& b, std::size_t ofs, std::uint32_t v)
{
    b[ofs + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    b[ofs + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    b[ofs + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    b[ofs + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

Bytes gzipCompress(const Bytes& src)
{
    z_stream zs{};
    REQUIRE(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    Bytes out(deflateBound(&zs, static_cast<uLong>(src.size())));
    zs.next_in = const_cast<Bytef*>(src.data());
    zs.avail_in = static_cast<uInt>(src.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    REQUIRE(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

Bytes zlibCompress(const Bytes& src)
{
    z_stream zs{};
    REQUIRE(deflateInit(&zs, Z_DEFAULT_COMPRESSION) == Z_OK);
    Bytes out(deflateBound(&zs, static_cast<uLong>(src.size())));
    zs.next_in = const_cast<Bytef*>(src.data());
    zs.avail_in = static_cast<uInt>(src.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    REQUIRE(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

// Syntetyczny S98 v3 z dwoma ukladami: YM2413 (slot 0) + AY8910 (slot 1), petla i tagami [S98] UTF-8 BOM.
Bytes makeSyntheticS98()
{
    // Slot 0 = YM2413 @ 3579545 Hz, Slot 1 = AY8910 @ 3579545 Hz (efektywny zegar /2 w S98Player).
    // Strumien:
    //   - YM2413 ch 0: inst=1, vol=0 (glosno), fnum=0x180, block=4, keyOn
    //   - 10 tickow (100 ms przy 10/1000 s)
    //   - punkt petli: AY8910 ch A period=0x0100, mixer=ton A wlaczony, vol A=15
    //   - 20 tickow (200 ms)
    //   - YM2413 keyOff + AY8910 vol A=0
    //   - 5 tickow (50 ms), 0xFD (koniec)
    Bytes stream;
    auto wr = [&](std::uint8_t cmd, std::uint8_t reg, std::uint8_t dat) {
        stream.push_back(cmd);
        stream.push_back(reg);
        stream.push_back(dat);
    };
    wr(0x00, 0x30, 0x10); // YM2413 ch0: instrument 1, vol 0 (max)
    wr(0x00, 0x10, 0x80); // F-Num low
    wr(0x00, 0x20, 0x19); // KeyOn (bit 4) + Block 4 (bits 3..1 = 4 -> 0x08) + F-Num MSB 1
    stream.push_back(0xFE);
    stream.push_back(8);  // 2 + 8 = 10 tickow

    const std::uint32_t loopRel = static_cast<std::uint32_t>(stream.size());
    wr(0x02, 0x00, 0x00); // AY8910 fine A = 0x00
    wr(0x02, 0x01, 0x01); // AY8910 coarse A = 0x01 (period = 256)
    wr(0x02, 0x07, 0x3E); // Mixer: ton A wlaczony
    wr(0x02, 0x08, 0x0F); // Amp A = 15
    stream.push_back(0xFE);
    stream.push_back(18); // 2 + 18 = 20 tickow

    wr(0x00, 0x20, 0x09); // YM2413 ch0 KeyOff
    wr(0x02, 0x08, 0x00); // AY8910 ch A cisza
    for (int i = 0; i < 5; ++i) stream.push_back(0xFF); // +5 tickow (razem 35 tickow = 350 ms)
    stream.push_back(0xFD);

    const std::string tag =
        std::string("[S98]\xEF\xBB\xBF\n") +
        "title=PC-98 Sunrise\r\n"
        "artist=Yuzo Test\r\n"
        "game=Retro Quest\r\n"
        "year=1991\r\n"
        "system=NEC PC-9801\r\n"
        "s98by=ChipJuke Test\r\n"
        "comment=Line 1\n"
        "komentarz\r\n";

    const std::uint32_t dataOfs = 0x20 + 2u * 0x10u; // 0x40
    const std::uint32_t tagOfs = dataOfs + static_cast<std::uint32_t>(stream.size());
    Bytes out(tagOfs + tag.size() + 1u, 0);
    std::memcpy(out.data(), "S983", 4);
    putLe32(out, 0x04, 10);     // tickMult = 10
    putLe32(out, 0x08, 1000);   // tickDiv  = 1000 (1 tick = 10 ms)
    putLe32(out, 0x0C, 0);      // bez kompresji v1
    putLe32(out, 0x10, tagOfs);
    putLe32(out, 0x14, dataOfs);
    putLe32(out, 0x18, dataOfs + loopRel);
    putLe32(out, 0x1C, 2);      // 2 urzadzenia

    // Urzadzenie 0: YM2413 (typ 6)
    putLe32(out, 0x20, 6);
    putLe32(out, 0x24, 3579545);
    // Urzadzenie 1: AY8910 (typ 15)
    putLe32(out, 0x30, 15);
    putLe32(out, 0x34, 3579545);

    std::memcpy(&out[dataOfs], stream.data(), stream.size());
    std::memcpy(&out[tagOfs], tag.data(), tag.size());
    return out;
}

// Syntetyczny DRO v2 z DualOPL2 promowanym do OPL3 przez zapis 0x105 = 0x01 w bloku init.
Bytes makeSyntheticDroV2(bool dualPromotedToOpl3 = true)
{
    const std::uint8_t codemap[] = {
        0x05, 0x04, 0x20, 0x23, 0x40, 0x43, 0x60, 0x63, 0x80, 0x83, 0xA0, 0xB0, 0xC0
    };
    Bytes stream;
    auto pair = [&](std::uint8_t code, std::uint8_t val) {
        stream.push_back(code);
        stream.push_back(val);
    };
    if (dualPromotedToOpl3) {
        pair(0x80 | 0, 0x01); // port 1, reg 0x05 = 0x01 (OPL3 NEW)
        pair(0x80 | 1, 0x02); // port 1, reg 0x04 = 0x02 (4-op pair 1 = ch 1+4; ch 0 zostaje 2-op)
    }
    // Prosty ton 2-op na kanale 0 (modulator 0x20/40/60/80, nosna 0x23/43/63/83):
    pair(2, 0x01);  // reg 0x20: mult=1
    pair(3, 0x01);  // reg 0x23: mult=1
    pair(4, 0x10);  // reg 0x40: TL modulatora
    pair(5, 0x00);  // reg 0x43: TL nosnej = 0 (glosno)
    pair(6, 0xF2);  // reg 0x60: AR=15, DR=2
    pair(7, 0xF2);  // reg 0x63: AR=15, DR=2
    pair(8, 0x77);  // reg 0x80: SL=7, RR=7
    pair(9, 0x77);  // reg 0x83: SL=7, RR=7
    pair(12, 0x30); // reg 0xC0: L+R (OPL3) + synteza FM
    pair(10, 0x98); // reg 0xA0: F-Num low
    pair(11, 0x31); // reg 0xB0: KeyOn (0x20) + Block 4 (0x10) + F-Num hi 1
    pair(0xFE, 99); // opoznienie krotkie: 1 + 99 = 100 ms
    pair(11, 0x11); // reg 0xB0: KeyOff
    pair(0xFE, 49); // opoznienie krotkie: 1 + 49 = 50 ms (razem 150 ms)

    Bytes out(0x1A + sizeof(codemap) + stream.size(), 0);
    std::memcpy(out.data(), "DBRAWOPL", 8);
    putLe16(out, 0x08, 2); // verMajor = 2
    putLe16(out, 0x0A, 0); // verMinor = 0
    putLe32(out, 0x0C, static_cast<std::uint32_t>(stream.size() / 2));
    putLe32(out, 0x10, 150);
    out[0x14] = dualPromotedToOpl3 ? 1 : 0; // 1 = DualOPL2 (promowane do OPL3), 0 = OPL2
    out[0x15] = 0;
    out[0x16] = 0;
    out[0x17] = 0xFE; // short delay code
    out[0x18] = 0xFF; // long delay code
    out[0x19] = static_cast<std::uint8_t>(sizeof(codemap));
    std::memcpy(&out[0x1A], codemap, sizeof(codemap));
    std::memcpy(&out[0x1A + sizeof(codemap)], stream.data(), stream.size());
    return out;
}

// Syntetyczny strumien komend GYM (YM2612 ch 0 + SN76496 ch 0, 12 klatek 60 Hz = 200 ms).
Bytes makeRawGymStream()
{
    Bytes s;
    auto ym0 = [&](std::uint8_t reg, std::uint8_t val) {
        s.push_back(0x01);
        s.push_back(reg);
        s.push_back(val);
    };
    auto psg = [&](std::uint8_t val) {
        s.push_back(0x03);
        s.push_back(val);
    };

    // Konfiguracja prostego brzmienia FM na kanale 0 YM2612 (algorytm 7 - wszystkie operatory na wyjsciu):
    ym0(0xB0, 0x07); // Algorytm 7, feedback 0
    ym0(0xB4, 0xC0); // L+R wlaczone
    for (std::uint8_t op = 0; op < 4; ++op) {
        const std::uint8_t ofs = static_cast<std::uint8_t>(op * 4u);
        ym0(static_cast<std::uint8_t>(0x30 + ofs), 0x01); // MUL=1
        ym0(static_cast<std::uint8_t>(0x40 + ofs), 0x10); // TL=16
        ym0(static_cast<std::uint8_t>(0x50 + ofs), 0x1F); // AR=31
        ym0(static_cast<std::uint8_t>(0x60 + ofs), 0x05); // DR=5
        ym0(static_cast<std::uint8_t>(0x70 + ofs), 0x02); // SR=2
        ym0(static_cast<std::uint8_t>(0x80 + ofs), 0x2F); // SL=2, RR=15
    }
    ym0(0x28, 0x00); // KeyOff ch 0
    ym0(0xA4, 0x22); // Block 4, F-Num MSB = 2
    ym0(0xA0, 0x84); // F-Num LSB = 0x84
    ym0(0x28, 0xF0); // KeyOn wszystkie 4 operatory ch 0

    for (int i = 0; i < 4; ++i) s.push_back(0x00); // 4 klatki

    // Od klatki 4 (np. punkt petli): wlaczamy ton SN76496 ch 0
    psg(0x8A); // Latch ch 0 tone low = 0x0A
    psg(0x07); // Tone high = 0x07 (period = 0x07A = 122)
    psg(0x90); // Ch 0 vol = 0 (max)

    for (int i = 0; i < 6; ++i) s.push_back(0x00); // +6 klatek (razem 10)

    ym0(0x28, 0x00); // YM2612 ch 0 KeyOff
    psg(0x9F);       // SN76496 ch 0 wyciszenie
    s.push_back(0x00);
    s.push_back(0x00); // razem 12 klatek = 12 * 735 = 8820 probek @ 44100 Hz
    return s;
}

Bytes makeSyntheticGymx(bool compressed)
{
    const Bytes payload = makeRawGymStream();
    const Bytes body = compressed ? zlibCompress(payload) : payload;
    Bytes out(0x1AC + body.size(), 0);
    std::memcpy(out.data(), "GYMX", 4);
    std::memcpy(&out[0x04], "Green Hill Synth", 16);
    std::memcpy(&out[0x24], "Sonic Test", 10);
    std::memcpy(&out[0x44], "Sega Sound Team", 15);
    std::memcpy(&out[0x84], "Genecyst", 8);
    std::memcpy(&out[0xA4], "Compressed GYMX test", 20);
    putLe32(out, 0x1A4, 4); // petla od 4. klatki
    putLe32(out, 0x1A8, compressed ? static_cast<std::uint32_t>(payload.size()) : 0u);
    std::memcpy(&out[0x1AC], body.data(), body.size());
    return out;
}

double renderRms(IDecoder& dec, std::uint32_t totalFrames)
{
    std::vector<float> pcm(512 * 2, 0.0f);
    double sumSq = 0.0;
    std::uint64_t got = 0;
    while (got < totalFrames) {
        const std::uint32_t ask = static_cast<std::uint32_t>(std::min<std::uint64_t>(512, totalFrames - got));
        const auto rr = dec.render(pcm.data(), ask, nullptr);
        for (std::uint32_t i = 0; i < rr.frames * 2u; ++i)
            sumSq += static_cast<double>(pcm[i]) * static_cast<double>(pcm[i]);
        got += rr.frames;
        if (rr.ended || rr.frames == 0) break;
    }
    return got > 0 ? std::sqrt(sumSq / static_cast<double>(got * 2u)) : 0.0;
}

double renderAcRms(IDecoder& dec, std::uint32_t totalFrames)
{
    std::vector<float> all;
    all.reserve(totalFrames * 2u);
    std::vector<float> pcm(512 * 2, 0.0f);
    std::uint64_t got = 0;
    while (got < totalFrames) {
        const std::uint32_t ask = static_cast<std::uint32_t>(std::min<std::uint64_t>(512, totalFrames - got));
        const auto rr = dec.render(pcm.data(), ask, nullptr);
        all.insert(all.end(), pcm.begin(), pcm.begin() + rr.frames * 2u);
        got += rr.frames;
        if (rr.ended || rr.frames == 0) break;
    }
    if (all.empty()) return 0.0;
    double meanL = 0.0, meanR = 0.0;
    const std::size_t frames = all.size() / 2u;
    for (std::size_t i = 0; i < frames; ++i) {
        meanL += all[2 * i + 0];
        meanR += all[2 * i + 1];
    }
    meanL /= static_cast<double>(frames);
    meanR /= static_cast<double>(frames);
    double sumSq = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
        const double dl = all[2 * i + 0] - meanL;
        const double dr = all[2 * i + 1] - meanR;
        sumSq += dl * dl + dr * dr;
    }
    return std::sqrt(sumSq / static_cast<double>(frames * 2u));
}

} // namespace

TEST_CASE("format: rozpoznawanie rozszerzen i sygnatur S98, DRO i GYM")
{
    CHECK(format::isSupportedExtension("track.s98"));
    CHECK(format::isSupportedExtension("track.S98.GZ"));
    CHECK(format::isSupportedExtension("dosbox.dro"));
    CHECK(format::isSupportedExtension("dosbox.dro.gz"));
    CHECK(format::isSupportedExtension("genesis.gym"));
    CHECK(format::isSupportedExtension("genesis.gym.gz"));

    const Bytes s98 = makeSyntheticS98();
    const Bytes dro = makeSyntheticDroV2();
    const Bytes gymx = makeSyntheticGymx(true);
    const Bytes rawGym = makeRawGymStream();

    REQUIRE(format::identifyTrackFormat(s98) == format::TrackFormat::S98);
    REQUIRE(format::identifyTrackFormat(dro) == format::TrackFormat::Dro);
    REQUIRE(format::identifyTrackFormat(gymx) == format::TrackFormat::Gym);
    REQUIRE(format::identifyTrackFormat(rawGym) == format::TrackFormat::Gym);

    const Bytes zeros(64, 0x00);
    CHECK_FALSE(format::identifyTrackFormat(zeros).has_value());
}

TEST_CASE("S98: pre-walidacja v3, gzip, dekoder libvgm, oscyloskopy i pattern FM+PSG")
{
    const Bytes s98 = makeSyntheticS98();
    const Bytes s98Gz = gzipCompress(s98);

    auto ex = format::parseLibvgmExtra(s98);
    REQUIRE(ex.ok());
    CHECK(ex.value().format == format::TrackFormat::S98);
    REQUIRE(ex.value().header.chips.size() == 2);
    CHECK(ex.value().header.chips[0].type == ChipType::YM2413);
    CHECK(ex.value().header.chips[1].type == ChipType::AY8910);
    CHECK(ex.value().tags.trackEn == "PC-98 Sunrise");
    CHECK(ex.value().tags.authorEn == "Yuzo Test");
    CHECK(ex.value().tags.gameEn == "Retro Quest");
    CHECK(ex.value().tags.releaseDate == "1991");
    CHECK(ex.value().tags.systemEn == "NEC PC-9801");
    CHECK(ex.value().tags.converter == "ChipJuke Test");
    CHECK(ex.value().stream.totalSamples == 15435); // 35 tickow * 0.01 s * 44100 = 15435
    CHECK(ex.value().header.hasLoop());
    CHECK(ex.value().stream.loopStartSample == 4410); // 10 tickow * 0.01 s * 44100 = 4410

    auto loaded = loader::loadTrackFromMemory(s98Gz, "sunrise.s98.gz");
    REQUIRE(loaded.ok());
    CHECK(loaded.value().wasGzip);
    CHECK(loaded.value().formatKind == format::TrackFormat::S98);
    CHECK(loaded.value().isLibvgm());

    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.loopCount = 1;
    cfg.fadeMs = 50;

    auto dec = engine::makeDecoder(loaded.value().formatKind);
    auto openRes = dec->open(loaded.value().raw(), cfg);
    REQUIRE(openRes.ok());
    CHECK(openRes.value().format == "S98");
    REQUIRE(openRes.value().layout.devices.size() == 2);
    REQUIRE(dec->start().ok());

    const double fullRms = renderRms(*dec, 8192);
    CHECK(fullRms > 0.001);

    // Wyciszenie obu ukladow usuwa cala składowa zmienna (pomijamy 4 probki wygaszania bufora resamplera).
    REQUIRE(dec->seek(0).ok());
    MuteMask allMute;
    allMute.main = 0xFFFFFFFFu;
    dec->setMute(0, allMute);
    dec->setMute(1, allMute);
    {
        float settle[8] = {};
        (void)dec->render(settle, 4, nullptr);
    }
    CHECK(renderAcRms(*dec, 4096) < 1e-6);
    dec->setMute(0, MuteMask{});
    dec->setMute(1, MuteMask{});

    // ChannelScopeBank utrzymuje lockstep na kopiach S98Player.
    REQUIRE(dec->seek(0).ok());
    auto trackPtr = std::make_shared<const loader::LoadedTrack>(loaded.value());
    engine::ChannelScopeBank scopes;
    scopes.bind(trackPtr, cfg, openRes.value(), *dec);
    while (scopes.needsSync()) {
        scopes.syncStep(dec->positionFrames(), std::chrono::milliseconds(50));
    }
    CHECK(scopes.syncedCount() > 0);
    std::vector<float> buf(512 * 2, 0.0f);
    for (int step = 0; step < 8; ++step) {
        const SampleTime startPos = dec->positionFrames();
        const auto rr = dec->render(buf.data(), 512, nullptr);
        if (rr.frames > 0) scopes.render(rr.frames, startPos, nullptr);
    }

    // chipstate::buildPattern wykrywa nuty na YM2413 oraz AY8910 i wiersz petli.
    chipstate::PatternOptions popt;
    popt.rowTicks = 735;
    auto pat = chipstate::buildPattern(loaded.value().raw(), loaded.value().header, loaded.value().stream, popt);
    REQUIRE(pat.ok());
    CHECK(pat.value().loopStartRow == 6); // 4410 / 735 == 6
    bool sawYmNote = false;
    bool sawAyNote = false;
    bool sawNoteOff = false;
    for (std::uint64_t r = 0; r < pat.value().rowCount; ++r) {
        for (std::size_t c = 0; c < pat.value().channels.size(); ++c) {
            const auto& cell = pat.value().at(r, c);
            if (cell.note >= 1 && cell.note <= 120) {
                if (pat.value().channels[c].type == ChipType::YM2413) sawYmNote = true;
                if (pat.value().channels[c].type == ChipType::AY8910) sawAyNote = true;
            }
            if (cell.note == chipstate::kNoteOff) sawNoteOff = true;
        }
    }
    CHECK(sawYmNote);
    CHECK(sawAyNote);
    CHECK(sawNoteOff);
}

TEST_CASE("DRO: pre-walidacja v2 DualOPL2->OPL3, 4-op, dekoder i pattern OPL")
{
    const Bytes dro = makeSyntheticDroV2(true);
    auto ex = format::parseLibvgmExtra(dro);
    REQUIRE(ex.ok());
    CHECK(ex.value().format == format::TrackFormat::Dro);
    REQUIRE(ex.value().header.chips.size() == 1);
    CHECK(ex.value().header.chips[0].type == ChipType::YMF262);
    CHECK((ex.value().stream.opl3FourOp[0] & 0x02u) != 0);
    CHECK(ex.value().stream.totalSamples == 6615); // 150 ms * 44100 / 1000 = 6615

    auto loaded = loader::loadTrackFromMemory(dro, "adlib.dro");
    REQUIRE(loaded.ok());
    CHECK(loaded.value().formatKind == format::TrackFormat::Dro);

    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    auto dec = engine::makeDecoder(loaded.value().formatKind);
    auto openRes = dec->open(loaded.value().raw(), cfg);
    REQUIRE(openRes.ok());
    CHECK(openRes.value().format == "DRO");
    REQUIRE(dec->start().ok());
    CHECK(renderRms(*dec, 4096) > 0.0005);

    chipstate::PatternOptions popt;
    popt.rowTicks = 735;
    auto pat = chipstate::buildPattern(loaded.value().raw(), loaded.value().header, loaded.value().stream, popt);
    REQUIRE(pat.ok());
    bool sawOplNote = false;
    bool sawOplOff = false;
    for (const auto& cell : pat.value().cells) {
        if (cell.note >= 1 && cell.note <= 120) sawOplNote = true;
        if (cell.note == chipstate::kNoteOff) sawOplOff = true;
    }
    CHECK(sawOplNote);
    CHECK(sawOplOff);
}

TEST_CASE("GYM: skompresowany zlibem GYMX + surowy GYM, dekoder i pattern YM2612+SN76496")
{
    const Bytes gymx = makeSyntheticGymx(true);
    auto ex = format::parseLibvgmExtra(gymx);
    REQUIRE(ex.ok());
    CHECK(ex.value().format == format::TrackFormat::Gym);
    CHECK_FALSE(ex.value().unpackedGym.empty());
    CHECK(ex.value().tags.trackEn == "Green Hill Synth");
    CHECK(ex.value().tags.gameEn == "Sonic Test");
    CHECK(ex.value().tags.authorEn == "Sega Sound Team");
    CHECK(ex.value().stream.totalSamples == 12u * 735u);
    CHECK(ex.value().header.hasLoop());
    CHECK(ex.value().stream.loopStartSample == 4u * 735u);

    auto loaded = loader::loadTrackFromMemory(gymx, "sonic.gym");
    REQUIRE(loaded.ok());
    CHECK(loaded.value().formatKind == format::TrackFormat::Gym);

    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.loopCount = 1;
    auto dec = engine::makeDecoder(loaded.value().formatKind);
    auto openRes = dec->open(loaded.value().raw(), cfg);
    REQUIRE(openRes.ok());
    CHECK(openRes.value().format == "GYM");
    REQUIRE(openRes.value().layout.devices.size() == 2);
    REQUIRE(dec->start().ok());
    CHECK(renderRms(*dec, 4096) > 0.0005);

    chipstate::PatternOptions popt;
    popt.rowTicks = 735;
    auto pat = chipstate::buildPattern(loaded.value().raw(), loaded.value().header, loaded.value().stream, popt);
    REQUIRE(pat.ok());
    CHECK(pat.value().loopStartRow == 4);
    bool sawYm2612 = false;
    bool sawPsg = false;
    for (std::uint64_t r = 0; r < pat.value().rowCount; ++r) {
        for (std::size_t c = 0; c < pat.value().channels.size(); ++c) {
            const auto& cell = pat.value().at(r, c);
            if (cell.note >= 1 && cell.note <= 120) {
                if (pat.value().channels[c].type == ChipType::YM2612) sawYm2612 = true;
                if (pat.value().channels[c].type == ChipType::SN76496) sawPsg = true;
            }
        }
    }
    CHECK(sawYm2612);
    CHECK(sawPsg);

    // Surowy GYM (bez naglowka GYMX) tez sie wczytuje i dekoduje.
    const Bytes rawGym = makeRawGymStream();
    auto rawLoaded = loader::loadTrackFromMemory(rawGym, "raw.gym");
    REQUIRE(rawLoaded.ok());
    CHECK(rawLoaded.value().formatKind == format::TrackFormat::Gym);
}

TEST_CASE("format: pre-walidacja odrzuca uszkodzone pliki S98, DRO i GYM")
{
    SUBCASE("S98: przepelnienie varint >= 32 bitow")
    {
        Bytes bad = makeSyntheticS98();
        const std::size_t dataOfs = 0x40;
        bad[dataOfs + 0] = 0xFE;
        bad[dataOfs + 1] = 0x80;
        bad[dataOfs + 2] = 0x80;
        bad[dataOfs + 3] = 0x80;
        bad[dataOfs + 4] = 0x80;
        bad[dataOfs + 5] = 0x10; // > 0x0F przy przesunieciu 28 bitow
        auto r = format::parseLibvgmExtra(bad);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().code == ErrorCode::BadCommandStream);
    }

    SUBCASE("S98 v2: tablica urzadzen ograniczona do 16 wpisow (jak v3)")
    {
        auto makeV2 = [](std::uint32_t devCount) {
            const std::size_t dataOfs = 0x20 + (static_cast<std::size_t>(devCount) + 1u) * 0x10u;
            Bytes f(dataOfs + 1, 0);
            std::memcpy(f.data(), "S982", 4);
            putLe32(f, 0x04, 10);
            putLe32(f, 0x08, 1000);
            putLe32(f, 0x14, static_cast<std::uint32_t>(dataOfs));
            for (std::uint32_t i = 0; i < devCount; ++i) {
                putLe32(f, 0x20 + i * 0x10u, 6);           // YM2413
                putLe32(f, 0x24 + i * 0x10u, 3579545u);
            }
            f[dataOfs] = 0xFD; // koniec danych
            return f;
        };
        auto r17 = format::parseLibvgmExtra(makeV2(17));
        REQUIRE_FALSE(r17.ok());
        CHECK(r17.error().code == ErrorCode::LimitExceeded);
        CHECK(r17.error().message.find("too many S98 devices") != std::string::npos);
        auto r1 = format::parseLibvgmExtra(makeV2(1));
        CHECK(r1.ok());
    }

    SUBCASE("S98 v3: zbyt wiele urzadzen (> 16)")
    {
        Bytes bad = makeSyntheticS98();
        putLe32(bad, 0x1C, 100);
        auto r = format::parseLibvgmExtra(bad);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().code == ErrorCode::LimitExceeded);
    }

    SUBCASE("DRO v2: nieparzysta liczba bajtow strumienia i ucieta mapa rejestrow")
    {
        Bytes odd = makeSyntheticDroV2();
        odd.push_back(0x00);
        auto r1 = format::parseLibvgmExtra(odd);
        REQUIRE_FALSE(r1.ok());
        CHECK(r1.error().code == ErrorCode::Truncated);

        Bytes truncMap(0x1C, 0);
        std::memcpy(truncMap.data(), "DBRAWOPL", 8);
        putLe16(truncMap, 0x08, 2);
        truncMap[0x19] = 32; // mapa deklaruje 32 bajty, ale bufor ma tylko 2 bajty za naglowkiem
        auto r2 = format::parseLibvgmExtra(truncMap);
        REQUIRE_FALSE(r2.ok());
        CHECK(r2.error().code == ErrorCode::Truncated);
    }

    SUBCASE("GYMX: uszkodzony strumien zlib oraz nieprawidlowy bajt komendy")
    {
        Bytes badZlib = makeSyntheticGymx(true);
        badZlib[0x1AE] ^= 0xFFu;
        badZlib[0x1AF] ^= 0xFFu;
        auto r1 = format::parseLibvgmExtra(badZlib);
        REQUIRE_FALSE(r1.ok());
        CHECK(r1.error().code == ErrorCode::DecompressionFailed);

        Bytes badCmd = makeSyntheticGymx(false);
        badCmd[0x1AC] = 0x7F; // nieznana komenda GYM
        auto r2 = format::parseLibvgmExtra(badCmd);
        REQUIRE_FALSE(r2.ok());
        CHECK(r2.error().code == ErrorCode::BadCommandStream);
    }
}

TEST_CASE("app: AppController laduje plik S98 i buduje widok patternu")
{
    const fs::path tmpDir = fs::temp_directory_path() / "chipjuke_s98_test";
    std::error_code ec;
    fs::create_directories(tmpDir, ec);
    const fs::path s98Path = tmpDir / "pc98_test.s98";
    {
        const Bytes s98 = makeSyntheticS98();
        std::ofstream out(s98Path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(s98.data()), static_cast<std::streamsize>(s98.size()));
    }

    auto meta = library::readTrackMeta(s98Path);
    REQUIRE(meta.ok());
    CHECK(meta.value().trackEn == "PC-98 Sunrise");
    CHECK(meta.value().durationMs > 0);

    {
        app::ControllerOptions opts;
        opts.nullAudio = true;
        opts.autoplay = false;
        app::AppController ctrl(opts);
        REQUIRE(ctrl.start());
        ctrl.loadFile(s98Path);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            ctrl.pump();
            if (ctrl.view().hasTrack() && ctrl.view().pattern != nullptr) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(ctrl.view().hasTrack());
        REQUIRE(ctrl.view().info != nullptr);
        REQUIRE(ctrl.view().pattern != nullptr);
        CHECK(ctrl.view().info->format == "S98");
        CHECK(ctrl.view().pattern->channels.size() >= 2);
    }
    fs::remove_all(tmpDir, ec);
}
