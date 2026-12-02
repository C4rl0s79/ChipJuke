// Testy jednostkowe i integracyjne obslugi modulow trackerowych (libopenmpt: MOD, XM i pokrewne).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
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

void putBe16(Bytes& b, std::size_t ofs, std::uint16_t v)
{
    b[ofs + 0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    b[ofs + 1] = static_cast<std::uint8_t>(v & 0xFFu);
}

void putAscii(Bytes& b, std::size_t ofs, std::size_t maxLen, const char* s)
{
    const std::size_t n = std::min(maxLen, std::strlen(s));
    std::memcpy(&b[ofs], s, n);
}

void writeModCell(Bytes& pat, std::size_t row, std::size_t ch,
                  std::uint8_t sample, std::uint16_t period,
                  std::uint8_t fx, std::uint8_t param)
{
    const std::size_t ofs = (row * 4u + ch) * 4u;
    pat[ofs + 0] = static_cast<std::uint8_t>((sample & 0xF0u) | ((period >> 8) & 0x0Fu));
    pat[ofs + 1] = static_cast<std::uint8_t>(period & 0xFFu);
    pat[ofs + 2] = static_cast<std::uint8_t>(((sample & 0x0Fu) << 4) | (fx & 0x0Fu));
    pat[ofs + 3] = param;
}

// Syntetyczny 4-kanalowy ProTracker MOD ("M.K.") z jednym 32-bajtowym samplem fali prostokatnej.
Bytes makeSyntheticMod(const char* title = "Amiga Test Tune", bool withMidSongLoop = false)
{
    Bytes m(1084, 0);
    putAscii(m, 0, 20, title);

    // Sample 1 (offset 20): 16 slow = 32 bajty, glosnosc 64, petla od 0 o dlugosci 16 slow.
    putAscii(m, 20, 22, "SquareLead");
    putBe16(m, 20 + 22, 16); // dlugosc w slowach 16-bit
    m[20 + 24] = 0;          // finetune
    m[20 + 25] = 64;         // glosnosc maks.
    putBe16(m, 20 + 26, 0);  // poczatek petli
    putBe16(m, 20 + 28, 16); // dlugosc petli w slowach

    if (!withMidSongLoop) {
        m[950] = 1;          // 1 pozycja w tabeli order
        m[951] = 127;
        m[952] = 0;          // order 0 -> pattern 0
        std::memcpy(&m[1080], "M.K.", 4);

        Bytes pat(1024, 0);
        // Wiersz 0: speed 2 (F02), kanal 0 gra C-4 (period 428, sample 1), kanal 1 gra E-4 (period 339, C20).
        writeModCell(pat, 0, 0, 1, 428, 0x0F, 0x02);
        writeModCell(pat, 0, 1, 1, 339, 0x0C, 0x20);
        // Wiersz 4: kanal 2 gra G-4 (period 285, sample 1, arpeggio 037).
        writeModCell(pat, 4, 2, 1, 285, 0x00, 0x37);
        // Wiersz 8: stop F00 (czysty koniec jednoprzebiegowy).
        writeModCell(pat, 8, 3, 0, 0, 0x0F, 0x00);
        m.insert(m.end(), pat.begin(), pat.end());
    } else {
        m[950] = 2;          // order 0 (intro) -> order 1 (petla ze skokiem B01)
        m[951] = 1;
        m[952] = 0;
        m[953] = 1;
        std::memcpy(&m[1080], "M.K.", 4);

        Bytes pat0(1024, 0);
        writeModCell(pat0, 0, 0, 1, 428, 0x0F, 0x02);
        writeModCell(pat0, 7, 3, 0, 0, 0x0D, 0x00); // skrocenie intro do 8 wierszy

        Bytes pat1(1024, 0);
        writeModCell(pat1, 0, 1, 1, 339, 0x00, 0x00);
        writeModCell(pat1, 7, 3, 0, 0, 0x0B, 0x01); // B01 -> petla do order 1

        m.insert(m.end(), pat0.begin(), pat0.end());
        m.insert(m.end(), pat1.begin(), pat1.end());
    }

    // Dane sampla (32 bajty signed PCM): fala prostokatna o duzej amplitudzie.
    for (int i = 0; i < 32; ++i)
        m.push_back(static_cast<std::uint8_t>(i < 16 ? 96 : static_cast<std::uint8_t>(-96)));
    return m;
}

// Syntetyczny 4-kanalowy FastTracker 2 XM (v1.04) z nuta C-4, kolumna glosnosci, efektem vibrato i KeyOff (97).
Bytes makeSyntheticXm(const char* title = "FT2 Test Module")
{
    Bytes xm(336, 0);
    std::memcpy(&xm[0], "Extended Module: ", 17);
    putAscii(xm, 17, 20, title);
    xm[37] = 0x1A;
    putAscii(xm, 38, 20, "FastTracker v2.00   ");
    putLe16(xm, 58, 0x0104); // wersja 1.04
    putLe32(xm, 60, 276);    // rozmiar naglowka od offsetu 60
    putLe16(xm, 64, 1);      // dlugosc utworu = 1 order
    putLe16(xm, 66, 0);      // restart = 0
    putLe16(xm, 68, 4);      // 4 kanaly
    putLe16(xm, 70, 1);      // 1 wzorzec
    putLe16(xm, 72, 1);      // 1 instrument
    putLe16(xm, 74, 1);      // tabele liniowe
    putLe16(xm, 76, 2);      // domyslny speed = 2
    putLe16(xm, 78, 125);    // domyslne BPM = 125
    xm[80] = 0;              // order 0 -> pattern 0

    // Wzorzec 0: 12 wierszy x 4 kanaly (niespakowane 5-bajtowe komorki: note, inst, vol, fx, param).
    constexpr std::uint16_t kRows = 12;
    Bytes patData(kRows * 4u * 5u, 0);
    auto setXmCell = [&](std::size_t row, std::size_t ch, std::uint8_t note, std::uint8_t inst,
                         std::uint8_t volCol, std::uint8_t fx, std::uint8_t param) {
        const std::size_t o = (row * 4u + ch) * 5u;
        patData[o + 0] = note;
        patData[o + 1] = inst;
        patData[o + 2] = volCol;
        patData[o + 3] = fx;
        patData[o + 4] = param;
    };
    // Wiersz 0, ch 0: nuta 49 (C-4 w FT2 -> 61 w OpenMPT -> MIDI 60 w ChipJuke), inst 1, vol 0x40 (0x10 + 0x30), vibrato 437
    setXmCell(0, 0, 49, 1, 0x40, 0x04, 0x37);
    // Wiersz 4, ch 0: KeyOff (97 -> "===")
    setXmCell(4, 0, 97, 0, 0x00, 0x00, 0x00);
    // Wiersz 8, ch 3: F00 (koniec)
    setXmCell(8, 3, 0, 0, 0x00, 0x0F, 0x00);

    Bytes patHdr(9, 0);
    putLe32(patHdr, 0, 9);
    patHdr[4] = 0;
    putLe16(patHdr, 5, kRows);
    putLe16(patHdr, 7, static_cast<std::uint16_t>(patData.size()));
    xm.insert(xm.end(), patHdr.begin(), patHdr.end());
    xm.insert(xm.end(), patData.begin(), patData.end());

    // Instrument 1 z 1 samplem (rozmiar naglowka instrumentu = 263, naglowka sampla = 40).
    Bytes insHdr(263, 0);
    putLe32(insHdr, 0, 263);
    putAscii(insHdr, 4, 22, "XM Square");
    putLe16(insHdr, 27, 1);  // 1 sample
    putLe32(insHdr, 29, 40); // sample header size
    putLe16(insHdr, 239, 0x0400); // fadeout po KeyOff
    xm.insert(xm.end(), insHdr.begin(), insHdr.end());

    Bytes smpHdr(40, 0);
    putLe32(smpHdr, 0, 32);  // 32 bajty
    putLe32(smpHdr, 4, 0);
    putLe32(smpHdr, 8, 32);  // loop 32 B
    smpHdr[12] = 64;         // glosnosc 64
    smpHdr[14] = 0x01;       // petla w przod (8-bit delta PCM)
    smpHdr[15] = 128;        // srodek panoramy
    putAscii(smpHdr, 18, 22, "SqWave");
    xm.insert(xm.end(), smpHdr.begin(), smpHdr.end());

    // 32 bajty delta-encoded 8-bit PCM (skok do +80, 15 zer, skok o -160 do -80, 15 zer).
    Bytes smpData(32, 0);
    smpData[0] = static_cast<std::uint8_t>(80);
    smpData[16] = static_cast<std::uint8_t>(-160);
    xm.insert(xm.end(), smpData.begin(), smpData.end());

    return xm;
}

Bytes gzipCompress(const Bytes& raw)
{
    z_stream zs{};
    REQUIRE(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    Bytes out(deflateBound(&zs, static_cast<uLong>(raw.size())));
    zs.next_in = const_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&zs, Z_FINISH);
    const std::size_t total = zs.total_out;
    deflateEnd(&zs);
    REQUIRE(rc == Z_STREAM_END);
    out.resize(total);
    return out;
}

double rmsOf(const std::vector<float>& pcm)
{
    if (pcm.empty()) return 0.0;
    double sum = 0.0;
    for (float s : pcm) sum += static_cast<double>(s) * static_cast<double>(s);
    return std::sqrt(sum / static_cast<double>(pcm.size()));
}

struct TempDir {
    fs::path path;
    TempDir()
    {
        std::error_code ec;
        path = fs::temp_directory_path(ec) /
               (L"vgmplay_mpt_test_" + std::to_wstring(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("format/mpt: rozpoznawanie rozszerzen i sygnatur MOD oraz XM")
{
    CHECK(format::isSupportedExtension("amiga.mod"));
    CHECK(format::isSupportedExtension("FASTTRACKER.XM"));
    CHECK(format::isSupportedExtension("scream.s3m"));
    CHECK(format::isSupportedExtension("impulse.it"));
    CHECK(format::isSupportedExtension("openmpt.mptm"));
    CHECK(format::isSupportedExtension("octamed.med"));
    CHECK(format::isSupportedExtension("packed.mo3"));
    CHECK(format::isSupportedExtension("zipped.mod.gz"));
    CHECK(format::isSupportedExtension("zipped.xm.gz"));

    const Bytes mod = makeSyntheticMod("Lotus Style");
    const auto modFmt = format::identifyTrackFormat(mod);
    REQUIRE(modFmt.has_value());
    CHECK(*modFmt == format::TrackFormat::Module);
    CHECK(format::isModuleFormat(*modFmt));
    CHECK_FALSE(format::isGmeFormat(*modFmt));

    auto mh = format::parseModuleHeader(mod);
    REQUIRE(mh.ok());
    CHECK(mh.value().format == format::TrackFormat::Module);
    CHECK(mh.value().formatLabel == "MOD");
    CHECK(mh.value().tags.trackEn == "Lotus Style");
    CHECK(mh.value().trackCount == 1);
    REQUIRE(mh.value().subtracks.size() == 1);
    CHECK(mh.value().subtracks[0].hasLength);
    CHECK(mh.value().subtracks[0].durationMs > 0);
    CHECK(mh.value().subtracks[0].loopMs == 0);

    const Bytes xm = makeSyntheticXm("Crystal Hammer");
    const auto xmFmt = format::identifyTrackFormat(xm);
    REQUIRE(xmFmt.has_value());
    CHECK(*xmFmt == format::TrackFormat::Module);

    auto xh = format::parseModuleHeader(xm);
    REQUIRE(xh.ok());
    CHECK(xh.value().formatLabel == "XM");
    CHECK(xh.value().tags.trackEn == "Crystal Hammer");
    CHECK(xh.value().subtracks[0].hasLength);

    // Jawna petla w srodku utworu (B01 -> introMs > 0 i loopMs > 0).
    const Bytes loopMod = makeSyntheticMod("Looping BGM", true);
    auto lh = format::parseModuleHeader(loopMod);
    REQUIRE(lh.ok());
    CHECK(lh.value().subtracks[0].introMs > 0);
    CHECK(lh.value().subtracks[0].loopMs > 0);
}

TEST_CASE("engine/mpt: MptDecoder - render audio, seek, wyciszanie kanalow i ChannelScopeBank")
{
    const Bytes mod = makeSyntheticMod("Paula Test");
    auto lt = loader::loadTrackFromMemory(gzipCompress(mod), "paula.mod.gz");
    REQUIRE(lt.ok());
    CHECK(lt.value().wasGzip);
    CHECK(lt.value().isModule());
    CHECK_FALSE(lt.value().isVgm());
    CHECK_FALSE(lt.value().isGme());

    auto tp = std::make_shared<const loader::LoadedTrack>(std::move(lt).value());
    DecoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.loopCount = 1;
    cfg.fadeMs = 100;

    auto dec = engine::makeDecoder(tp->formatKind);
    auto info = dec->open(tp->raw(), cfg);
    REQUIRE(info.ok());
    CHECK(info.value().format == "MOD");
    REQUIRE(info.value().layout.devices.size() == 1);
    CHECK(info.value().layout.devices[0].channelCount == 4);
    CHECK(info.value().layout.channels.size() == 4);

    REQUIRE(dec->start().ok());
    for (std::uint16_t c = 0; c < 4; ++c)
        CHECK(dec->channelIsolatable(0, c));

    engine::ChannelScopeBank scopes;
    scopes.bind(tp, cfg, info.value(), *dec);
    while (scopes.needsSync())
        scopes.syncStep(0, std::chrono::milliseconds(100));
    CHECK(scopes.syncedCount() == 4);

    std::vector<float> pcm(2u * kMaxBlockFrames);
    ScopeBlock sb{};
    double maxMasterRms = 0.0;
    double ch0Energy = 0.0;
    double ch3Energy = 0.0;

    for (int b = 0; b < 12; ++b) {
        const SampleTime start = dec->positionFrames();
        const RenderResult r = dec->render(pcm.data(), kMaxBlockFrames, &sb);
        REQUIRE(r.frames > 0);
        scopes.render(r.frames, start, &sb);
        CHECK(sb.extraStreamCount == 4);
        maxMasterRms = std::max(maxMasterRms, rmsOf(pcm));
        for (std::uint32_t i = 0; i < r.frames; ++i) {
            ch0Energy += static_cast<double>(sb.extra[0][i]) * sb.extra[0][i];
            ch3Energy += static_cast<double>(sb.extra[3][i]) * sb.extra[3][i];
        }
        if (r.ended) break;
    }
    CHECK(maxMasterRms > 0.01);
    CHECK(ch0Energy > 0.01);
    CHECK(ch3Energy == doctest::Approx(0.0).epsilon(1e-6)); // kanal 4 ma tylko F00 (brak nut)

    // Wyciszenie wszystkich 4 kanalow powinno wyciszyc wyjscie glowne.
    REQUIRE(dec->seek(0).ok());
    dec->setMute(0, MuteMask{0x0Fu, 0u});
    const RenderResult mutedRes = dec->render(pcm.data(), kMaxBlockFrames, nullptr);
    REQUIRE(mutedRes.frames > 0);
    CHECK(rmsOf(pcm) < 1e-5);
}

TEST_CASE("chipstate/mpt: buildModulePattern wyciaga nuty, instrumenty, glosnosci, efekty i NoteOff")
{
    // 1. ProTracker MOD
    {
        const Bytes mod = makeSyntheticMod("Pattern MOD");
        auto mh = format::parseModuleHeader(mod);
        REQUIRE(mh.ok());
        chipstate::PatternOptions opt;
        opt.rowTicks = 735; // 1/60 s
        auto pat = chipstate::buildModulePattern(mod, mh.value(), 0, opt);
        REQUIRE(pat.ok());
        const auto& p = pat.value();
        REQUIRE(p.channels.size() == 4);
        CHECK(p.rowCount > 0);

        bool sawCh0Note = false;
        bool sawCh1Vol20 = false;
        bool sawCh2Arp = false;
        for (std::uint64_t r = 0; r < p.rowCount; ++r) {
            const auto& c0 = p.at(r, 0);
            if (c0.note >= 0 && c0.instrument == 1) sawCh0Note = true;
            const auto& c1 = p.at(r, 1);
            if (c1.note >= 0 && c1.volume == 0x20) sawCh1Vol20 = true;
            const auto& c2 = p.at(r, 2);
            if (c2.note >= 0 && c2.effect == 0 && c2.effectParam == 0x37) sawCh2Arp = true;
        }
        CHECK(sawCh0Note);
        CHECK(sawCh1Vol20);
        CHECK(sawCh2Arp);
    }

    // 2. FastTracker 2 XM (nuta C-4 = MIDI 60, kolumna glosnosci 0x30, vibrato 437, KeyOff ===)
    {
        const Bytes xm = makeSyntheticXm("Pattern XM");
        auto xh = format::parseModuleHeader(xm);
        REQUIRE(xh.ok());
        chipstate::PatternOptions opt;
        opt.rowTicks = 735;
        auto pat = chipstate::buildModulePattern(xm, xh.value(), 0, opt);
        REQUIRE(pat.ok());
        const auto& p = pat.value();
        REQUIRE(p.channels.size() == 4);

        bool sawC4 = false;
        bool sawNoteOff = false;
        for (std::uint64_t r = 0; r < p.rowCount; ++r) {
            const auto& c0 = p.at(r, 0);
            if (c0.note == 60 && c0.instrument == 1 && c0.volume == 0x30 &&
                c0.effect == 4 && c0.effectParam == 0x37) {
                sawC4 = true;
            }
            if (c0.note == chipstate::kNoteOff) {
                sawNoteOff = true;
            }
        }
        CHECK(sawC4);
        CHECK(sawNoteOff);
    }
}

TEST_CASE("app/mpt: AppController laduje plik XM z dysku, buduje wzorzec i mapuje kolumny 1:1")
{
    TempDir dir;
    const fs::path xmPath = dir.path / "test_ft2.xm";
    {
        const Bytes xm = makeSyntheticXm("Controller XM");
        std::ofstream out(xmPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(xm.data()), static_cast<std::streamsize>(xm.size()));
    }

    auto meta = library::readTrackMeta(xmPath);
    REQUIRE(meta.ok());
    CHECK(meta.value().trackEn == "Controller XM");
    CHECK(meta.value().durationMs > 0);

    app::ControllerOptions opts;
    opts.nullAudio = true;
    opts.autoplay = false;
    app::AppController ctrl(opts);
    REQUIRE(ctrl.start());
    ctrl.loadFile(xmPath);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        ctrl.pump();
        if (ctrl.view().hasTrack() && ctrl.view().pattern != nullptr) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(ctrl.view().hasTrack());
    REQUIRE(ctrl.view().info != nullptr);
    REQUIRE(ctrl.view().pattern != nullptr);
    CHECK(ctrl.view().info->format == "XM");
    CHECK(ctrl.view().patternHasEffects);

    const auto colMap = ui::mapPatternColumns(ctrl.view().info->layout, ctrl.view().pattern.get());
    REQUIRE(colMap.size() == 4);
    for (int i = 0; i < 4; ++i) CHECK(colMap[static_cast<std::size_t>(i)] == i);
}

TEST_CASE("engine/mpt: petla bez konca bez jawnego skoku - seek za koniec zawija pozycje")
{
    const Bytes mod = makeSyntheticMod("Wrap Test");
    DecoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.loopCount = 0; // bez konca, modul powtarzany w calosci

    auto openAt = [&](SampleTime pos, SampleTime& onePass) {
        auto dec = engine::makeMptDecoder();
        auto info = dec->open(mod, cfg);
        REQUIRE(info.ok());
        onePass = info.value().totalFrames;
        REQUIRE(dec->start().ok());
        if (pos > 0) REQUIRE(dec->seek(pos).ok());
        std::vector<float> all;
        std::vector<float> pcm(2u * 512u);
        for (int i = 0; i < 8; ++i) {
            const RenderResult r = dec->render(pcm.data(), 512, nullptr);
            REQUIRE(r.frames == 512);
            all.insert(all.end(), pcm.begin(), pcm.end());
        }
        return all;
    };

    SampleTime onePass = 0;
    (void)openAt(0, onePass);
    REQUIRE(onePass > 20000);
    const SampleTime inside = 9600; // 0,2 s
    SampleTime dummy = 0;
    const auto direct = openAt(inside, dummy);
    const auto wrapped = openAt(onePass + inside, dummy);
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < direct.size(); ++i)
        maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(direct[i] - wrapped[i])));
    CHECK(rmsOf(direct) > 0.01);
    CHECK(maxDiff < 1e-3);
}
