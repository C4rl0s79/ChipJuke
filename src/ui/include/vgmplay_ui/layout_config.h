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
                                                                  float playlistFontScale = 0.0f,
                                                                  bool hideBottomScope = false) noexcept
{
    CompactWindowGeometry g{};
    const float compactLh = lh * CompactLayoutConfig::FONT_SCALE;
    (void)playlistFontScale; // zmiana rozmiaru czcionki zmienia ilosc miesczacego sie tekstu, nigdy rozmiar panelu

    // Gorny pas: stala wysokosc niezalezna od skali czcionki (~23% wysokosci okna; na telefonie < 7" wiekszy bez dolnej belki).
    // W trybie portretu (H > W, np. tablet pionowo) trzymamy gorny i dolny pas kompaktowo przy krawedziach,
    // oddajac maksymalna powierzchnie w srodku na nuty (Tracker / Piano Roll).
    const bool portrait = H > W * 1.05f;
    const float minForLines = (compactLh + 4.0f) + 12.5f * (compactLh + 2.0f) + 8.0f;
    const float topBarH = hideBottomScope
                              ? std::clamp(std::max(H * 0.36f, lh * 10.5f), lh * 10.0f, H * 0.42f)
                              : (portrait ? std::clamp(minForLines, lh * 10.0f, std::min(H * 0.22f, lh * 13.0f))
                                          : std::clamp(std::max(H * 0.23f, minForLines), lh * 11.5f, H * 0.34f));
    const float innerW = std::max(1.0f, W - 3.0f * gap);
    const float minTransportW = std::min(innerW * 0.52f, lh * 26.0f);
    const float transportW = std::clamp(innerW * (1.0f - CompactLayoutConfig::TOP_BAR_PLAYLIST_SHARE),
                                        minTransportW, innerW * 0.55f);
    const float playlistW = std::max(1.0f, innerW - transportW);
    g.transport = {gap, gap, transportW, topBarH};
    g.playlist = {gap + transportW + gap, gap, playlistW, topBarH};

    const float bodyY = topBarH + 2.0f * gap;
    const float bodyH = std::max(1.0f, H - bodyY - statusH - 2.0f * gap - hintSpace);

    if (hideBottomScope) {
        const float fullW = std::max(1.0f, W - 2.0f * gap);
        g.tracker = {gap, bodyY, fullW, bodyH};
        g.info = {0.0f, 0.0f, 0.0f, 0.0f};
        g.scope = {0.0f, 0.0f, 0.0f, 0.0f};
        g.status = {gap, H - statusH - gap - hintSpace, fullW, statusH};
        return g;
    }

    // Dolny pas: Info po lewej (szerokosc x1.5, wysokosc == dolny oscyloskop), Master Scope po prawej (wysokosc x0.5).
    const float classicScopeH = std::clamp(bodyH * 0.25f, lh * 5.0f, lh * 12.0f);
    const float bottomH = portrait
                              ? std::clamp(lh * 5.5f, std::max(lh * 3.5f, compactLh * 4.5f), std::min(H * 0.14f, lh * 7.5f))
                              : std::clamp(classicScopeH * CompactLayoutConfig::SCOPE_HEIGHT_SCALE,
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

// Geometria ukladu Piano Roll (UiLayout::PianoRoll): gorny pasek Transport+Playlista,
// w srodku pelnoszerokosciowe tory nut (z automatycznym podzialem na 2 polowy dla wielu kanalow),
// na dole pelnoszerokosciowy panel EQ / Scope.
[[nodiscard]] inline CompactWindowGeometry computePianoRollGeometry(float W, float H, float lh, float gap,
                                                                    float statusH, float hintSpace,
                                                                    bool hideBottomScope = false) noexcept
{
    CompactWindowGeometry g{};
    const bool portrait = H > W * 1.05f;
    const float compactLh = lh * CompactLayoutConfig::FONT_SCALE;
    const float minForLines = (compactLh + 4.0f) + 9.0f * (compactLh + 2.0f) + 6.0f;
    // Na telefonach (< 7") usuwamy dolna belke EQ/Scope, powiekszamy gorny panel i obnizamy nuty do dolu.
    // W trybie portretu (H > W, np. tablet pionowo) gorny i dolny pas sa kompaktowe przy krawedziach,
    // a cala ogromna srodkowa przestrzen idzie na Piano Roll.
    const float maxTopShare = hideBottomScope ? 0.42f : ((W > H * 1.85f) ? 0.34f : 0.28f);
    const float topBarH = hideBottomScope
                              ? std::clamp(std::max(H * 0.36f, lh * 10.5f), lh * 10.0f, H * maxTopShare)
                              : (portrait ? std::clamp(minForLines, lh * 9.5f, std::min(H * 0.20f, lh * 12.5f))
                                          : std::clamp(std::max(H * 0.22f, minForLines), lh * 9.5f, H * maxTopShare));
    const float innerW = std::max(1.0f, W - 3.0f * gap);
    const float minTransportW = std::min(innerW * 0.50f, lh * 26.0f);
    const float transportW = std::clamp(innerW * (1.0f - CompactLayoutConfig::TOP_BAR_PLAYLIST_SHARE),
                                        minTransportW, innerW * 0.55f);
    const float playlistW = std::max(1.0f, innerW - transportW);
    g.transport = {gap, gap, transportW, topBarH};
    g.playlist = {gap + transportW + gap, gap, playlistW, topBarH};

    const float bodyY = topBarH + 2.0f * gap;
    const float bodyH = std::max(1.0f, H - bodyY - statusH - 2.0f * gap - hintSpace);
    const float eqH = hideBottomScope
                          ? 0.0f
                          : (portrait ? std::clamp(lh * 5.2f, lh * 4.2f, std::min(H * 0.12f, lh * 6.8f))
                                      : std::clamp(H * 0.16f, lh * 4.5f, std::min(lh * 9.5f, bodyH * 0.32f)));
    const float trackerH = std::max(1.0f, bodyH - (hideBottomScope ? 0.0f : (eqH + gap)));
    const float fullW = std::max(1.0f, W - 2.0f * gap);

    g.tracker = {gap, bodyY, fullW, trackerH};
    g.info = {0.0f, 0.0f, 0.0f, 0.0f};
    g.scope = hideBottomScope ? PanelRect{0.0f, 0.0f, 0.0f, 0.0f} : PanelRect{gap, bodyY + trackerH + gap, fullW, eqH};
    g.status = {gap, H - statusH - gap - hintSpace, fullW, statusH};
    return g;
}

// Parametry podzialu torow Piano Roll na 1 lub 2 kolumny obok siebie (dla utworow wielokanalowych).
struct PianoRollGrid {
    int columns = 1;           // 1 = cala szerokosc, 2 = podzial okna na lewa i prawa polowe
    int leftCount = 0;         // liczba kanalow w lewej kolumnie
    int rightCount = 0;        // liczba kanalow w prawej kolumnie
    int rowsPerCol = 0;        // max(leftCount, rightCount)
    float colW = 0.0f;         // szerokosc pojedynczej kolumny
    float colGap = 0.0f;       // odstep miedzy kolumnami (gdy columns == 2)
    float cardW = 0.0f;        // szerokosc kolorowej karty kanalu po lewej stronie toru
    float laneH = 0.0f;        // wysokosc jednego toru
    float rowGap = 0.0f;       // odstep pionowy miedzy torami
    float totalContentH = 0.0f;
    bool scrollable = false;
};

[[nodiscard]] inline PianoRollGrid computePianoRollGrid(int channelCount, float areaW, float areaH, float dpi) noexcept
{
    PianoRollGrid gr{};
    if (channelCount <= 0 || areaW <= 1.0f || areaH <= 1.0f) return gr;
    const float safeDpi = std::max(0.5f, dpi);
    const float minSplitW = 540.0f * safeDpi;
    const float splitThresholdH = 54.0f * safeDpi;
    const float singleLaneEst = areaH / static_cast<float>(channelCount);

    gr.columns = (channelCount > 1 && areaW >= minSplitW && (channelCount > 8 || singleLaneEst < splitThresholdH)) ? 2 : 1;
    gr.leftCount = (gr.columns == 2) ? (channelCount + 1) / 2 : channelCount;
    gr.rightCount = channelCount - gr.leftCount;
    gr.rowsPerCol = gr.leftCount;
    gr.colGap = (gr.columns == 2) ? std::max(8.0f, 10.0f * safeDpi) : 0.0f;
    gr.colW = std::max(1.0f, (areaW - gr.colGap) / static_cast<float>(gr.columns));
    gr.rowGap = std::max(3.0f, 4.0f * safeDpi);
    const float minLaneH = 34.0f * safeDpi;
    const float fitLaneH = (areaH - gr.rowGap * static_cast<float>(std::max(0, gr.rowsPerCol - 1))) /
                           static_cast<float>(std::max(1, gr.rowsPerCol));
    gr.laneH = std::max(minLaneH, fitLaneH);
    gr.totalContentH = static_cast<float>(gr.rowsPerCol) * gr.laneH +
                       static_cast<float>(std::max(0, gr.rowsPerCol - 1)) * gr.rowGap;
    gr.scrollable = gr.totalContentH > areaH + 0.5f;
    gr.cardW = std::clamp(gr.colW * (gr.columns == 2 ? 0.24f : 0.16f), 84.0f * safeDpi, 165.0f * safeDpi);
    return gr;
}

} // namespace vgmplay::ui
