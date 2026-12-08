// Testy kompaktowego ukladu okna (UiLayout::Compact), jego stalych konfiguracyjnych,
// geometrii paneli przy skalowaniu okna oraz serializacji ustawienia w settings.json.
#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

#include "vgmplay/settings.hpp"
#include "vgmplay_ui/layout_config.h"
#include "vgmplay_ui/scroll_layout.h"

TEST_CASE("ui layout: CompactLayoutConfig i szerokosc pary kolumn pod jednym oscyloskopem")
{
    using namespace vgmplay::ui;
    CHECK(CompactLayoutConfig::FONT_SCALE == doctest::Approx(0.67f));
    CHECK(CompactLayoutConfig::SCOPE_HEIGHT_SCALE == doctest::Approx(0.5f));
    CHECK(CompactLayoutConfig::INFO_WIDTH_SCALE == doctest::Approx(2.15f));
    CHECK(CompactLayoutConfig::SCOPE_ROWS == 2);
    CHECK(CompactLayoutConfig::CHANNELS_PER_SCOPE == 2);

    const float cw = 8.0f;
    for (int cellChars : {9, 13}) {
        const float colCompact = compactChannelColumnWidth(cw, cellChars);
        const float colClassic = channelColumnWidth(cw, cellChars);
        CHECK(colCompact > 0.0f);
        // Dwie kolumny nut w Compact zajmuja dokladnie tyle co jeden szeroki oscyloskop.
        CHECK(colCompact * 2.0f == doctest::Approx(colClassic));
    }
}

TEST_CASE("ui layout: computeCompactGeometry zachowuje proporcje i brak nakladania paneli")
{
    using namespace vgmplay::ui;
    struct Size { float w, h; };
    for (Size sz : {Size{1280.0f, 720.0f}, Size{1920.0f, 1080.0f}, Size{960.0f, 600.0f}}) {
        const float lh = 16.0f;
        const float gap = 5.0f;
        const float statusH = lh * 1.5f;
        const CompactWindowGeometry g = computeCompactGeometry(sz.w, sz.h, lh, gap, statusH, 0.0f);

        // C: Transport i Playlista w jednym gornym pasie, obok siebie, bez nakladania.
        CHECK(g.transport.y == doctest::Approx(g.playlist.y));
        CHECK(g.transport.h == doctest::Approx(g.playlist.h));
        CHECK(g.transport.x + g.transport.w + gap == doctest::Approx(g.playlist.x));
        CHECK(g.playlist.x + g.playlist.w + gap == doctest::Approx(sz.w));
        // Wysokosc playlisty miesci pasek tytulu + co najmniej 8 linii tekstu utworow.
        const float compactLh = lh * CompactLayoutConfig::FONT_SCALE;
        const float listH = g.playlist.h - (compactLh + 4.0f) - 5.0f;
        CHECK(listH >= 8.0f * (compactLh + 2.0f));

        // D: Tracker na cala szerokosc okna, pod gornym pasem.
        CHECK(g.tracker.x == doctest::Approx(gap));
        CHECK(g.tracker.w == doctest::Approx(sz.w - 2.0f * gap));
        CHECK(g.tracker.y >= g.transport.y + g.transport.h + gap - 0.5f);

        // A + B: Info i dolny oscyloskop master maja ta sama wysokosc i koncza sie w tej samej linii.
        CHECK(g.info.y == doctest::Approx(g.scope.y));
        CHECK(g.info.h == doctest::Approx(g.scope.h));
        CHECK(g.info.y + g.info.h == doctest::Approx(g.scope.y + g.scope.h));
        CHECK(g.info.x + g.info.w + gap == doctest::Approx(g.scope.x));
        CHECK(g.scope.x + g.scope.w + gap == doctest::Approx(sz.w));
        CHECK(g.info.y >= g.tracker.y + g.tracker.h + gap - 0.5f);

        // Info ma szerokosc ~1.5x klasycznego lewego panelu (w granicach limitu INFO_MAX_WIDTH_SHARE).
        const float classicLeftW = std::clamp(sz.w * 0.32f * CompactLayoutConfig::CLASSIC_SIDE_PANEL_SCALE,
                                              lh * 11.0f, lh * 21.0f);
        const float expectedInfoW = std::clamp(classicLeftW * CompactLayoutConfig::INFO_WIDTH_SCALE,
                                               lh * 12.0f, (sz.w - 3.0f * gap) * CompactLayoutConfig::INFO_MAX_WIDTH_SHARE);
        CHECK(g.info.w == doctest::Approx(expectedInfoW));

        // Pasek statusu pod dolnym pasem, w granicach okna.
        CHECK(g.status.y >= g.scope.y + g.scope.h + gap - 0.5f);
        CHECK(g.status.y + g.status.h + gap == doctest::Approx(sz.h));

        // Zmiana rozmiaru czcionki playlisty NIE zmienia rozmiaru paneli.
        const CompactWindowGeometry gBig = computeCompactGeometry(sz.w, sz.h, lh, gap, statusH, 0.0f, 1.5f);
        const CompactWindowGeometry gSmall = computeCompactGeometry(sz.w, sz.h, lh, gap, statusH, 0.0f, 0.5f);
        CHECK(gBig.transport.h == doctest::Approx(g.transport.h));
        CHECK(gSmall.transport.h == doctest::Approx(g.transport.h));
        CHECK(gBig.playlist.h == doctest::Approx(g.playlist.h));
    }
}

TEST_CASE("settings: ui.layout serializuje sie jako classic / compact")
{
    using namespace vgmplay::settings;
    Settings s;
    CHECK(s.ui.layout == UiLayout::Classic);

    s.ui.layout = UiLayout::Compact;
    s.ui.fontScaleTransport = 1.25f;
    s.ui.fontScalePlaylist = 0.75f;
    s.ui.fontScaleTracker = 0.65f;
    s.ui.fontScaleInfo = 0.80f;
    s.library.quickFoldersRoot = "C:/Music/Chiptune";
    const std::string json = toJson(s);
    CHECK(json.find("\"layout\": \"compact\"") != std::string::npos);

    std::vector<vgmplay::Warning> warns;
    auto parsed = fromJson(json, &warns);
    REQUIRE(parsed.ok());
    CHECK(parsed.value().ui.layout == UiLayout::Compact);
    CHECK(parsed.value().ui.fontScaleTransport == doctest::Approx(1.25f));
    CHECK(parsed.value().ui.fontScalePlaylist == doctest::Approx(0.75f));
    CHECK(parsed.value().ui.fontScaleTracker == doctest::Approx(0.65f));
    CHECK(parsed.value().ui.fontScaleInfo == doctest::Approx(0.80f));
    CHECK(parsed.value().library.quickFoldersRoot == "C:/Music/Chiptune");
    CHECK(warns.empty());

    // Nieznana wartosc -> domyslny Classic + ostrzezenie.
    auto bad = fromJson(R"({"schemaVersion":1,"ui":{"layout":"weird"}})", &warns);
    REQUIRE(bad.ok());
    CHECK(bad.value().ui.layout == UiLayout::Classic);
    CHECK_FALSE(warns.empty());
}
