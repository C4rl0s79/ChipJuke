// Testy integracji Game_Music_Emu (libgme): walidacja formatow GME, loader, GmeDecoder,
// ChannelScopeBank, rozwijanie podsciezek na playliscie, MetaCache, M3U i AppController.
#include <doctest/doctest.h>

#include <ostream>
#include <windows.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "app_controller.h"
#include "vgmplay/channel_scopes.hpp"
#include "vgmplay/format.hpp"
#include "vgmplay/library.hpp"
#include "vgmplay/loader.hpp"
#include "vgmplay/playlist.hpp"
#include "vgmplay/settings.hpp"
#include "vgmplay/vgm_decoder.hpp"

namespace {

using namespace vgmplay;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir()
    {
        static int n = 0;
        path = fs::temp_directory_path() /
               (L"vgmplay_gme_test_" + std::to_wstring(::GetCurrentProcessId()) + L"_" + std::to_wstring(n++));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

fs::path seedNsfPath()
{
    return fs::path(VGMPLAY_TEST_DATA_DIR).parent_path().parent_path() / "external" / "game-music-emu" / "test.nsf";
}

std::vector<std::uint8_t> readBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeBytes(const fs::path& p, std::span<const std::uint8_t> data)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::vector<std::uint8_t> gzipCompress(std::span<const std::uint8_t> raw)
{
    z_stream zs{};
    REQUIRE(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::vector<std::uint8_t> out(deflateBound(&zs, static_cast<uLong>(raw.size())) + 32);
    zs.next_in = const_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    REQUIRE(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

void pushLe16(std::vector<std::uint8_t>& v, std::uint16_t x)
{
    v.push_back(static_cast<std::uint8_t>(x & 0xFFu));
    v.push_back(static_cast<std::uint8_t>((x >> 8) & 0xFFu));
}

void pushLe32(std::vector<std::uint8_t>& v, std::uint32_t x)
{
    pushLe16(v, static_cast<std::uint16_t>(x & 0xFFFFu));
    pushLe16(v, static_cast<std::uint16_t>((x >> 16) & 0xFFFFu));
}

void appendChunk(std::vector<std::uint8_t>& out, const char tag[4], std::span<const std::uint8_t> body)
{
    pushLe32(out, static_cast<std::uint32_t>(body.size()));
    out.insert(out.end(), tag, tag + 4);
    out.insert(out.end(), body.begin(), body.end());
}

// Syntetyczny, wykonywalny 3-sciezkowy plik NSFE: 6502 ustawia kwadratowy kanal 1 ($4000..$4003, $4015) i wraca RTS.
std::vector<std::uint8_t> makeSyntheticNsfe(std::uint8_t trackCount = 3, std::uint8_t firstTrack = 0)
{
    std::vector<std::uint8_t> out{'N', 'S', 'F', 'E'};

    // INFO: load=0x8000, init=0x8000, play=0x8020, speed=0, chip=0, tracks=trackCount, first=firstTrack
    std::vector<std::uint8_t> info;
    pushLe16(info, 0x8000);
    pushLe16(info, 0x8000);
    pushLe16(info, 0x8020);
    info.push_back(0); // NTSC
    info.push_back(0); // standard 2A03
    info.push_back(trackCount);
    info.push_back(firstTrack);
    appendChunk(out, "INFO", info);

    // auth: Game\0Author\02026\0Tester\0
    const char authStr[] = "ChipJuke Quest\0Composer X\0" "2026\0Ripper Y";
    appendChunk(out, "auth", {reinterpret_cast<const std::uint8_t*>(authStr), sizeof(authStr)});

    // tlbl: nazwy podsciezek
    std::vector<std::uint8_t> tlbl;
    for (std::uint8_t i = 0; i < trackCount; ++i) {
        const std::string t = "Stage " + std::to_string(static_cast<unsigned>(i) + 1u);
        tlbl.insert(tlbl.end(), t.begin(), t.end());
        tlbl.push_back(0);
    }
    appendChunk(out, "tlbl", tlbl);

    // time: czasy w ms (np. 1200, 1500, 1800)
    std::vector<std::uint8_t> times;
    for (std::uint8_t i = 0; i < trackCount; ++i)
        pushLe32(times, 1200u + static_cast<std::uint32_t>(i) * 300u);
    appendChunk(out, "time", times);

    // DATA: maly program 6502 pod $8000:
    //   $8000 (INIT): LDA #$01; STA $4015; LDA #$BF; STA $4000; LDA #$08; STA $4001;
    //                 LDA #$AA; STA $4002; LDA #$08; STA $4003; RTS
    //   $8020 (PLAY): RTS
    std::vector<std::uint8_t> code(0x40, 0x60); // wypelnione RTS (0x60)
    const std::uint8_t initRoutine[] = {
        0xA9, 0x01, 0x8D, 0x15, 0x40, // LDA #$01 : STA $4015
        0xA9, 0xBF, 0x8D, 0x00, 0x40, // LDA #$BF : STA $4000 (stale max volume, 50% duty)
        0xA9, 0x08, 0x8D, 0x01, 0x40, // LDA #$08 : STA $4001 (sweep off)
        0xA9, 0xAA, 0x8D, 0x02, 0x40, // LDA #$AA : STA $4002 (timer low)
        0xA9, 0x08, 0x8D, 0x03, 0x40, // LDA #$08 : STA $4003 (timer high + key-on)
        0x60                          // RTS
    };
    std::memcpy(code.data(), initRoutine, sizeof(initRoutine));
    appendChunk(out, "DATA", code);
    appendChunk(out, "NEND", {});
    return out;
}

// Syntetyczny plik SPC (0x10200 B) z naglowkiem ID666 tekstowym.
std::vector<std::uint8_t> makeSyntheticSpc()
{
    std::vector<std::uint8_t> spc(0x10200, 0);
    const char sig[] = "SNES-SPC700 Sound File Data v0.30";
    std::memcpy(spc.data(), sig, sizeof(sig) - 1);
    spc[0x21] = 26;
    spc[0x22] = 26;
    spc[0x23] = 26; // ma ID666
    spc[0x24] = 30;
    // PC = $0200, gdzie wstawimy petle BRA $FE (0x2F, 0xFE)
    spc[0x25] = 0x00;
    spc[0x26] = 0x02;
    const char song[] = "Boss Theme";
    const char game[] = "Super Test";
    const char author[] = "SNES Author";
    std::memcpy(&spc[0x2E], song, sizeof(song) - 1);
    std::memcpy(&spc[0x4E], game, sizeof(game) - 1);
    std::memcpy(&spc[0xA9], "002", 3);   // 2 s
    std::memcpy(&spc[0xAC], "00500", 5); // 500 ms fade
    std::memcpy(&spc[0xB1], author, sizeof(author) - 1);
    // RAM od 0x100: pod $0200 -> offset 0x300
    spc[0x100 + 0x0200] = 0x2F; // BRA -2
    spc[0x100 + 0x0201] = 0xFE;
    return spc;
}

template <class Pred>
bool pumpUntil(app::AppController& c, Pred p, int timeoutMs = 8000)
{
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(timeoutMs)) {
        c.pump();
        if (p()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    c.pump();
    return p();
}

} // namespace

TEST_CASE("gme/format: rozpoznawanie rozszerzen i sygnatur kontenerow")
{
    CHECK(format::isSupportedExtension(L"track.nsf"));
    CHECK(format::isSupportedExtension(L"track.NSFE"));
    CHECK(format::isSupportedExtension(L"track.spc"));
    CHECK(format::isSupportedExtension(L"track.gbs"));
    CHECK(format::isSupportedExtension(L"track.hes"));
    CHECK(format::isSupportedExtension(L"track.ay"));
    CHECK(format::isSupportedExtension(L"track.kss"));
    CHECK(format::isSupportedExtension(L"track.sap"));
    CHECK(format::isSupportedExtension(L"track.nsf.gz"));
    CHECK_FALSE(format::isSupportedExtension(L".nsf"));
    CHECK_FALSE(format::isSupportedExtension(L"track.mp3"));

    const auto nsfe = makeSyntheticNsfe(2);
    CHECK(format::identifyTrackFormat(nsfe) == format::TrackFormat::Nsfe);
    const auto spc = makeSyntheticSpc();
    CHECK(format::identifyTrackFormat(spc) == format::TrackFormat::Spc);
}

TEST_CASE("gme/format: pre-walidacja odrzuca uszkodzone i niebezpieczne naglowki")
{
    // NSF: zerowa liczba sciezek i zbyt niski load_addr (< 0x6000)
    {
        std::vector<std::uint8_t> badNsf(0x90, 0);
        std::memcpy(badNsf.data(), "NESM\x1A\x01", 6);
        badNsf[0x06] = 0; // track_count == 0
        CHECK(format::parseGmeHeader(badNsf).error().code == ErrorCode::BadHeader);

        badNsf[0x06] = 1;
        badNsf[0x08] = 0x00;
        badNsf[0x09] = 0x20; // load_addr = 0x2000 < 0x6000
        CHECK(format::parseGmeHeader(badNsf).error().code == ErrorCode::BadHeader);
    }

    // NSFE: ujemny rozmiar chunku, puste/niepodzielne chunki oraz indeks plst poza track_count
    {
        std::vector<std::uint8_t> badNsfe{'N', 'S', 'F', 'E'};
        pushLe32(badNsfe, 0x80000000u);
        badNsfe.insert(badNsfe.end(), {'I', 'N', 'F', 'O'});
        CHECK(format::parseGmeHeader(badNsfe).error().code == ErrorCode::BadDataBlock);

        auto nsfePlst = makeSyntheticNsfe(2);
        // Wstrzyknij nieprawidlowy plst z indeksem 5 >= 2 przed NEND
        nsfePlst.resize(nsfePlst.size() - 8);
        const std::uint8_t badIdx[] = {0, 5};
        appendChunk(nsfePlst, "plst", badIdx);
        appendChunk(nsfePlst, "NEND", {});
        CHECK(format::parseGmeHeader(nsfePlst).error().code == ErrorCode::BadHeader);

        // Pusty plst (sz == 0) oraz niepodzielny przez 4 chunk time (sz == 6) musza byc odrzucone
        auto nsfeEmptyPlst = makeSyntheticNsfe(2);
        nsfeEmptyPlst.resize(nsfeEmptyPlst.size() - 8);
        appendChunk(nsfeEmptyPlst, "plst", {});
        appendChunk(nsfeEmptyPlst, "NEND", {});
        CHECK(format::parseGmeHeader(nsfeEmptyPlst).error().code == ErrorCode::BadHeader);

        auto nsfeBadTime = makeSyntheticNsfe(2);
        nsfeBadTime.resize(nsfeBadTime.size() - 8);
        const std::uint8_t sixBytes[6] = {1, 2, 3, 4, 5, 6};
        appendChunk(nsfeBadTime, "time", sixBytes);
        appendChunk(nsfeBadTime, "NEND", {});
        CHECK(format::parseGmeHeader(nsfeBadTime).error().code == ErrorCode::BadHeader);
    }

    // SPC: uciety ponizej 0x10180 (w tym 0x10100 bez rejestrow S-DSP) oraz binarny ID666 o dlugosci 53 s
    {
        std::vector<std::uint8_t> shortSpc(0x10100, 0);
        std::memcpy(shortSpc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
        CHECK(format::parseGmeHeader(shortSpc).error().code == ErrorCode::Truncated);

        // Binarny ID666 (ZSNES): 53 s = {0x35 ('5'), 0x00, 0x00}, fade = 10000 ms, autor pod 0xB0 = "Koji Kondo"
        std::vector<std::uint8_t> binSpc(0x10180, 0);
        std::memcpy(binSpc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
        binSpc[0x23] = 26;
        binSpc[0xA9] = 0x35; // 53 s (bajt '5' w ASCII, ale układ binarny!)
        binSpc[0xAA] = 0x00;
        binSpc[0xAB] = 0x00;
        binSpc[0xAC] = 0x10; // 10000 ms LE (0x00002710)
        binSpc[0xAD] = 0x27;
        const char binAuthor[] = "Koji Kondo";
        std::memcpy(&binSpc[0xB0], binAuthor, sizeof(binAuthor) - 1);
        binSpc[0xD1] = 1; // ZSNES
        auto binRes = format::parseGmeHeader(binSpc);
        REQUIRE(binRes.ok());
        CHECK(binRes.value().subtracks[0].hasLength);
        CHECK(binRes.value().subtracks[0].durationMs == 53000);
        CHECK(binRes.value().subtracks[0].fadeMs == 10000);
        CHECK(binRes.value().tags.authorEn == "Koji Kondo");
    }

    // SAP: TYPE B bez wymaganego adresu INIT (ochrona przed skokiem pod -1 w Sap_Emu)
    {
        const std::string hdr = "SAP\r\nAUTHOR \"A\"\r\nTYPE B\r\n";
        std::vector<std::uint8_t> badSap(hdr.begin(), hdr.end());
        badSap.insert(badSap.end(), {0xFF, 0xFF, 0x00, 0x10, 0x03, 0x10, 0x60, 0x60, 0x60, 0x60});
        CHECK(format::parseGmeHeader(badSap).error().code == ErrorCode::BadHeader);

        const std::string okHdr = "SAP\r\nAUTHOR \"Atari\"\r\nSONGS 2\r\nTYPE B\r\nINIT 1000\r\n";
        std::vector<std::uint8_t> okSap(okHdr.begin(), okHdr.end());
        okSap.insert(okSap.end(), {0xFF, 0xFF, 0x00, 0x10, 0x03, 0x10, 0x60, 0x60, 0x60, 0x60});
        auto sapRes = format::parseGmeHeader(okSap);
        REQUIRE(sapRes.ok());
        CHECK(sapRes.value().trackCount == 2);
        CHECK(sapRes.value().tags.authorEn == "Atari");
    }

    // AY: niezamkniety napis (brak NUL przed koncem pliku)
    {
        std::vector<std::uint8_t> badAy(0x20, 'A');
        std::memcpy(badAy.data(), "ZXAYEMUL", 8);
        badAy[0x0C] = 0x00;
        badAy[0x0D] = 0x08; // wskaznik relatywny na obszar bez NUL
        CHECK(format::parseGmeHeader(badAy).error().code == ErrorCode::BadHeader);
    }
}

TEST_CASE("gme/decoder: ladowanie test.nsf oraz NSFE (takze .gz), render, seek, mute i ChannelScopeBank")
{
    const fs::path nsfPath = seedNsfPath();
    REQUIRE(fs::exists(nsfPath));

    auto loaded = loader::loadTrackFromFile(nsfPath, {}, {}, 0);
    REQUIRE(loaded.ok());
    CHECK(loaded.value().isGme());
    CHECK(loaded.value().formatKind == format::TrackFormat::Nsf);
    CHECK(loaded.value().subtrackCount >= 1);

    // GmeDecoder na syntetycznym 3-sciezkowym NSFE skompresowanym gzipem (.nsfe.gz)
    const auto nsfeRaw = makeSyntheticNsfe(3);
    const auto nsfeGz = gzipCompress(nsfeRaw);
    auto gzTrack = loader::loadTrackFromMemory(nsfeGz, L"quest.nsfe.gz", {}, {}, 1);
    REQUIRE(gzTrack.ok());
    CHECK(gzTrack.value().wasGzip);
    CHECK(gzTrack.value().subtrack == 1);
    CHECK(gzTrack.value().subtrackCount == 3);
    CHECK(gzTrack.value().gd3.trackEn == "Stage 2");
    CHECK(gzTrack.value().gd3.gameEn == "ChipJuke Quest");
    CHECK(gzTrack.value().gd3.releaseDate == "2026");

    DecoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.loopCount = 1;
    cfg.fadeMs = 200;
    cfg.subtrack = 1;

    auto dec = engine::makeDecoder(gzTrack.value().formatKind);
    auto tiRes = dec->open(gzTrack.value().raw(), cfg);
    REQUIRE(tiRes.ok());
    const TrackInfo& ti = tiRes.value();
    CHECK(ti.format == "NSFE");
    REQUIRE(ti.layout.devices.size() == 1);
    CHECK(ti.layout.devices[0].channelCount >= 5);
    REQUIRE(dec->start().ok());

    // Render i sprawdzenie, ze kwadratowy kanal 1 generuje niezerowy sygnal audio
    std::vector<float> pcm(2u * kMaxBlockFrames, 0.0f);
    ScopeBlock sb{};
    double energy = 0.0;
    for (int b = 0; b < 10; ++b) {
        const RenderResult rr = dec->render(pcm.data(), kMaxBlockFrames, &sb);
        REQUIRE(rr.frames == kMaxBlockFrames);
        for (std::uint32_t i = 0; i < rr.frames * 2u; ++i) energy += pcm[i] * pcm[i];
    }
    CHECK(energy > 0.01);
    CHECK(dec->positionFrames() == 10u * kMaxBlockFrames);

    // Seek wstecz do 0 oraz w przod
    REQUIRE(dec->seek(0).ok());
    CHECK(dec->positionFrames() == 0);
    REQUIRE(dec->seek(24000).ok());
    CHECK(dec->positionFrames() == 24000);

    // Wyciszenie wszystkich glosow daje cisze po ustaleniu filtra wyjsciowego
    dec->setMute(0, MuteMask{0xFFFFFFFFu, 0});
    double mutedEnergy = 0.0;
    for (int b = 0; b < 8; ++b) {
        const RenderResult rr = dec->render(pcm.data(), kMaxBlockFrames, nullptr);
        if (b >= 4) {
            for (std::uint32_t i = 0; i < rr.frames * 2u; ++i) mutedEnergy += pcm[i] * pcm[i];
        }
    }
    CHECK(mutedEnergy < 1e-6);
    dec->setMute(0, MuteMask{0, 0});

    // ChannelScopeBank: kopie kanalowe zsynchronizowane (takze dla cichych kanalow, dzieki gme_ignore_silence)
    REQUIRE(dec->seek(0).ok());
    auto sharedTrack = std::make_shared<const loader::LoadedTrack>(gzTrack.value());
    engine::ChannelScopeBank bank;
    bank.bind(sharedTrack, cfg, ti, *dec);
    REQUIRE(bank.active());
    while (bank.needsSync()) bank.syncStep(0, std::chrono::milliseconds(50));
    CHECK(bank.syncedCount() == bank.copyCount());

    for (int b = 0; b < 12; ++b) {
        const SampleTime pos = dec->positionFrames();
        const RenderResult rr = dec->render(pcm.data(), kMaxBlockFrames, &sb);
        bank.render(rr.frames, pos, &sb);
    }
    CHECK_FALSE(bank.needsSync());
    CHECK(sb.extraStreamCount >= 5);
}

TEST_CASE("gme/playlist i controller: rozwijanie podsciezek, JSON/M3U/MetaCache i przejscie Next")
{
    TempDir td;
    const fs::path nsfeFile = td.path / L"quest.nsfe";
    writeBytes(nsfeFile, makeSyntheticNsfe(3));

    // MetaCache: odczyt i zapis wielosciezkowych metadanych
    {
        library::MetaCache cache;
        auto m = cache.getOrRead(nsfeFile);
        REQUIRE(m.ok());
        CHECK(m.value().subtrackCount == 3);
        REQUIRE(m.value().subtracks.size() == 3);
        CHECK(m.value().subtracks[0].title == "Stage 1");
        CHECK(m.value().subtracks[2].title == "Stage 3");
        CHECK(m.value().subtracks[2].durationMs == 1800);

        const std::string json = cache.toJson();
        auto restored = library::MetaCache::fromJson(json);
        REQUIRE(restored.ok());
        auto hit = restored.value().find(nsfeFile, m.value().stamp);
        REQUIRE(hit.has_value());
        CHECK(hit->subtrackCount == 3);
        CHECK(hit->subtracks[1].title == "Stage 2");
    }

    // M3U i JSON playlisty zachowuja pole subtrack
    {
        playlist::PlaylistModel pm;
        REQUIRE(pm.addPlaylist("NES").ok());
        playlist::Entry e0{nsfeFile, "Stage 1", 1200, 0, false};
        playlist::Entry e2{nsfeFile, "Stage 3", 1800, 2, false};
        const playlist::Entry arr[] = {e0, e2};
        REQUIRE(pm.insert(0, 0, arr).ok());

        const std::string pjson = playlist::saveJson(pm);
        auto pm2 = playlist::loadJson(pjson);
        REQUIRE(pm2.ok());
        REQUIRE(pm2.value().playlist(0).entries.size() == 2);
        CHECK(pm2.value().playlist(0).entries[0].subtrack == 0);
        CHECK(pm2.value().playlist(0).entries[1].subtrack == 2);

        playlist::M3uExportOptions ex;
        ex.baseDir = td.path;
        const std::string m3u = playlist::exportM3u(pm.playlist(0), ex);
        playlist::M3uImportOptions im;
        im.baseDir = td.path;
        auto imp = playlist::importM3u(m3u, im);
        REQUIRE(imp.ok());
        REQUIRE(imp.value().entries.size() == 2);
        CHECK(imp.value().entries[0].subtrack == 0);
        CHECK(imp.value().entries[1].subtrack == 2);
    }

    // Pelny przeplyw AppController (nullAudio): dodanie quest.nsfe rozwija 3 podsciezki i gra kolejne
    {
        app::ControllerOptions opt;
        opt.nullAudio = true;
        opt.autoplay = true;
        app::AppController ctrl(opt);
        REQUIRE(ctrl.start());

        ctrl.submitPaths({nsfeFile});
        REQUIRE(pumpUntil(ctrl, [&] {
            return ctrl.playlists().playlistCount() > 0 &&
                   ctrl.playlists().playlist(0).entries.size() == 3 &&
                   ctrl.view().hasTrack() &&
                   ctrl.view().track->subtrack == 0;
        }));

        const auto& entries = ctrl.playlists().playlist(0).entries;
        CHECK(entries[0].subtrack == 0);
        CHECK(entries[1].subtrack == 1);
        CHECK(entries[2].subtrack == 2);
        CHECK(entries[1].title == "Stage 2");

        ctrl.playNext();
        REQUIRE(pumpUntil(ctrl, [&] {
            return ctrl.view().hasTrack() && ctrl.view().track->subtrack == 1;
        }));
        CHECK(ctrl.view().track->gd3.trackEn == "Stage 2");

        // Ponowne dodanie pojedynczego (juz zkeszowanego) pliku wielosciezkowego zglasza 1 plik, nie 3
        ctrl.submitPaths({nsfeFile});
        REQUIRE(pumpUntil(ctrl, [&] { return ctrl.playlists().playlist(0).entries.size() == 6; }));
        REQUIRE(ctrl.view().notice.has_value());
        CHECK(ctrl.view().notice->text.find("1") != std::string::npos);
        CHECK(ctrl.view().notice->text.find("3") == std::string::npos);
    }

    // expandFileEntries klamruje durationMs > 24 h (idempotencja saveJson -> loadJson)
    {
        playlist::PlaylistModel pm;
        REQUIRE(pm.addPlaylist("Clamp").ok());
        playlist::Entry unexp{nsfeFile, "", 0, 0, true};
        REQUIRE(pm.insert(0, 0, std::span<const playlist::Entry>(&unexp, 1)).ok());
        const playlist::Entry big[] = {
            {nsfeFile, "Over24h\tTitle", 100'000'000ull, 0, false},
            {nsfeFile, "Second", 1500ull, 1, false},
        };
        CHECK(pm.expandFileEntries(nsfeFile, big) == 1);
        REQUIRE(pm.playlist(0).entries.size() == 2);
        CHECK(pm.playlist(0).entries[0].durationMs == 86'400'000ull);
        CHECK(pm.playlist(0).entries[0].title == "Over24h Title");
        const std::string saved = playlist::saveJson(pm);
        auto loaded = playlist::loadJson(saved);
        REQUIRE(loaded.ok());
        CHECK(playlist::saveJson(loaded.value()) == saved);
    }

    // openStartupFile honoruje defaultSubtrack z naglowka (first_track = 2 -> Stage 3) i ustawia na nim kursor
    {
        const fs::path defFile = td.path / L"default_sub.nsfe";
        writeBytes(defFile, makeSyntheticNsfe(3, 2));

        app::ControllerOptions opt;
        opt.nullAudio = true;
        opt.autoplay = true;
        app::AppController ctrl(opt);
        REQUIRE(ctrl.start());

        ctrl.openStartupFile(defFile);
        REQUIRE(pumpUntil(ctrl, [&] {
            return ctrl.playlists().playlistCount() > 0 &&
                   ctrl.playlists().playlist(0).entries.size() == 3 &&
                   ctrl.view().hasTrack() &&
                   ctrl.view().track->subtrack == 2;
        }));
        CHECK(ctrl.view().track->gd3.trackEn == "Stage 3");
        CHECK(ctrl.playlists().playlist(0).cursor == 2);
    }
}
