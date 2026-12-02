// Testy jednostkowe i integracyjne obslugi Commodore 64 SID (PSID / RSID v1..v4, 1SID / 2SID).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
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

void putBe16(Bytes& b, std::size_t ofs, std::uint16_t v)
{
    b[ofs + 0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    b[ofs + 1] = static_cast<std::uint8_t>(v & 0xFFu);
}

void putBe32(Bytes& b, std::size_t ofs, std::uint32_t v)
{
    b[ofs + 0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    b[ofs + 1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    b[ofs + 2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    b[ofs + 3] = static_cast<std::uint8_t>(v & 0xFFu);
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

// Buduje prawdziwy sterownik 6502 (PSID v2 lub v3 2SID) ladowany pod $1000 (init=$1000, play=$1040):
//  - podsciezka 1 (indeks 0): Voice 1 = A4 (MIDI 69, Sawtooth $21), Voice 2 = C4 (MIDI 60, Triangle $11)
//  - podsciezka 2 (indeks 1): Voice 1 = E5 (MIDI 76, Sawtooth $21), Voice 2 = C4 (MIDI 60, Triangle $11)
//  - w wariancie 2SID (PSID v3, drugi uklad pod $D420): SID #2 Voice 1 = C5 (MIDI 72, Pulse $41)
//  - co 16 ramek VBI: ramka 0 = Gate ON, ramka 10 = Gate OFF (kNoteOff "===").
Bytes makeSyntheticPsid(bool twoSid = false)
{
    Bytes ram(0x100, 0x00);

    // --- INIT ($1000) ---
    std::size_t p = 0x00;
    auto b1 = [&](std::uint8_t op) { ram[p++] = op; };
    auto b2 = [&](std::uint8_t op, std::uint8_t a) { ram[p++] = op; ram[p++] = a; };
    auto b3 = [&](std::uint8_t op, std::uint16_t addr) {
        ram[p++] = op;
        ram[p++] = static_cast<std::uint8_t>(addr & 0xFFu);
        ram[p++] = static_cast<std::uint8_t>((addr >> 8) & 0xFFu);
    };

    b3(0x8D, 0x10F0); // STA $10F0 (numer podsciezki z A)
    b2(0xA9, 0x00);   // LDA #$00
    b3(0x8D, 0x10F1); // STA $10F1 (licznik ramek)
    b2(0xA9, 0x0F);   // LDA #$0F
    b3(0x8D, 0xD418); // STA $D418 (glosnosc SID #1 = 15)
    if (twoSid) b3(0x8D, 0xD438); // STA $D438 (glosnosc SID #2 = 15)
    b2(0xA9, 0x09);   // LDA #$09
    b3(0x8D, 0xD405); // STA $D405 (AD glosu 1)
    b3(0x8D, 0xD40C); // STA $D40C (AD glosu 2)
    if (twoSid) b3(0x8D, 0xD425); // STA $D425 (SID #2 AD glosu 1)
    b2(0xA9, 0xF0);   // LDA #$F0
    b3(0x8D, 0xD406); // STA $D406 (SR glosu 1)
    if (twoSid) b3(0x8D, 0xD426); // STA $D426 (SID #2 SR glosu 1)
    b2(0xA9, 0xC0);   // LDA #$C0
    b3(0x8D, 0xD40D); // STA $D40D (SR glosu 2)
    b2(0xA9, 0x08);   // LDA #$08
    b3(0x8D, 0xD423); // STA $D423 (SID #2 PW hi = $08)
    b1(0x60);         // RTS
    REQUIRE(p <= 0x40);

    // --- PLAY ($1040) ---
    p = 0x40;
    b3(0xAD, 0x10F1); // LDA $10F1
    b3(0xEE, 0x10F1); // INC $10F1
    b2(0x29, 0x0F);   // AND #$0F
    const std::size_t beqNoteOnPos = p;
    b2(0xF0, 0x00);   // BEQ note_on (uzupelnimy przesuniecie)
    b2(0xC9, 0x0A);   // CMP #$0A
    const std::size_t bneExitPos = p;
    b2(0xD0, 0x00);   // BNE exit_rts

    // note_off:
    b2(0xA9, 0x20);   // LDA #$20 (Sawtooth, Gate OFF)
    b3(0x8D, 0xD404); // STA $D404
    b2(0xA9, 0x10);   // LDA #$10 (Triangle, Gate OFF)
    b3(0x8D, 0xD40B); // STA $D40B
    if (twoSid) {
        b2(0xA9, 0x40);   // LDA #$40 (Pulse, Gate OFF)
        b3(0x8D, 0xD424); // STA $D424
    }
    const std::size_t exitRtsPos = p;
    b1(0x60);         // RTS

    // note_on:
    const std::size_t noteOnPos = p;
    b3(0xAD, 0x10F0); // LDA $10F0 (songIdx)
    const std::size_t bneSong2Pos = p;
    b2(0xD0, 0x00);   // BNE song2
    // song1: A4 ($1D44)
    b2(0xA9, 0x44); b3(0x8D, 0xD400);
    b2(0xA9, 0x1D); b3(0x8D, 0xD401);
    const std::size_t jmpAfterFreqPos = p;
    b3(0x4C, 0x0000); // JMP after_freq

    // song2: E5 ($2BDA)
    const std::size_t song2Pos = p;
    b2(0xA9, 0xDA); b3(0x8D, 0xD400);
    b2(0xA9, 0x2B); b3(0x8D, 0xD401);

    // after_freq:
    const std::size_t afterFreqPos = p;
    b2(0xA9, 0x21); b3(0x8D, 0xD404); // Voice 1 Sawtooth + Gate ON
    b2(0xA9, 0x67); b3(0x8D, 0xD407); // Voice 2 C4 ($1167)
    b2(0xA9, 0x11); b3(0x8D, 0xD408);
    b2(0xA9, 0x11); b3(0x8D, 0xD40B); // Voice 2 Triangle + Gate ON
    if (twoSid) {
        b2(0xA9, 0xCE); b3(0x8D, 0xD420); // SID #2 Voice 1 C5 ($22CE)
        b2(0xA9, 0x22); b3(0x8D, 0xD421);
        b2(0xA9, 0x41); b3(0x8D, 0xD424); // SID #2 Pulse + Gate ON
    }
    b1(0x60); // RTS
    REQUIRE(p <= 0xF0);

    // Uzupelnij skoki wzgledne i bezwzgledne.
    ram[beqNoteOnPos + 1] = static_cast<std::uint8_t>(noteOnPos - (beqNoteOnPos + 2));
    ram[bneExitPos + 1] = static_cast<std::uint8_t>(exitRtsPos - (bneExitPos + 2));
    ram[bneSong2Pos + 1] = static_cast<std::uint8_t>(song2Pos - (bneSong2Pos + 2));
    ram[jmpAfterFreqPos + 1] = static_cast<std::uint8_t>((0x1000u + afterFreqPos) & 0xFFu);
    ram[jmpAfterFreqPos + 2] = static_cast<std::uint8_t>(((0x1000u + afterFreqPos) >> 8) & 0xFFu);

    Bytes out(0x7C + 2 + ram.size(), 0);
    std::memcpy(out.data(), "PSID", 4);
    putBe16(out, 0x04, twoSid ? 3 : 2); // wersja 2 lub 3
    putBe16(out, 0x06, 0x007C);         // dataOffset
    putBe16(out, 0x08, 0x0000);         // loadAddr = 0 (osadzony na poczatku danych)
    putBe16(out, 0x0A, 0x1000);         // initAddr
    putBe16(out, 0x0C, 0x1040);         // playAddr
    putBe16(out, 0x0E, 2);              // 2 podsciezki
    putBe16(out, 0x10, 1);              // domyslna podsciezka = 1 (1-based)
    putBe32(out, 0x12, 0x00000000u);    // PAL 50 Hz VBI
    // CP1252 en-dash 0x96 w tytule do testu konwersji CP1252 -> UTF-8:
    const char titleCp1252[] = "Commando \x96 Theme";
    std::memcpy(&out[0x16], titleCp1252, sizeof(titleCp1252) - 1);
    std::memcpy(&out[0x36], "Rob Hubbard Test", 16);
    std::memcpy(&out[0x56], "1985 Elite", 10);
    // flags: PAL (bit 2 = 0x04) + MOS6581 dla SID1 (bit 4 = 0x10) + CSG8580 dla SID2 (bit 7 = 0x80)
    putBe16(out, 0x76, twoSid ? 0x0094u : 0x0014u);
    if (twoSid) out[0x7A] = 0x42; // drugi SID pod $D420

    // Osadzony adres ladowania little-endian $1000 + kod 6502:
    out[0x7C] = 0x00;
    out[0x7D] = 0x10;
    std::memcpy(&out[0x7E], ram.data(), ram.size());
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

} // namespace

TEST_CASE("SID: rozpoznawanie rozszerzen, pre-walidacja PSID v2 i konwersja CP1252")
{
    CHECK(format::isSupportedExtension("commando.sid"));
    CHECK(format::isSupportedExtension("commando.PSID"));
    CHECK(format::isSupportedExtension("real_c64.rsid"));
    CHECK(format::isSupportedExtension("commando.sid.gz"));

    const Bytes sid = makeSyntheticPsid(false);
    REQUIRE(format::identifyTrackFormat(sid) == format::TrackFormat::Sid);

    auto sh = format::parseSidHeader(sid);
    REQUIRE(sh.ok());
    CHECK(sh.value().format == format::TrackFormat::Sid);
    CHECK(sh.value().formatLabel == "PSID v2");
    CHECK(sh.value().trackCount == 2);
    CHECK(sh.value().defaultSubtrack == 0);
    // 0x96 z CP1252 zmapowane na UTF-8 U+2013 ("\xE2\x80\x93"):
    CHECK(sh.value().tags.trackEn == "Commando \xE2\x80\x93 Theme");
    CHECK(sh.value().tags.authorEn == "Rob Hubbard Test");
    CHECK(sh.value().tags.releaseDate == "1985 Elite");
    CHECK(sh.value().tags.systemEn == "Commodore 64 (MOS 6581)");
}

TEST_CASE("SID: dekodowanie audio reSIDfp, podsciezki, wyciszanie glosow w locie, seek i ChannelScopeBank")
{
    const Bytes sid = makeSyntheticPsid(false);
    const Bytes sidGz = gzipCompress(sid);

    auto loaded = loader::loadTrackFromMemory(sidGz, "commando.sid.gz", {}, {}, 0);
    REQUIRE(loaded.ok());
    CHECK(loaded.value().wasGzip);
    CHECK(loaded.value().isSid());
    CHECK(loaded.value().subtrackCount == 2);

    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.defaultTrackSeconds = 4;
    cfg.fadeMs = 100;
    cfg.subtrack = 0;

    auto dec = engine::makeDecoder(loaded.value().formatKind);
    auto openRes = dec->open(loaded.value().raw(), cfg);
    REQUIRE(openRes.ok());
    CHECK(openRes.value().format == "PSID v2");
    REQUIRE(openRes.value().layout.devices.size() == 1);
    CHECK(openRes.value().layout.devices[0].channelCount == 4);
    REQUIRE(dec->start().ok());

    const double rmsFull = renderRms(*dec, 16384);
    CHECK(rmsFull > 0.01);

    // Wyciszenie wszystkich 4 kanalow natychmiast zeruje nowo generowane probki (po oproznieniu krotkiego FIFO ~180 probek).
    MuteMask muteAll;
    muteAll.main = 0x0Fu;
    dec->setMute(0, muteAll);
    {
        std::vector<float> drain(256 * 2, 0.0f);
        (void)dec->render(drain.data(), 256, nullptr);
    }
    CHECK(renderRms(*dec, 4096) < 1e-6);

    // Przywrocenie glosu 1 wznawia dzwiek.
    MuteMask onlyVoice1Muted;
    onlyVoice1Muted.main = 0x0Eu; // zostaw tylko Voice 1 (bit 0 = 0)
    dec->setMute(0, onlyVoice1Muted);
    CHECK(renderRms(*dec, 8192) > 0.005);
    dec->setMute(0, MuteMask{});

    // Seek do 1 s i z powrotem do 0 dziala deterministycznie.
    REQUIRE(dec->seek(44100).ok());
    CHECK(dec->positionFrames() == 44100);
    CHECK(renderRms(*dec, 4096) > 0.005);
    REQUIRE(dec->seek(0).ok());

    // ChannelScopeBank utrzymuje dokladny lockstep 4 kopii z glownym dekoderem (powerOnDelay = 0).
    auto trackPtr = std::make_shared<const loader::LoadedTrack>(loaded.value());
    engine::ChannelScopeBank scopes;
    scopes.bind(trackPtr, cfg, openRes.value(), *dec);
    while (scopes.needsSync()) {
        scopes.syncStep(dec->positionFrames(), std::chrono::milliseconds(50));
    }
    CHECK(scopes.syncedCount() == 4);
    std::vector<float> buf(512 * 2, 0.0f);
    for (int step = 0; step < 12; ++step) {
        const SampleTime startPos = dec->positionFrames();
        const auto rr = dec->render(buf.data(), 512, nullptr);
        if (rr.frames > 0) scopes.render(rr.frames, startPos, nullptr);
    }
    CHECK(scopes.syncedCount() == 4);
}

TEST_CASE("SID: buildSidPattern dekoduje dokladne nuty MIDI, fale i NoteOff na 1SID i 2SID")
{
    SUBCASE("PSID v2 podsciezka 0 (A4 + C4) vs podsciezka 1 (E5 + C4)")
    {
        const Bytes sid = makeSyntheticPsid(false);
        auto sh = format::parseSidHeader(sid);
        REQUIRE(sh.ok());

        chipstate::PatternOptions opt;
        opt.rowTicks = 882; // 20 ms (1 ramka PAL 50 Hz)
        opt.maxRows = 40;

        auto pat0 = chipstate::buildSidPattern(sid, sh.value(), 0, opt);
        REQUIRE(pat0.ok());
        REQUIRE(pat0.value().channels.size() == 4);

        bool sawA4Saw = false;
        bool sawC4Tri = false;
        bool sawOff1 = false;
        for (std::uint64_t r = 0; r < pat0.value().rowCount; ++r) {
            const auto& v1 = pat0.value().at(r, 0);
            const auto& v2 = pat0.value().at(r, 1);
            if (v1.note == 69 && v1.instrument == 0x02) sawA4Saw = true;
            if (v2.note == 60 && v2.instrument == 0x01) sawC4Tri = true;
            if (v1.note == chipstate::kNoteOff) sawOff1 = true;
        }
        CHECK(sawA4Saw);
        CHECK(sawC4Tri);
        CHECK(sawOff1);

        auto pat1 = chipstate::buildSidPattern(sid, sh.value(), 1, opt);
        REQUIRE(pat1.ok());
        bool sawE5Saw = false;
        for (std::uint64_t r = 0; r < pat1.value().rowCount; ++r) {
            const auto& v1 = pat1.value().at(r, 0);
            if (v1.note == 76 && v1.instrument == 0x02) sawE5Saw = true;
        }
        CHECK(sawE5Saw);
    }

    SUBCASE("PSID v3 stereo 2SID ($D400 + $D420)")
    {
        const Bytes sid2 = makeSyntheticPsid(true);
        auto sh = format::parseSidHeader(sid2);
        REQUIRE(sh.ok());

        DecoderConfig cfg;
        cfg.sampleRate = 44100;
        cfg.defaultTrackSeconds = 2;
        auto dec = engine::makeSidDecoder();
        auto openRes = dec->open(sid2, cfg);
        REQUIRE(openRes.ok());
        REQUIRE(openRes.value().layout.devices.size() == 2);
        CHECK(openRes.value().layout.channels.size() == 8);
        REQUIRE(dec->start().ok());
        CHECK(renderRms(*dec, 8192) > 0.01);

        chipstate::PatternOptions opt;
        opt.rowTicks = 882;
        opt.maxRows = 32;
        auto pat = chipstate::buildSidPattern(sid2, sh.value(), 0, opt);
        REQUIRE(pat.ok());
        REQUIRE(pat.value().channels.size() == 8);

        bool sawSid2C5Pulse = false;
        for (std::uint64_t r = 0; r < pat.value().rowCount; ++r) {
            const auto& sid2v1 = pat.value().at(r, 4); // SID #2 Voice 1
            if (sid2v1.note == 72 && sid2v1.instrument == 0x04) sawSid2C5Pulse = true;
        }
        CHECK(sawSid2C5Pulse);
    }
}

TEST_CASE("format/sid: pre-walidacja odrzuca uszkodzone naglowki PSID i RSID")
{
    SUBCASE("przekroczenie 64 KiB pamieci C64")
    {
        Bytes bad = makeSyntheticPsid(false);
        // Osadzony loadAddr = $FF80 przy 256 bajtach danych przekracza $10000:
        bad[0x7C] = 0x80;
        bad[0x7D] = 0xFF;
        auto r = format::parseSidHeader(bad);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().code == ErrorCode::BadHeader);
    }

    SUBCASE("RSID z niezerowym playAddr lub adresem ponizej $07E8")
    {
        Bytes rsid = makeSyntheticPsid(false);
        std::memcpy(rsid.data(), "RSID", 4);
        // playAddr wciaz wynosi $1040 -> niedozwolone w RSID
        auto r1 = format::parseSidHeader(rsid);
        REQUIRE_FALSE(r1.ok());
        CHECK(r1.error().code == ErrorCode::BadHeader);

        putBe16(rsid, 0x0C, 0x0000); // wyzeruj playAddr
        rsid[0x7C] = 0x00;
        rsid[0x7D] = 0x04; // $0400 < $07E8 -> niedozwolone w RSID
        auto r2 = format::parseSidHeader(rsid);
        REQUIRE_FALSE(r2.ok());
        CHECK(r2.error().code == ErrorCode::BadHeader);
    }

    SUBCASE("zbyt duza liczba podsciezek (> 256)")
    {
        Bytes bad = makeSyntheticPsid(false);
        putBe16(bad, 0x0E, 300);
        auto r = format::parseSidHeader(bad);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().code == ErrorCode::LimitExceeded);
    }
}

TEST_CASE("app/sid: AppController laduje wielosciezkowy plik SID i mapuje kolumny 1:1")
{
    const fs::path tmpDir = fs::temp_directory_path() / "chipjuke_sid_test";
    std::error_code ec;
    fs::create_directories(tmpDir, ec);
    const fs::path sidPath = tmpDir / "hubbard_test.sid";
    {
        const Bytes sid = makeSyntheticPsid(false);
        std::ofstream out(sidPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(sid.data()), static_cast<std::streamsize>(sid.size()));
    }

    auto meta = library::readTrackMeta(sidPath);
    REQUIRE(meta.ok());
    CHECK(meta.value().subtrackCount == 2);
    CHECK(meta.value().authorEn == "Rob Hubbard Test");

    {
        app::ControllerOptions opts;
        opts.nullAudio = true;
        opts.autoplay = false;
        app::AppController ctrl(opts);
        REQUIRE(ctrl.start());
        ctrl.loadFile(sidPath);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            ctrl.pump();
            if (ctrl.view().hasTrack() && ctrl.view().pattern != nullptr) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(ctrl.view().hasTrack());
        REQUIRE(ctrl.view().info != nullptr);
        REQUIRE(ctrl.view().pattern != nullptr);
        CHECK(ctrl.view().info->format == "PSID v2");

        const auto colMap = ui::mapPatternColumns(ctrl.view().info->layout, ctrl.view().pattern.get());
        REQUIRE(colMap.size() == 4);
        for (int i = 0; i < 4; ++i) CHECK(colMap[static_cast<std::size_t>(i)] == i);
    }
    fs::remove_all(tmpDir, ec);
}

namespace {

// PSID v2 z jednym utworem: kod 6502 ladowany pod $1000 (init = $1000, play = $1040).
Bytes makePsidFromCode(const Bytes& init, const Bytes& play)
{
    REQUIRE(init.size() <= 0x40);
    Bytes ram(0x80, 0x60); // RTS jako wypelnienie
    std::memcpy(ram.data(), init.data(), init.size());
    std::memcpy(ram.data() + 0x40, play.data(), play.size());

    Bytes out(0x7C + 2 + ram.size(), 0);
    std::memcpy(out.data(), "PSID", 4);
    putBe16(out, 0x04, 2);
    putBe16(out, 0x06, 0x007C);
    putBe16(out, 0x08, 0x0000);
    putBe16(out, 0x0A, 0x1000);
    putBe16(out, 0x0C, 0x1040);
    putBe16(out, 0x0E, 1);
    putBe16(out, 0x10, 1);
    putBe16(out, 0x76, 0x0024u); // PAL, CSG8580 (bez przeciekow DAC 6581, ktore zaciemniaja porownania)
    out[0x7C] = 0x00;
    out[0x7D] = 0x10;
    std::memcpy(&out[0x7E], ram.data(), ram.size());
    return out;
}

double rmsOf(const std::vector<float>& pcm)
{
    if (pcm.empty()) return 0.0;
    double sum = 0.0;
    for (float v : pcm) sum += static_cast<double>(v) * static_cast<double>(v);
    return std::sqrt(sum / static_cast<double>(pcm.size()));
}

std::vector<float> renderAll(IDecoder& dec, std::uint32_t frames)
{
    std::vector<float> all;
    std::vector<float> pcm(512 * 2, 0.0f);
    std::uint32_t got = 0;
    while (got < frames) {
        const auto rr = dec.render(pcm.data(), std::min<std::uint32_t>(512, frames - got), nullptr);
        all.insert(all.end(), pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(rr.frames * 2u));
        got += rr.frames;
        if (rr.ended || rr.frames == 0) break;
    }
    return all;
}

std::unique_ptr<IDecoder> openSid(const Bytes& sid, std::uint32_t loopCount = 2)
{
    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.defaultTrackSeconds = 300;
    cfg.fadeMs = 100;
    cfg.loopCount = loopCount;
    auto dec = engine::makeSidDecoder();
    REQUIRE(dec->open(sid, cfg).ok());
    REQUIRE(dec->start().ok());
    return dec;
}

} // namespace

TEST_CASE("SID: fadeOut konczy utwor takze przy petli bez konca")
{
    auto dec = openSid(makeSyntheticPsid(false), 0);
    (void)renderAll(*dec, 4410);
    dec->fadeOut();
    const auto rest = renderAll(*dec, 44100 * 10);
    // 100 ms wyciszenia = 4410 klatek, potem koniec (wczesniej render gral cisze bez konca).
    CHECK(rest.size() / 2u <= 4410u);
    std::vector<float> pcm(64, 0.0f);
    CHECK(dec->render(pcm.data(), 32, nullptr).ended);
}

TEST_CASE("SID: wyciszony glos 3 nie zmienia odczytu OSC3 przez utwor")
{
    // Glos 1: pila z czestotliwoscia (bajt wyzszy) brana co ramke z OSC3 ($D41B).
    // Glos 3: szum bez obwiedni (cichy), sluzy tylko jako zrodlo liczb losowych.
    const Bytes init{
        0xA9, 0x0F, 0x8D, 0x18, 0xD4, // LDA #$0F, STA $D418
        0xA9, 0x00, 0x8D, 0x05, 0xD4, // LDA #$00, STA $D405 (AD glosu 1)
        0xA9, 0xF0, 0x8D, 0x06, 0xD4, // LDA #$F0, STA $D406 (SR glosu 1)
        0xA9, 0x21, 0x8D, 0x04, 0xD4, // LDA #$21, STA $D404 (pila + gate)
        0xA9, 0xFF, 0x8D, 0x0E, 0xD4, // LDA #$FF, STA $D40E
        0x8D, 0x0F, 0xD4,             // STA $D40F (czestotliwosc glosu 3)
        0xA9, 0x80, 0x8D, 0x12, 0xD4, // LDA #$80, STA $D412 (szum, gate off)
        0x60,
    };
    const Bytes play{
        0xAD, 0x1B, 0xD4, // LDA $D41B (OSC3)
        0x8D, 0x01, 0xD4, // STA $D401
        0x60,
    };
    const Bytes sid = makePsidFromCode(init, play);

    auto plain = openSid(sid);
    auto soloV1 = openSid(sid);
    MuteMask m;
    m.main = 0x0Eu; // wyciszone glosy 2, 3 i Digi - slychac tylko glos 1
    soloV1->setMute(0, m);

    const auto a = renderAll(*plain, 44100);
    const auto b = renderAll(*soloV1, 44100);
    REQUIRE(a.size() == b.size());
    std::vector<float> diff(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) diff[i] = a[i] - b[i];
    // Bez cienia OSC3 glos 1 dostaje stala czestotliwosc i roznica jest rzedu samego sygnalu.
    CHECK(rmsOf(a) > 0.01);
    CHECK(rmsOf(diff) < 0.02 * rmsOf(a));
}

TEST_CASE("SID: wyciszony kanal Digi przepuszcza rzadkie zmiany glosnosci")
{
    // Glos 1 gra pile; po 25 ramkach utwor ustawia glosnosc 0 jednym zapisem $D418.
    const Bytes init{
        0xA9, 0x0F, 0x8D, 0x18, 0xD4, // LDA #$0F, STA $D418
        0xA9, 0x00, 0x8D, 0x05, 0xD4, // AD glosu 1
        0xA9, 0xF0, 0x8D, 0x06, 0xD4, // SR glosu 1
        0xA9, 0x1D, 0x8D, 0x01, 0xD4, // czestotliwosc (bajt wyzszy)
        0xA9, 0x21, 0x8D, 0x04, 0xD4, // pila + gate
        0xA9, 0x00, 0x8D, 0xF1, 0x10, // licznik ramek = 0
        0x60,
    };
    const Bytes play{
        0xEE, 0xF1, 0x10, // INC $10F1
        0xAD, 0xF1, 0x10, // LDA $10F1
        0xC9, 0x19,       // CMP #25
        0xD0, 0x05,       // BNE +5 (RTS)
        0xA9, 0x00,       // LDA #$00
        0x8D, 0x18, 0xD4, // STA $D418
        0x60,
    };
    const Bytes sid = makePsidFromCode(init, play);
    auto quietAfter = [&](bool muteDigi, double& loudRms) {
        auto dec = openSid(sid);
        if (muteDigi) {
            MuteMask m;
            m.main = 0x08u; // tylko Digi
            dec->setMute(0, m);
        }
        loudRms = rmsOf(renderAll(*dec, 22050)); // 0.5 s = 25 ramek PAL
        (void)renderAll(*dec, 4410);             // przejscie
        return rmsOf(renderAll(*dec, 22050));
    };
    double loudPlain = 0.0;
    double loudMuted = 0.0;
    const double quietPlain = quietAfter(false, loudPlain);
    const double quietMuted = quietAfter(true, loudMuted);
    CHECK(loudPlain > 0.01);
    CHECK(quietPlain < 0.3 * loudPlain);
    // Wczesniej wyciszony Digi trzymal glosnosc 15 i utwor nie cichl.
    CHECK(quietMuted < 0.3 * loudMuted);
    CHECK(quietMuted == doctest::Approx(quietPlain).epsilon(0.1));
}

TEST_CASE("SID: dalekie przewijanie (clockDigital) trafia w pozycje i daje dzwiek")
{
    auto dec = openSid(makeSyntheticPsid(false));
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(dec->seek(44100ull * 120).ok());
    const auto dt = std::chrono::steady_clock::now() - t0;
    CHECK(dec->positionFrames() == 44100ull * 120);
    CHECK(renderRms(*dec, 8192) > 0.005);
    MESSAGE("seek 120 s: " << std::chrono::duration_cast<std::chrono::milliseconds>(dt).count() << " ms");

    // Przewijanie do przodu jest przyrostowe (bez resetu C64): krotki skok jest tani.
    const auto t1 = std::chrono::steady_clock::now();
    REQUIRE(dec->seek(44100ull * 121).ok());
    CHECK(std::chrono::steady_clock::now() - t1 < std::chrono::milliseconds(500));
    CHECK(dec->positionFrames() == 44100ull * 121);
}

TEST_CASE("SID: oscyloskopy przy dalekiej pozycji synchronizuja sie porcjami, bez dlugich blokad")
{
    const Bytes sid = makeSyntheticPsid(false);
    auto loaded = loader::loadTrackFromMemory(sid, "far.sid", {}, {}, 0);
    REQUIRE(loaded.ok());
    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.defaultTrackSeconds = 300;
    auto dec = engine::makeDecoder(loaded.value().formatKind);
    auto info = dec->open(loaded.value().raw(), cfg);
    REQUIRE(info.ok());
    REQUIRE(dec->start().ok());
    REQUIRE(dec->seek(44100ull * 30).ok());

    auto trackPtr = std::make_shared<const loader::LoadedTrack>(loaded.value());
    engine::ChannelScopeBank scopes;
    scopes.bind(trackPtr, cfg, info.value(), *dec);
    auto longest = std::chrono::steady_clock::duration::zero();
    int steps = 0;
    while (scopes.needsSync() && steps < 10000) {
        const auto t0 = std::chrono::steady_clock::now();
        scopes.syncStep(dec->positionFrames(), std::chrono::milliseconds(3));
        longest = std::max(longest, std::chrono::steady_clock::now() - t0);
        ++steps;
    }
    CHECK(scopes.syncedCount() == 4);
    CHECK(steps > 4);
    // Jedna porcja to 1 s utworu; caly seek 30 s w jednym kroku trwal wielokrotnie dluzej.
    CHECK(longest < std::chrono::milliseconds(250));
    MESSAGE("scope sync 30 s: " << steps << " krokow, najdluzszy "
            << std::chrono::duration_cast<std::chrono::milliseconds>(longest).count() << " ms");
}
