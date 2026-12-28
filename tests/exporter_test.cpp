#include "app_controller.h"
#include "exporter.hpp"
#include "vgmplay/loader.hpp"

#include <doctest/doctest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {
namespace fs = std::filesystem;

std::vector<std::uint8_t> readAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
} // namespace

TEST_SUITE("app/exporter")
{
    TEST_CASE("exportTrackToWav i exportTrackToMidi tworza poprawne pliki WAV oraz SMF Type 1")
    {
        const fs::path src = fs::path(VGMPLAY_TEST_DATA_DIR) / "valid" / "sn76489_frames_v101_gd3en.vgm";
        auto lr = vgmplay::loader::loadTrackFromFile(src);
        REQUIRE(lr);

        const fs::path tmpDir = fs::temp_directory_path() / "vgmplay_exporter_test";
        std::error_code ec;
        fs::create_directories(tmpDir, ec);
        const fs::path wavPath = tmpDir / "test.wav";
        const fs::path midPath = tmpDir / "test.mid";
        fs::remove(wavPath, ec);
        fs::remove(midPath, ec);

        vgmplay::app::WavExportOptions wo;
        wo.sampleRate = 44100;
        wo.loopCount = 1;
        wo.fadeMs = 200;
        auto wr = vgmplay::app::exportTrackToWav(lr.value(), wavPath, wo);
        REQUIRE(wr);

        const auto wav = readAll(wavPath);
        REQUIRE(wav.size() > 44);
        CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0);
        CHECK(std::memcmp(wav.data() + 8, "WAVEfmt ", 8) == 0);
        CHECK(std::memcmp(wav.data() + 36, "data", 4) == 0);

        auto mr = vgmplay::app::exportTrackToMidi(lr.value(), 0, midPath);
        REQUIRE(mr);
        CHECK(mr.value().exportedTracks >= 1);

        const auto mid = readAll(midPath);
        REQUIRE(mid.size() > 22);
        CHECK(std::memcmp(mid.data(), "MThd", 4) == 0);
        CHECK(mid[9] == 1); // SMF Type 1
        CHECK(std::memcmp(mid.data() + 14, "MTrk", 4) == 0);

        fs::remove_all(tmpDir, ec);
    }

    TEST_CASE("AppController::addTrackAsNewPlaylist tworzy nowa playliste z pojedynczym utworem")
    {
        vgmplay::app::ControllerOptions opts;
        opts.nullAudio = true;
        vgmplay::app::AppController ctrl(opts);
        REQUIRE(ctrl.start());
        ctrl.pump();

        const std::size_t before = ctrl.playlists().playlistCount();
        const fs::path src = fs::path(VGMPLAY_TEST_DATA_DIR) / "valid" / "sn76489_frames_v101_gd3en.vgm";
        ctrl.addTrackAsNewPlaylist(src, 0, false);

        REQUIRE(ctrl.playlists().playlistCount() == before + 1);
        const auto& pl = ctrl.playlists().playlist(ctrl.playlists().activeIndex());
        REQUIRE(pl.entries.size() == 1);
        CHECK(pl.entries[0].path == src);
    }
}
