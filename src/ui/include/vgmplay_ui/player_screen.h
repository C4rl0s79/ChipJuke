// Glowny ekran odtwarzacza (E1/E1.5): transport, panel playlisty (jeden plik), GD3/info, panel
// kanalow w ukladzie FastTrackera 2 (pasek oscyloskopow kanalow NA GORZE, pod nim ZAWSZE wzorzec
// z kursorem odtwarzania w srodku, kolumny wyrownane z ramkami oscyloskopow) i oscyloskop ogolny
// L/R z VU mastera. Czyta PlayerView, steruje wylacznie przez PlayerActions; nie zna silnika ani
// watkow.
#pragma once

#include "vgmplay/input.hpp"
#include "vgmplay_ui/channel_scopes.h"
#include "vgmplay_ui/file_browser.h"
#include "vgmplay_ui/focus_grid.h"
#include "vgmplay_ui/nav_input.h"
#include "vgmplay_ui/pattern_view.h"
#include "vgmplay_ui/player_view.h"
#include "vgmplay_ui/scroll_layout.h"
#include "vgmplay_ui/strings.h"

#include <imgui.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace vgmplay::ui {

struct FrameInfo {
    float fps = 0.0f;     // zmierzone renderowane klatki/s
    bool idle = false;    // petla jest w trybie bezczynnosci
    bool phoneMode = false; // ekran < 7": brak dolnej belki EQ/Scope, wyzszy gorny panel, klikalny mini-wizualizer
};

// Wysokosc paska oscyloskopow kanalow nad wzorcem (F4 przechodzi Small -> Large -> Hidden).
// Hidden: brak paska i VU kanalow, silnik nie liczy strumieni kanalow.
enum class ScopeStrip { Small, Large, Hidden };

// Tryb dolnego panelu analizy sygnalu master.
enum class MasterScopeMode : std::uint8_t { Oscilloscope, VuMeter, Spectrum, SignalAnalyzer, RainbowEq };

class PlayerScreen {
public:
    // Wolac miedzy ImGui::NewFrame() a ImGui::Render(). Zuzywa nav.events().
    void frame(NavInput& nav, const PlayerView& view, PlayerActions& actions, const FrameInfo& info);

    // true => potrzebne ciagle klatki (odtwarzanie, ladowanie, przeciaganie suwaka).
    bool wantsAnimation(const PlayerView& view) const;

    // --- Playlista / okna (E2); akcesory glownie dla testow ---
    enum class DlgKind { None, NewList, RenameList, DeleteList, ClearList, SelectPlaylist, DeleteEntry, EntryMenu, FolderMenu, FolderTrackMenu, Report, NetworkConfirm, SetFoldersRoot, ZipInstall };
    DlgKind dialog() const { return dlg_.kind; }
    bool settingsOpen() const { return settingsOpen_; }
    void openSettings() { settingsOpen_ = true; setSel_ = 0; needDeviceRefresh_ = true; }
    // [E3] ekran przypisan (z Ustawien) i mapa fokusu (testy)
    bool bindingsOpen() const { return bindingsOpen_; }
    const std::vector<input::Binding>& bindingsEdit() const { return bind_; }
    int settingsSelection() const { return setSel_; }
    int focusRow(Panel p) const { return grid(p).row; }
    int focusCol(Panel p) const { return grid(p).col; }
    long long playlistSelection() const { return plSel_; }
    int playlistScroll() const { return plScroll_; }
    bool modalOpen() const { return dlg_.kind != DlgKind::None || settingsOpen_ || browser_.isOpen(); }
    // [E4] wbudowana przegladarka plikow (pad)
    bool browserOpen() const { return browser_.isOpen(); }
    const FileBrowser& browser() const { return browser_; }
    FileBrowser& browser() { return browser_; }


    bool diagnosticsVisible() const { return diag_; }
    void setDiagnosticsVisible(bool v) { diag_ = v; }
    void setTagsJapanese(bool jp) { gd3Jp_ = jp; }
    ScopeStrip scopeStrip() const { return strip_; }
    void setScopeStrip(ScopeStrip s) { strip_ = s; }
    MasterScopeMode masterScopeMode() const { return masterScopeMode_; }
    void setMasterScopeMode(MasterScopeMode m) { masterScopeMode_ = m; }
    // Wiersz wzorca pod kursorem odtwarzania w ostatniej narysowanej klatce (testy); -1 = brak wzorca.
    long long currentRow() const { return currentRow_; }
    // Liczba kolumn widocznych w ostatniej klatce (testy) i pierwsza widoczna.
    int visibleColumns() const { return visCols_; }
    int firstColumn() const { return firstChan_; }
    // [E4] poziome przewijanie kolumn kanalow: przesuniecie (px), kanal z fokusem, czy kanal jest w pelni widoczny.
    float columnScroll() const { return colScroll_; }
    int channelCursor() const { return chan_; }
    bool channelFullyVisible() const { return chanFullyVisible_; }
    float columnWidthPx() const { return colWidthPx_; }
    float infoScroll() const { return infoScrollPx_; }
    float infoContentHeight() const { return infoContentH_; }
    float infoViewHeight() const { return infoViewH_; }
    float trackerPanelWidth() const { return trackerW_; }
    float sidePanelWidth() const { return sideW_; }
    // Czy kursor mapy fokusu panelu stoi na elemencie narysowanym w ostatniej klatce (testy).
    bool focusRegistered(Panel p) const { return grid(p).has(grid(p).row, grid(p).col); }
    // Otwiera wbudowana przegladarke (pad); mysz i klawiatura uzywaja okien systemowych (openPicker).
    void openBrowser(BrowserMode mode, const PlayerView& view);

private:
    void cycleStrip()
    {
        strip_ = strip_ == ScopeStrip::Small ? ScopeStrip::Large
                 : strip_ == ScopeStrip::Large ? ScopeStrip::Hidden : ScopeStrip::Small;
    }
    FocusGrid& grid(Panel p) { return p == Panel::Transport ? tGrid_ : p == Panel::Playlist ? pGrid_ : kGrid_; }
    const FocusGrid& grid(Panel p) const { return p == Panel::Transport ? tGrid_ : p == Panel::Playlist ? pGrid_ : kGrid_; }
    // Element (row,col) panelu jest zaznaczony padem/klawiatura: true => rysuj pierscien.
    [[nodiscard]] bool ringAt(const FocusGrid& g, bool panelFocused, int r, int c) const
    {
        return panelFocused && !modalOpen() && g.at(r, c);
    }
    // Zaznaczony element zostal "kliknięty" klawiszem Confirm w tej klatce.
    [[nodiscard]] bool activatedAt(const FocusGrid& g, bool panelFocused, int r, int c) const
    {
        return activate_ && ringAt(g, panelFocused, r, c);
    }
    struct Hint {
        Action action;                 // akcja, ktorej przycisk pada pokazujemy
        Str label;
        bool dpad = false;             // Up/Down/Left/Right: pokaz "D-pad", gdy przypisany
        Action also = Action::None;    // druga akcja pary (np. LB/RB)
    };
    void drawHints(NavInput& nav, const PlayerView& view, float x, float y, float w, float h);
    void drawHintRow(ImDrawList* dl, const std::vector<Hint>& hints, const std::string& note, const ImVec4& noteColor,
                     float x, float y, float w, float h);
    [[nodiscard]] std::vector<Hint> browserHints() const;
    // [E4] przegladarka plikow (file_browser_screen.cpp)
    void openPicker(BrowserMode mode, const PlayerView& view, PlayerActions& actions, bool viaPad);
    void applyBrowser(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void drawBrowser(NavInput& nav, const PlayerView& view, PlayerActions& actions, float W, float H);
    void finishBrowser(const BrowserOutcome& out, const PlayerView& view, PlayerActions& actions);
    void drawBindings(NavInput& nav, const PlayerView& view, PlayerActions& actions, float W, float H);
    void applyBindings(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void applyTransport(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void applyToolbar(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void commitBindings(const PlayerView& view, PlayerActions& actions);
    void pollCapture(NavInput& nav, const PlayerView& view, PlayerActions& actions);
    void openBindings(const PlayerView& view);
    void cycleStrip(const PlayerView& view, PlayerActions& actions);   // + zapis ustawienia ui.scopeBar

    void apply(const NavEvent& ev, Panel focus, const PlayerView& view, PlayerActions& actions);
    void drawTransport(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                       float w, float h);
    void drawPlaylist(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                      float w, float h);
    void applyPlaylist(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void applyModal(const NavEvent& ev, const PlayerView& view, PlayerActions& actions);
    void drawModal(NavInput& nav, const PlayerView& view, PlayerActions& actions, float W, float H);
    void drawSettings(const PlayerView& view, PlayerActions& actions, float W, float H);
    void drawDialog(const PlayerView& view, PlayerActions& actions, float W, float H);
    void changeSetting(int row, int dir, const PlayerView& view, PlayerActions& actions);
    // Confirm / klik w wierszu ustawien: jak changeSetting, ale wiersz "Sciezki sieciowe" przy WLACZANIU
    // otwiera dialog potwierdzenia (wylaczanie bez potwierdzenia). Left/Right/kolko nigdy nie wlacza.
    void activateSetting(int row, int dir, const PlayerView& view, PlayerActions& actions);
    void openDialog(DlgKind k, std::size_t index = 0, std::string text = {}, std::optional<ImVec2> anchor = std::nullopt);
    void closeDialog();
    void confirmDialog(const PlayerView& view, PlayerActions& actions);
    [[nodiscard]] bool jp(const PlayerView& v) const
    {
        return v.settings ? v.settings->ui.gd3Language == format::Gd3Language::Jp : gd3Jp_;
    }
    void toggleLanguage(const PlayerView& view, PlayerActions& actions);
    void toggleGd3(const PlayerView& view, PlayerActions& actions);
    void drawInfo(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h);
    void drawQuickFolders(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h);
    void loadQuickFolders(const std::filesystem::path& dir, const PlayerView& view);
    void requestFolderTracks(const std::filesystem::path& dir, const PlayerView& view);
    void pollFolderTracks();
    void drawFolderTracks(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h);
    void drawTracker(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                     float w, float h);
    void drawPianoRoll(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                       float w, float h);
    void drawChannelToolbar(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                            float w, float h, bool focused);
    void updateMeters(const PlayerView& view, float dtSeconds);
    void drawScope(const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h);
    void drawStatus(const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h);
    void drawDiagnostics(const PlayerView& view, const FrameInfo& info, float x, float y, float w);

    struct Dialog {
        DlgKind kind = DlgKind::None;
        int sel = 0;
        std::size_t index = 0;
        std::string text;
        bool focusText = false;
        int age = 0;
        std::optional<ImVec2> anchor;   // pozycja kursora dla menu kontekstowego (nullopt = wysrodkowane)
    };
    Dialog dlg_;
    FocusGrid tGrid_{1, 0}, pGrid_{2, 0}, kGrid_{1, 0};
    bool activate_ = false;
    FileBrowser browser_;
    bool navActivated_ = false;      // aktywacja z mapy fokusu (nie myszka) w tej klatce przez btn()
    bool needDeviceRefresh_ = false;
    bool bindingsOpen_ = false;
    std::vector<input::Binding> bind_;
    int bindRow_ = 0, bindCol_ = 0, bindScroll_ = 0;
    bool bindCapturing_ = false;
    struct PendingBind { input::Action action; input::BindingSource src; input::Action with; };
    std::optional<PendingBind> bindPending_;
    std::string bindMsg_;
    int bindMsgFrames_ = 0;
    NavInput* nav_ = nullptr;
    std::vector<input::Binding> effBind_ = input::defaultBindings();   // do podpowiedzi pada
    std::vector<input::Binding> lastBind_;
    std::uint32_t lastRepeatDelay_ = 0, lastRepeatRate_ = 0;
    bool bindSynced_ = false;
    bool settingsOpen_ = false;
    int setSel_ = 0;
    int setTab_ = 0;      // 0 = Wszystkie, 1 = Audio, 2 = Wyglad, 3 = Biblioteka, 4 = Rdzenie
    int setScroll_ = 0;
    std::uint64_t seenNotice_ = 0;
    long long plSel_ = 0;
    long long plLastSel_ = -1;
    long long plLastCursor_ = -2;
    std::size_t plLastList_ = static_cast<std::size_t>(-1);
    int plScroll_ = 0;
    float plScrollTarget_ = 0.0f;
    float plScrollSmooth_ = 0.0f;
    bool plScrollInit_ = false;
    int plVisible_ = 1;
    int dragFrom_ = -1;
    bool dragging_ = false;
    ImVec2 dragStart_;

    bool gd3Jp_ = false;
    bool diag_ = false;
    bool seekDrag_ = false;
    double seekFraction_ = 0.0;
    bool volumeDrag_ = false;
    static constexpr int kSeekHoldFrames = 12; // klatki ciaglego rysowania po seeku (czekamy na silnik)
    int seekHold_ = 0;
    int chan_ = 0;
    int firstChan_ = 0;
    int visCols_ = 0;
    long long currentRow_ = -1;
    float infoViewH_ = 100.0f, infoContentH_ = 0.0f, infoStep_ = 18.0f;
    float lastViewW_ = 0.0f;
    float trackerW_ = 0.0f, sideW_ = 0.0f;
    float infoScrollPx_ = 0.0f;                // [E4] przewijanie Info w pikselach (wiersze zawijane)
    float colScroll_ = 0.0f;                   // [E4] wspolne poziome przesuniecie kolumn kanalow (px)
    float pianoScrollPx_ = 0.0f;               // pionowe przewijanie torow Piano Roll dla utworow wielokanalowych
    struct PitchRange { std::int16_t minNote = 48; std::int16_t maxNote = 72; };
    const chipstate::Pattern* pianoRangePat_ = nullptr;
    std::vector<PitchRange> pianoRanges_;      // staly zakres wysokosci nut per kolumna wzorca (brak skakania gora-dol)
    int lastRevealChan_ = -1;
    bool chanFullyVisible_ = true;
    float colWidthPx_ = 0.0f;
    bool colDrag_ = false;
    float colDragGrab_ = 0.0f;
    std::vector<float> scopeL_, scopeR_;
    ScopeStrip strip_ = ScopeStrip::Small;
    MasterScopeMode masterScopeMode_ = MasterScopeMode::Oscilloscope;
    static constexpr int kSpectrumBands = 32;
    float specLevel_[kSpectrumBands] = {};
    float specPeak_[kSpectrumBands] = {};
    float specPeakAge_[kSpectrumBands] = {};
    static constexpr int kMiniSpecBands = 24;
    float miniSpecLevel_[kMiniSpecBands] = {};
    float miniSpecPeak_[kMiniSpecBands] = {};
    float miniSpecPeakAge_[kMiniSpecBands] = {};
    VuBank vu_;
    std::vector<float> vuTargets_, wave_;
    std::vector<ScopeAutoGain> autoGain_;      // per kanal; zerowane przy nowym utworze
    const void* gainTrack_ = nullptr;
    std::vector<int> columnMap_;               // kanal globalny -> kolumna wzorca (-1 = n/a)
    std::vector<ImVec2> wavePts_;

    enum class QuickItemKind : std::uint8_t { Drive, Folder, M3u, Mo3, Zip };
    struct QuickFolderItem {
        std::string label;
        std::filesystem::path path;
        QuickItemKind kind = QuickItemKind::Folder;
        bool hasSubdirs = false;
        bool hasMusic = false;
    };
    std::filesystem::path quickDir_;
    std::filesystem::path quickLoadedDir_;
    std::string lastQuickFoldersRoot_;
    bool quickDirInit_ = false;
    std::vector<QuickFolderItem> quickItems_;
    int quickScroll_ = 0;
    float quickScrollTarget_ = 0.0f;
    float quickScrollSmooth_ = 0.0f;

    // Przegladarka utworow wybranego katalogu (asynchroniczne listowanie przez DirectoryLister).
    DirectoryLister folderTracksLister_;
    std::filesystem::path selectedFolderDir_;
    std::vector<BrowserEntry> folderTrackEntries_;
    std::vector<FolderTrackRef> folderDisplayTracks_;
    bool folderTracksLoading_ = false;
    bool folderTracksNeedMeta_ = false;
    long long folderTrackSel_ = 0;
    int folderTrackScroll_ = 0;
    float folderTrackScrollTarget_ = 0.0f;
    float folderTrackScrollSmooth_ = 0.0f;
    std::filesystem::path ctxPath_;
    std::uint16_t ctxSubtrack_ = 0;
    bool ctxExplicitSubtrack_ = false;
    bool classicShowFolders_ = false;
    bool plFilterOpen_ = false;
    bool plFilterFocus_ = false;
    char plFilterBuf_[128] = {};
    [[nodiscard]] float panelFontTransport(const PlayerView& v) const noexcept
    {
        if (!v.settings) return 0.0f;
        return portraitMode_ ? v.settings->ui.fontScaleTransportPortrait : v.settings->ui.fontScaleTransport;
    }
    [[nodiscard]] float panelFontPlaylist(const PlayerView& v) const noexcept
    {
        if (!v.settings) return 0.0f;
        return portraitMode_ ? v.settings->ui.fontScalePlaylistPortrait : v.settings->ui.fontScalePlaylist;
    }
    [[nodiscard]] float panelFontTracker(const PlayerView& v) const noexcept
    {
        if (!v.settings) return 0.0f;
        return portraitMode_ ? v.settings->ui.fontScaleTrackerPortrait : v.settings->ui.fontScaleTracker;
    }
    [[nodiscard]] float panelFontInfo(const PlayerView& v) const noexcept
    {
        if (!v.settings) return 0.0f;
        return portraitMode_ ? v.settings->ui.fontScaleInfoPortrait : v.settings->ui.fontScaleInfo;
    }

    std::uint64_t lastZipSerial_ = 0;
    std::uint64_t lastZipInstalledSerial_ = 0;
    bool phoneMode_ = false;
    bool portraitMode_ = false;
    int phoneVisMode_ = 0; // 0 = Wektoroskop, 1 = Widmo, 2 = EQ LED
    int pianoHoldChan_ = -1;
    bool pianoHoldFired_ = false;
    float setWheelAccum_ = 0.0f;
    float brwWheelAccum_ = 0.0f;
};

} // namespace vgmplay::ui
