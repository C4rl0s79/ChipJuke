// Testy kontenera xSF / PlayStation 1 PSF (format, loader z .minipsf + .psflib,
// PsfDecoder, buildPsfPattern, ochrona przed path-traversal i uszkodzonymi plikami).
#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "vgmplay/chipstate.hpp"
#include "vgmplay/format.hpp"
#include "vgmplay/loader.hpp"
#include "vgmplay/vgm_decoder.hpp"

namespace {

namespace fs = std::filesystem;

void putLe32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v)
{
    buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

// Mini-asembler MIPS R3000A do syntetycznego PS-X EXE generujacego dzwiek przez Sony SPU.
struct MipsEmitter {
    std::vector<std::uint32_t> words;

    void emit(std::uint32_t insn) { words.push_back(insn); }
    void nop() { emit(0x00000000u); }
    // lui rt, imm16
    void lui(std::uint32_t rt, std::uint16_t imm) { emit((0x0Fu << 26) | (rt << 16) | imm); }
    // ori rt, rs, imm16
    void ori(std::uint32_t rt, std::uint32_t rs, std::uint16_t imm)
    {
        emit((0x0Du << 26) | (rs << 21) | (rt << 16) | imm);
    }
    // sh rt, offset(base)
    void sh(std::uint32_t rt, std::uint32_t base, std::int16_t off)
    {
        emit((0x29u << 26) | (base << 21) | (rt << 16) | static_cast<std::uint16_t>(off));
    }
    // j target (26-bit word address)
    void j(std::uint32_t addr) { emit((0x02u << 26) | ((addr >> 2) & 0x03FFFFFFu)); }
};

// Buduje obraz PS-X EXE (>= 0x800 B), ktory wgrywa petlowy blok ADPCM pod adres 0x1000 w SPU RAM,
// uruchamia glos 0 (pitch 0x1000 = C-4) i glos 1 (pitch 0x1400 = ~E-4), po czym kreci sie w petli.
std::vector<std::uint8_t> buildSyntheticPsxExe(std::uint32_t baseAddr = 0x80010000u,
                                               std::uint16_t voice0Pitch = 0x1000u,
                                               std::uint16_t voice1Pitch = 0x1400u)
{
    MipsEmitter m;
    constexpr std::uint32_t kR8 = 8; // $t0 = baza rejestrow I/O (0x1F800000)
    constexpr std::uint32_t kR9 = 9; // $t1 = wartosc do zapisu

    m.lui(kR8, 0x1F80u);

    auto writeSpu = [&](std::uint16_t regOff, std::uint16_t val) {
        m.ori(kR9, 0, val);
        m.sh(kR9, kR8, static_cast<std::int16_t>(regOff));
    };

    // Wgraj 16-bajtowy zapetlony blok ADPCM (fala prostokatna +7 / -7) pod SPU RAM 0x1000 (0x0200 << 3).
    writeSpu(0x1DA6u, 0x0200u); // H_SPUaddr = 0x1000
    writeSpu(0x1DA8u, 0x0300u); // byte0 = 0x00 (shift=0, filter=0), byte1 = 0x03 (loop end + repeat)
    writeSpu(0x1DA8u, 0x7777u);
    writeSpu(0x1DA8u, 0x7777u);
    writeSpu(0x1DA8u, 0x7777u);
    writeSpu(0x1DA8u, 0x9999u);
    writeSpu(0x1DA8u, 0x9999u);
    writeSpu(0x1DA8u, 0x9999u);
    writeSpu(0x1DA8u, 0x9999u);

    // Wlacz SPU i glowna glosnosc L/R.
    writeSpu(0x1DAAu, 0xC000u); // H_SPUctrl
    writeSpu(0x1D80u, 0x3FFFu); // Main Vol L
    writeSpu(0x1D82u, 0x3FFFu); // Main Vol R

    // Glos 0 (0x1C00)
    writeSpu(0x1C00u, 0x3FFFu);      // Vol L
    writeSpu(0x1C02u, 0x3FFFu);      // Vol R
    writeSpu(0x1C04u, voice0Pitch);  // Pitch
    writeSpu(0x1C06u, 0x0200u);      // Start addr
    writeSpu(0x1C08u, 0x000Fu);      // ADSR1 (instant attack, max sustain)
    writeSpu(0x1C0Au, 0x0000u);      // ADSR2
    writeSpu(0x1C0Eu, 0x0200u);      // Loop addr

    // Glos 1 (0x1C10)
    writeSpu(0x1C10u, 0x3FFFu);      // Vol L
    writeSpu(0x1C12u, 0x3FFFu);      // Vol R
    writeSpu(0x1C14u, voice1Pitch);  // Pitch
    writeSpu(0x1C16u, 0x0200u);      // Start addr
    writeSpu(0x1C18u, 0x000Fu);      // ADSR1
    writeSpu(0x1C1Au, 0x0000u);      // ADSR2
    writeSpu(0x1C1Eu, 0x0200u);      // Loop addr

    // KON: uruchom glosy 0 i 1 (bit 0 i 1).
    writeSpu(0x1D88u, 0x0003u);

    // Nieskonczona petla pod biezacym adresem.
    const std::uint32_t loopAddr = baseAddr + static_cast<std::uint32_t>(m.words.size() * 4u);
    m.j(loopAddr);
    m.nop();

    const std::uint32_t codeBytes = static_cast<std::uint32_t>(m.words.size() * 4u);
    std::vector<std::uint8_t> exe(0x800u + codeBytes, 0);
    std::memcpy(exe.data(), "PS-X EXE", 8);
    putLe32(exe, 0x10, baseAddr);     // pc0
    putLe32(exe, 0x14, 0);            // gp0
    putLe32(exe, 0x18, baseAddr);     // t_addr
    putLe32(exe, 0x1C, codeBytes);    // t_size
    putLe32(exe, 0x30, 0x801FFF00u);  // s_addr

    for (std::size_t i = 0; i < m.words.size(); ++i) {
        putLe32(exe, 0x800u + i * 4u, m.words[i]);
    }
    return exe;
}

double computeRms(const std::vector<float>& stereo)
{
    if (stereo.empty()) return 0.0;
    double sum = 0.0;
    for (float s : stereo) sum += static_cast<double>(s) * static_cast<double>(s);
    return std::sqrt(sum / static_cast<double>(stereo.size()));
}

void writeFileBytes(const fs::path& p, const std::vector<std::uint8_t>& data)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    REQUIRE(out.good());
}

struct TempDir {
    fs::path dir;
    explicit TempDir(const char* name)
    {
        dir = fs::temp_directory_path() / (std::string("vgmplay_psf_test_") + name);
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("format: parsePsfContainer parsuje naglowek xSF, [TAG] i PS-X EXE")
{
    using namespace vgmplay::format;
    const auto exe = buildSyntheticPsxExe();
    const std::string tags =
        "title=Test PS1 Track\n"
        "artist=Synthetic Composer\n"
        "game=ChipJuke PSX\n"
        "year=1997\n"
        "length=1:23.500\n"
        "fade=5.0\n"
        "volume=1.25\n"
        "_refresh=50\n";
    auto packed = packPsf1(exe, tags);
    REQUIRE(packed.ok());
    const auto& psf = packed.value();

    CHECK(identifyTrackFormat(psf) == TrackFormat::Psf);
    CHECK(trackFormatName(TrackFormat::Psf) == "PSF");
    CHECK(isSupportedExtension("song.psf"));
    CHECK(isSupportedExtension("track.minipsf"));
    CHECK(isSupportedExtension("track.psf.gz"));
    CHECK_FALSE(isSupportedExtension("base.psflib"));

    auto parsed = parsePsfContainer(psf);
    REQUIRE(parsed.ok());
    const auto& c = parsed.value();
    CHECK(c.pc0 == 0x80010000u);
    CHECK(c.textAddr == 0x80010000u);
    CHECK(c.refreshHz == 50u);
    CHECK(c.volume == doctest::Approx(1.25f));
    CHECK(c.info.tags.trackEn == "Test PS1 Track");
    CHECK(c.info.tags.authorEn == "Synthetic Composer");
    CHECK(c.info.tags.gameEn == "ChipJuke PSX");
    CHECK(c.info.tags.systemEn == "PlayStation");
    CHECK(c.info.tags.releaseDate == "1997");
    REQUIRE(c.info.subtracks.size() == 1);
    CHECK(c.info.subtracks[0].hasLength);
    CHECK(c.info.subtracks[0].durationMs == 83500ull);
    CHECK(c.info.subtracks[0].fadeMs == 5000u);
}

TEST_CASE("format: parsePsfContainer odrzuca uszkodzony CRC32, zla wersje i niepoprawny PS-X EXE")
{
    using namespace vgmplay::format;
    const auto exe = buildSyntheticPsxExe();
    auto packed = packPsf1(exe, "title=Ok\n");
    REQUIRE(packed.ok());

    SUBCASE("zly CRC32")
    {
        auto bad = packed.value();
        bad[12] ^= 0xFFu;
        auto r = parsePsfContainer(bad);
        CHECK_FALSE(r.ok());
        CHECK(r.error().code == vgmplay::ErrorCode::BadHeader);
    }
    SUBCASE("nieobslugiwana wersja xSF (PSF2 0x02)")
    {
        auto bad = packed.value();
        bad[3] = 0x02u;
        auto r = parsePsfContainer(bad);
        CHECK_FALSE(r.ok());
        CHECK(r.error().code == vgmplay::ErrorCode::BadHeader);
    }
    SUBCASE("uciety strumien")
    {
        auto bad = packed.value();
        bad.resize(20);
        auto r = parsePsfContainer(bad);
        CHECK_FALSE(r.ok());
        CHECK(r.error().code == vgmplay::ErrorCode::Truncated);
    }
    SUBCASE("pc0 poza zmapowanym RAM PS1 (ochrona przed NULL dereference)")
    {
        auto badExe = exe;
        putLe32(badExe, 0x10, 0x12345678u);
        auto badPsf = packPsf1(badExe, "title=BadPC\n");
        REQUIRE(badPsf.ok());
        auto r = parsePsfContainer(badPsf.value());
        CHECK_FALSE(r.ok());
        CHECK(r.error().code == vgmplay::ErrorCode::BadHeader);
    }
    SUBCASE("pc0 == 0 bez _lib jest odrzucane")
    {
        auto badExe = exe;
        putLe32(badExe, 0x10, 0u);
        auto badPsf = packPsf1(badExe, "title=ZeroPC\n");
        REQUIRE(badPsf.ok());
        auto r = parsePsfContainer(badPsf.value());
        CHECK_FALSE(r.ok());
        CHECK(r.error().code == vgmplay::ErrorCode::BadHeader);
    }
}

TEST_CASE("engine: PsfDecoder nie crashuje na buforze samych NOP (guard na koncu 2 MiB RAM)")
{
    using namespace vgmplay;
    std::vector<std::uint8_t> nopExe(0x800u + 0x100u, 0);
    std::memcpy(nopExe.data(), "PS-X EXE", 8);
    putLe32(nopExe, 0x10, 0x801FF000u); // tuz przed koncem 2 MiB RAM
    putLe32(nopExe, 0x18, 0x801FF000u);
    putLe32(nopExe, 0x1C, 0x100u);
    putLe32(nopExe, 0x30, 0x801F0000u);
    auto packed = format::packPsf1(nopExe, "title=NopSled\nlength=0:01\n");
    REQUIRE(packed.ok());

    auto dec = engine::makeDecoder(format::TrackFormat::Psf);
    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.maxBlockFrames = kMaxBlockFrames;
    REQUIRE(dec->open(packed.value(), cfg).ok());
    REQUIRE(dec->start().ok());
    std::vector<float> buf(2u * kMaxBlockFrames, 0.0f);
    for (int i = 0; i < 4; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, nullptr);
        CHECK(rr.frames <= kMaxBlockFrames);
    }
}

TEST_CASE("engine: PsfDecoder generuje dzwiek, wycisza glosy SPU i obsluguje seek")
{
    using namespace vgmplay;
    const auto exe = buildSyntheticPsxExe();
    auto packed = format::packPsf1(exe, "title=Audio Test\nlength=0:10\nfade=1\n");
    REQUIRE(packed.ok());

    auto dec = engine::makeDecoder(format::TrackFormat::Psf);
    REQUIRE(dec != nullptr);

    DecoderConfig cfg;
    cfg.sampleRate = 48000; // przetestuj jednoczesnie resampling 44100 -> 48000 Hz
    cfg.maxBlockFrames = kMaxBlockFrames;
    cfg.loopCount = 1;
    cfg.fadeMs = 500;
    auto infoRes = dec->open(packed.value(), cfg);
    REQUIRE(infoRes.ok());
    const TrackInfo& info = infoRes.value();
    CHECK(info.format == "PSF");
    REQUIRE(info.layout.devices.size() == 1);
    CHECK(info.layout.devices[0].name == "Sony SPU");
    CHECK(info.layout.devices[0].channelCount == 24);
    CHECK(info.layout.channels.size() == 24);

    REQUIRE(dec->start().ok());

    std::vector<float> buf(2u * kMaxBlockFrames, 0.0f);
    ScopeBlock scope{};
    double maxRms = 0.0;
    double ch0Peak = 0.0;
    double ch1Peak = 0.0;
    double ch5Peak = 0.0;
    for (int i = 0; i < 16; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, &scope);
        REQUIRE(rr.frames == kMaxBlockFrames);
        CHECK_FALSE(rr.ended);
        CHECK(scope.extraStreamCount == 24);
        CHECK((scope.extraDesc[0].flags & kScopeStreamAvailable) != 0);
        for (std::uint32_t f = 0; f < scope.frames; ++f) {
            ch0Peak = std::max<double>(ch0Peak, std::fabs(scope.extra[0][f]));
            ch1Peak = std::max<double>(ch1Peak, std::fabs(scope.extra[1][f]));
            ch5Peak = std::max<double>(ch5Peak, std::fabs(scope.extra[5][f]));
        }
        maxRms = std::max(maxRms, computeRms(buf));
    }
    CHECK(maxRms > 0.02);
    CHECK(ch0Peak > 0.02);
    CHECK(ch1Peak > 0.02);
    CHECK(ch5Peak < 1e-4);

    // Wycisz wszystkie 24 glosy SPU -> po oproznieniu biezacego bloku SPU (~256 probek) idealna cisza.
    dec->setMute(0, MuteMask{0x00FFFFFFu, 0u});
    for (int i = 0; i < 2; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, nullptr);
        REQUIRE(rr.frames == kMaxBlockFrames);
    }
    double mutedRms = 0.0;
    for (int i = 0; i < 6; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, nullptr);
        REQUIRE(rr.frames == kMaxBlockFrames);
        mutedRms = std::max(mutedRms, computeRms(buf));
    }
    CHECK(mutedRms < 1e-4);

    // Odcisz glos 1 (zostaw glos 0 wyciszony) -> dzwiek wraca natychmiast!
    dec->setMute(0, MuteMask{0x00FFFFFDu, 0u});
    double unmutedRms = 0.0;
    for (int i = 0; i < 8; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, nullptr);
        REQUIRE(rr.frames == kMaxBlockFrames);
        unmutedRms = std::max(unmutedRms, computeRms(buf));
    }
    CHECK(unmutedRms > 0.01);

    // Przewijanie w przod i w tyl.
    REQUIRE(dec->seek(48000).ok());
    CHECK(dec->positionFrames() == 48000);
    REQUIRE(dec->seek(0).ok());
    CHECK(dec->positionFrames() == 0);
}

TEST_CASE("chipstate: buildPsfPattern dekoduje nuty z glosow Sony SPU")
{
    using namespace vgmplay;
    const auto exe = buildSyntheticPsxExe(0x80010000u, 0x1000u, 0x1400u);
    auto packed = format::packPsf1(exe, "title=Pattern Test\nlength=0:01\n");
    REQUIRE(packed.ok());
    auto hdr = format::parsePsfHeader(packed.value());
    REQUIRE(hdr.ok());

    chipstate::PatternOptions opt;
    opt.rowTicks = 2205; // 20 wierszy / s
    opt.maxRows = 20;
    auto patRes = chipstate::buildPsfPattern(packed.value(), hdr.value(), 0, opt);
    REQUIRE(patRes.ok());
    const auto& pat = patRes.value();
    CHECK(pat.channels.size() == 24);
    CHECK(pat.rowCount == 20);

    bool sawVoice0Note = false;
    bool sawVoice1Note = false;
    for (std::uint64_t r = 0; r < pat.rowCount; ++r) {
        const auto& c0 = pat.at(r, 0);
        const auto& c1 = pat.at(r, 1);
        if (c0.note == 60) sawVoice0Note = true; // 0x1000 -> C-4 (MIDI 60)
        if (c1.note >= 63 && c1.note <= 65) sawVoice1Note = true; // 0x1400 -> ~E-4
    }
    CHECK(sawVoice0Note);
    CHECK(sawVoice1Note);
}

TEST_CASE("loader: .minipsf + .psflib scala segmenty RAM i odrzuca path-traversal")
{
    using namespace vgmplay;
    TempDir tmp("minipsf");

    // Baza (.psflib): pelny program pod 0x80010000 z domyslnym pitchem 0x1000.
    const auto libExe = buildSyntheticPsxExe(0x80010000u, 0x1000u, 0x1400u);
    auto libPacked = format::packPsf1(libExe, "_refresh=50\n");
    REQUIRE(libPacked.ok());
    writeFileBytes(tmp.dir / "game_base.psflib", libPacked.value());

    // .minipsf: pusty segment danych (t_size = 0) oraz pc0 == 0 — dziedziczy pc0 = 0x80010000 z game_base.psflib!
    std::vector<std::uint8_t> miniExe(0x800u, 0);
    std::memcpy(miniExe.data(), "PS-X EXE", 8);
    putLe32(miniExe, 0x10, 0u);
    putLe32(miniExe, 0x18, 0x80010000u);
    putLe32(miniExe, 0x1C, 0);
    putLe32(miniExe, 0x30, 0u);

    auto miniPacked = format::packPsf1(miniExe, "_lib=game_base.psflib\ntitle=Mini Track\nlength=0:05\n");
    REQUIRE(miniPacked.ok());
    const fs::path miniPath = tmp.dir / "track01.minipsf";
    writeFileBytes(miniPath, miniPacked.value());

    // loadTrackFromMemory nie moze wykonywac I/O dyskowego nawet gdy przekazano informacyjny path!
    {
        auto evilMem = format::packPsf1(miniExe, "_lib=../secret.psflib\ntitle=MemOnly\n");
        REQUIRE(evilMem.ok());
        auto memRes = loader::loadTrackFromMemory(evilMem.value(), miniPath);
        CHECK(memRes.ok()); // nie probuje otwierac ../secret.psflib z dysku
    }

    auto loaded = loader::loadTrackFromFile(miniPath);
    REQUIRE(loaded.ok());
    const auto& tr = loaded.value();
    CHECK(tr.isPsf());
    CHECK(tr.gd3.trackEn == "Mini Track");

    // Scalony bufor w LoadedTrack musi byc samowystarczalny (dzialac z pamieci bez dostepu do dysku).
    auto dec = engine::makeDecoder(tr.formatKind);
    DecoderConfig cfg;
    cfg.sampleRate = 44100;
    cfg.maxBlockFrames = kMaxBlockFrames;
    REQUIRE(dec->open(tr.raw(), cfg).ok());
    REQUIRE(dec->start().ok());
    std::vector<float> buf(2u * kMaxBlockFrames, 0.0f);
    double rms = 0.0;
    for (int i = 0; i < 12; ++i) {
        const auto rr = dec->render(buf.data(), kMaxBlockFrames, nullptr);
        REQUIRE(rr.frames == kMaxBlockFrames);
        rms = std::max(rms, computeRms(buf));
    }
    CHECK(rms > 0.02);

    // Path-traversal w _lib musi zostac odrzucony z kodem PathRejected.
    auto evilPacked = format::packPsf1(miniExe, "_lib=../secret.psflib\ntitle=Evil\n");
    REQUIRE(evilPacked.ok());
    const fs::path evilPath = tmp.dir / "evil.minipsf";
    writeFileBytes(evilPath, evilPacked.value());
    auto evilRes = loader::loadTrackFromFile(evilPath);
    CHECK_FALSE(evilRes.ok());
    CHECK(evilRes.error().code == ErrorCode::PathRejected);
}
