// Konfiguracja proporcji i rozmiarow czcionek dla kompaktowego ukladu okna (UiLayout::Compact).
// Czyste stale i przeliczenia geometrii (bez ImGui) - latwe do konfiguracji i testowania.
#pragma once

#include <algorithm>
#include <cmath>

namespace vgmplay::ui {

struct CompactLayoutConfig {
    // Zmniejszenie czcionki o 1/3 (ok. 67% bazowego rozmiaru) dla Info, Playlisty i Trackera.
    static constexpr float FONT_SCALE = 0.67f;
    // Zmniejszenie wysokosci dolnego oscyloskopu master (os V) o 50%.
    static constexpr float SCOPE_HEIGHT_SCALE = 0.5f;
    // Zwiekszenie szerokosci okna Info (wzgledem klasycznego lewego panelu), zeby zmiescic 3 kolumny tekstu.
    static constexpr float INFO_WIDTH_SCALE = 2.15f;
    // Maksymalny udzial szerokosci okna Info w dolnym pasie (ochrona przed zgnieceniem oscyloskopu master).
    static constexpr float INFO_MAX_WIDTH_SHARE = 0.58f;
    // Czesc gornego pasa przeznaczona na zintegrowana Playliste + panel folderow obok panelu Transport.
    static constexpr float TOP_BAR_PLAYLIST_SHARE = 0.58f;
    // Uklad oscyloskopow kanalow: 2 rzedy (1,3,5... nad 2,4,6...), 1 oscyloskop = 2 kolumny nut.
    static constexpr int SCOPE_ROWS = 2;
    static constexpr int CHANNELS_PER_SCOPE = 2;
    // Klasyczna skala bocznego panelu (odniesienie dla INFO_WIDTH_SCALE).
    static constexpr float CLASSIC_SIDE_PANEL_SCALE = 0.7f;
};

struct PanelRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

struct CompactWindowGeometry {
    PanelRect transport;
    PanelRect playlist;
    PanelRect tracker;
    PanelRect info;
    PanelRect scope;
    PanelRect status;
};

// Wylicza prostokaty wszystkich paneli w ukladzie Compact (proporcjonalnie do W, H i bazowego lh).
[[nodiscard]] inline CompactWindowGeometry computeCompactGeometry(float W, float H, float lh, float gap,
                                                                  float statusH, float hintSpace,
                                                                  float playlistFontScale = 0.0f) noexcept
{
    CompactWindowGeometry g{};
    const float compactLh = lh * CompactLayoutConfig::FONT_SCALE;
    (void)playlistFontScale; // zmiana rozmiaru czcionki zmienia ilosc miesczacego sie tekstu, nigdy rozmiar panelu

    // Gorny pas: stala wysokosc niezalezna od skali czcionki (~23% wysokosci okna, min. na wygodny widok playlisty).
    const float minForLines = (compactLh + 4.0f) + 12.5f * (compactLh + 2.0f) + 8.0f;
    const float topBarH = std::clamp(std::max(H * 0.23f, minForLines), lh * 11.5f, H * 0.34f);
    const float innerW = std::max(1.0f, W - 3.0f * gap);
    const float minTransportW = std::min(innerW * 0.52f, lh * 26.0f);
    const float transportW = std::clamp(innerW * (1.0f - CompactLayoutConfig::TOP_BAR_PLAYLIST_SHARE),
                                        minTransportW, innerW * 0.55f);
    const float playlistW = std::max(1.0f, innerW - transportW);
    g.transport = {gap, gap, transportW, topBarH};
    g.playlist = {gap + transportW + gap, gap, playlistW, topBarH};

    const float bodyY = topBarH + 2.0f * gap;
    const float bodyH = std::max(1.0f, H - bodyY - statusH - 2.0f * gap - hintSpace);

    // Dolny pas: Info po lewej (szerokosc x1.5, wysokosc == dolny oscyloskop), Master Scope po prawej (wysokosc x0.5).
    const float classicScopeH = std::clamp(bodyH * 0.25f, lh * 5.0f, lh * 12.0f);
    const float bottomH = std::clamp(classicScopeH * CompactLayoutConfig::SCOPE_HEIGHT_SCALE,
                                     std::max(lh * 2.5f, compactLh * 4.2f), bodyH * 0.35f);
    const float classicLeftW = std::clamp(W * 0.32f * CompactLayoutConfig::CLASSIC_SIDE_PANEL_SCALE,
                                          lh * 11.0f, lh * 21.0f);
    const float infoW = std::clamp(classicLeftW * CompactLayoutConfig::INFO_WIDTH_SCALE,
                                   lh * 12.0f, innerW * CompactLayoutConfig::INFO_MAX_WIDTH_SHARE);
    const float scopeW = std::max(1.0f, innerW - infoW);

    const float trackerH = std::max(1.0f, bodyH - bottomH - gap);
    const float bottomY = bodyY + trackerH + gap;

    // Glowne okno z nutami i oscyloskopami na cala szerokosc ekranu.
    g.tracker = {gap, bodyY, std::max(1.0f, W - 2.0f * gap), trackerH};
    g.info = {gap, bottomY, infoW, bottomH};
    g.scope = {gap + infoW + gap, bottomY, scopeW, bottomH};
    g.status = {gap, H - statusH - gap - hintSpace, std::max(1.0f, W - 2.0f * gap), statusH};
    return g;
}

} // namespace vgmplay::ui
