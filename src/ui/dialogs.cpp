// Okna modalne: ustawienia (F10), pytania o potwierdzenie, nazwy playlist, menu wpisu, raporty.
// Nawigacja: NavInput (Gora/Dol/Lewo/Prawo/Accept/Back) - to samo na klawiaturze i padzie; mysz
// dodatkowo. Zmiany ustawien tylko przez PlayerActions::applySettings.
#include "vgmplay_ui/player_screen.h"

#include "screen_util.h"
#include "vgmplay_ui/format.h"
#include "vgmplay_ui/pattern_view.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay_ui/theme.h"

#include <imgui.h>

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace vgmplay::ui {
using namespace detail;

namespace {

constexpr int kSettingsRows = 33;   // 0..17 podstawowe, 18 YM2151, 19..20 LPF/HPF, 21..32 pozostale rdzenie
constexpr int kSettingsTabs = 5;    // 0 = Wszystkie, 1 = Audio, 2 = Wyglad, 3 = Biblioteka, 4 = Rdzenie

// Przypisanie wiersza ustawien do zakladki (1=Audio, 2=Wyglad, 3=Biblioteka, 4=Rdzenie).
int settingsRowTab(int row)
{
    switch (row) {
    case 0: case 1: case 2: case 3: case 4: case 19: case 20: return 1; // Audio i odtwarzanie
    case 5: case 6: case 7: case 9: case 11: case 12: case 13: case 14: case 15: return 2; // Wyglad
    case 8: case 10: case 16: case 17: return 3; // Biblioteka i sterowanie
    case 18:
    default:
        return (row == 18 || row >= 21) ? 4 : 1; // Rdzenie emulacji
    }
}

std::vector<int> settingsRowsForTab(int tab)
{
    std::vector<int> out;
    out.reserve(kSettingsRows);
    for (int i = 0; i < kSettingsRows; ++i)
        if (tab == 0 || settingsRowTab(i) == tab) out.push_back(i);
    return out;
}
constexpr std::uint32_t kFccNuked = 0x4E554B45u; // 'NUKE'
constexpr std::uint32_t kFccMame  = 0x4D414D45u; // 'MAME'
constexpr std::uint32_t kFccNsfp  = 0x4E534650u; // 'NSFP'
constexpr std::uint32_t kFccGpgx  = 0x47504758u; // 'GPGX'
constexpr std::uint32_t kFccGens  = 0x47454E53u; // 'GENS'
constexpr std::uint32_t kFccEmu   = 0x454D5500u; // 'EMU\0'
constexpr std::uint32_t kFccSboy  = 0x53424F59u; // 'SBOY'
constexpr std::uint32_t kFccMaxm  = 0x4D41584Du; // 'MAXM'
constexpr std::uint32_t kFccCtr   = 0x43545200u; // 'CTR\0'
constexpr std::uint32_t kFccVbel  = 0x5642454Cu; // 'VBEL'

struct CoreOpt {
    std::uint32_t id;
    const char* name;
};

struct CoreRowDef {
    int row;
    Str label;
    ChipType type;
    std::uint8_t count;
    CoreOpt opts[3]; // opts[0] = domyslny rdzen wg chip_map.cpp
};

constexpr CoreRowDef kCoreRows[] = {
    {18, Str::SetYm2151Core,  ChipType::YM2151,     2, {{kFccNuked, "Nuked OPM"}, {kFccMame, "MAME"}, {}}},
    {21, Str::SetNesApuCore,  ChipType::NesApu,     2, {{kFccMame, "MAME"}, {kFccNsfp, "NSFPlay"}, {}}},
    {22, Str::SetYm2612Core,  ChipType::YM2612,     3, {{kFccGpgx, "GPGX"}, {kFccNuked, "Nuked OPN2"}, {kFccGens, "Gens"}}},
    {23, Str::SetYm3812Core,  ChipType::YM3812,     2, {{kFccMame, "MAME"}, {kFccNuked, "Nuked OPL3"}, {}}},
    {24, Str::SetYmf262Core,  ChipType::YMF262,     2, {{kFccMame, "MAME"}, {kFccNuked, "Nuked OPL3"}, {}}},
    {25, Str::SetYm2413Core,  ChipType::YM2413,     3, {{kFccEmu, "EMU2413"}, {kFccMame, "MAME"}, {kFccNuked, "Nuked OPLL"}}},
    {26, Str::SetGbDmgCore,   ChipType::GameBoyDMG, 2, {{kFccSboy, "SameBoy"}, {kFccMame, "MAME"}, {}}},
    {27, Str::SetSn76496Core, ChipType::SN76496,    2, {{kFccMame, "MAME"}, {kFccMaxm, "Maxim"}, {}}},
    {28, Str::SetAy8910Core,  ChipType::AY8910,     2, {{kFccEmu, "EMU2149"}, {kFccMame, "MAME"}, {}}},
    {29, Str::SetQsoundCore,  ChipType::QSound,     2, {{kFccMame, "MAME"}, {kFccCtr, "superctr"}, {}}},
    {30, Str::SetSaa1099Core, ChipType::SAA1099,    2, {{kFccMame, "MAME"}, {kFccVbel, "Valley Bell"}, {}}},
    {31, Str::SetRf5c68Core,  ChipType::RF5C68,     2, {{kFccMame, "MAME"}, {kFccGens, "Gens"}, {}}},
    {32, Str::SetRf5c164Core, ChipType::RF5C164,    2, {{kFccMame, "MAME"}, {kFccGens, "Gens"}, {}}},
};

const CoreRowDef* coreDefForRow(int row) noexcept
{
    for (const CoreRowDef& d : kCoreRows)
        if (d.row == row) return &d;
    return nullptr;
}

std::uint8_t activeCoreIndex(const CoreRowDef& def, const std::vector<CoreChoice>& cores) noexcept
{
    std::uint32_t cur = def.opts[0].id;
    for (const CoreChoice& c : cores) {
        if (c.type == def.type && c.instance == 0) {
            cur = c.coreId;
            break;
        }
    }
    for (std::uint8_t i = 0; i < def.count; ++i)
        if (def.opts[i].id == cur) return i;
    return 0;
}

void cycleChipCore(std::vector<CoreChoice>& cores, const CoreRowDef& def, int dir)
{
    const int cur = static_cast<int>(activeCoreIndex(def, cores));
    const int n = static_cast<int>(def.count);
    const int next = ((cur + (dir < 0 ? -1 : 1)) % n + n) % n;
    const std::uint32_t nextId = def.opts[next].id;
    cores.erase(std::remove_if(cores.begin(), cores.end(),
                               [&](const CoreChoice& c) { return c.type == def.type; }),
                cores.end());
    if (nextId != def.opts[0].id) {
        cores.push_back(CoreChoice{def.type, 0, nextId});
        cores.push_back(CoreChoice{def.type, 1, nextId});
    }
}

#if defined(__ANDROID__)
void androidStartSelfUpdate()
{
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return;
    if (jclass cls = env->GetObjectClass(activity)) {
        if (jmethodID mid = env->GetMethodID(cls, "startSelfUpdate", "()V"))
            env->CallVoidMethod(activity, mid);
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

bool androidUpdateBusy()
{
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return false;
    bool busy = false;
    if (jclass cls = env->GetObjectClass(activity)) {
        if (jmethodID mid = env->GetMethodID(cls, "isUpdateBusy", "()Z"))
            busy = env->CallBooleanMethod(activity, mid) != JNI_FALSE;
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return busy;
}

std::string androidUpdateStatus()
{
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return {};
    std::string out;
    if (jclass cls = env->GetObjectClass(activity)) {
        if (jmethodID mid = env->GetMethodID(cls, "getUpdateStatus", "()Ljava/lang/String;")) {
            if (auto jstr = static_cast<jstring>(env->CallObjectMethod(activity, mid))) {
                if (const char* utf = env->GetStringUTFChars(jstr, nullptr)) {
                    out.assign(utf);
                    env->ReleaseStringUTFChars(jstr, utf);
                }
                env->DeleteLocalRef(jstr);
            }
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return out;
}
#endif

float stepPanelFontScale(float cur, int dir)
{
    // 0.0 (Auto) <-> 0.50 .. 2.00 co 0.05 (5%).
    if (cur <= 0.0f) return dir > 0 ? 0.50f : 2.00f;
    const int pct = static_cast<int>(std::lround(cur * 100.0f)) + dir * 5;
    if (pct < 50 || pct > 200) return 0.0f; // powrot do Auto
    return static_cast<float>(pct) / 100.0f;
}

std::string formatPanelFontScale(float v)
{
    if (v <= 0.0f) return tr(Str::SetAuto);
    char b[32];
    std::snprintf(b, sizeof b, "%d%%", static_cast<int>(std::lround(v * 100.0f)));
    return b;
}

std::string fmt1(const char* f, const char* a)
{
    char b[512];
    std::snprintf(b, sizeof b, f, a);
    return b;
}

bool entryIsCloud(const PlayerView& view, std::size_t index)
{
    if (!view.playlists || view.playlists->playlistCount() == 0 || !view.meta) return false;
    const auto& l = view.playlists->playlist(view.playlists->activeIndex());
    if (index >= l.entries.size()) return false;
    const TrackDisplay* d = view.meta->find(l.entries[index].path);
    return d && d->cloud;
}

} // namespace

void PlayerScreen::openDialog(DlgKind k, std::size_t index, std::string text, std::optional<ImVec2> anchor)
{
    dlg_ = Dialog{};
    dlg_.kind = k;
    dlg_.index = index;
    dlg_.text = std::move(text);
    dlg_.focusText = k == DlgKind::NewList || k == DlgKind::RenameList || k == DlgKind::SetFoldersRoot;
    dlg_.sel = 0;   // wszystkie dialogi potwierdzenia (Delete/Clear/Network): bezpiecznie domyslnie "Nie"
    dlg_.anchor = anchor;
}

void PlayerScreen::closeDialog() { dlg_ = Dialog{}; }

void PlayerScreen::confirmDialog(const PlayerView& view, PlayerActions& actions)
{
    const Dialog d = dlg_;
    closeDialog();
    switch (d.kind) {
    case DlgKind::NewList: actions.createPlaylist(d.text); break;
    case DlgKind::RenameList: actions.renamePlaylist(d.index, d.text); break;
    case DlgKind::DeleteList: actions.deletePlaylist(d.index); break;
    case DlgKind::ClearList: actions.clearPlaylist(); break;
    case DlgKind::SelectPlaylist:
        if (view.playlists && d.sel >= 0 && static_cast<std::size_t>(d.sel) < view.playlists->playlistCount())
            actions.selectPlaylist(static_cast<std::size_t>(d.sel));
        break;
    case DlgKind::DeleteEntry: actions.removeEntry(d.index); break;
    case DlgKind::Report: actions.dismissNotice(); break;
    case DlgKind::NetworkConfirm:
        if (view.settings) {   // [E3-sec] jedyna droga WLACZENIA: jawne potwierdzenie
            settings::Settings s = *view.settings;
            s.library.allowNetworkPaths = true;
            actions.applySettings(s);
        }
        break;
    case DlgKind::EntryMenu: {
        const bool cloud = entryIsCloud(view, d.index);
        const playlist::Entry* ent = nullptr;
        if (view.playlists && view.playlists->playlistCount() > 0) {
            const auto& pl = view.playlists->playlist(view.playlists->activeIndex());
            if (d.index < pl.entries.size()) ent = &pl.entries[d.index];
        }
        switch (d.sel) {
        case 0: actions.playEntry(d.index); break;
        case 1: actions.removeEntry(d.index); break;
        case 2:
            if (d.index > 0) { actions.moveEntry(d.index, d.index - 1); plSel_ = static_cast<long long>(d.index) - 1; }
            break;
        case 3: {
            const std::size_t cnt = view.playlists && view.playlists->playlistCount()
                                        ? view.playlists->playlist(view.playlists->activeIndex()).entries.size() : 0;
            if (d.index + 1 < cnt) { actions.moveEntry(d.index, d.index + 1); plSel_ = static_cast<long long>(d.index) + 1; }
            break;
        }
        case 4:
            if (ent) actions.addTrackAsNewPlaylist(ent->path, ent->subtrack, !ent->expandable);
            break;
        case 5:
            if (ent) actions.requestExportTrackWav(ent->path, ent->subtrack, !ent->expandable);
            break;
        case 6:
            if (ent) actions.requestExportTrackMidi(ent->path, ent->subtrack, !ent->expandable);
            break;
        case 7:
            if (cloud) actions.downloadEntry(d.index);
            break;
        default: break;
        }
        break;
    }
    case DlgKind::FolderMenu:
        switch (d.sel) {
        case 0:
            if (!ctxPath_.empty()) {
                loadQuickFolders(ctxPath_, view);
                requestFolderTracks(ctxPath_, view);
            }
            break;
        case 1:
            if (!ctxPath_.empty()) actions.addPaths({ctxPath_});
            break;
        case 2:
            if (!ctxPath_.empty()) actions.addFolderAsNewPlaylist(ctxPath_);
            break;
        case 3:
            if (!ctxPath_.empty()) actions.requestExportFolderWav(ctxPath_);
            break;
        case 4:
            if (!ctxPath_.empty()) actions.requestExportFolderMidi(ctxPath_);
            break;
        default: break;
        }
        break;
    case DlgKind::FolderTrackMenu:
        switch (d.sel) {
        case 0:
            if (d.index < folderDisplayTracks_.size())
                actions.playFolderTrack(folderDisplayTracks_, d.index);
            break;
        case 1:
            if (!ctxPath_.empty()) actions.addSingleTrackToPlaylist(ctxPath_, ctxSubtrack_, ctxExplicitSubtrack_);
            break;
        case 2:
            if (!ctxPath_.empty()) actions.addTrackAsNewPlaylist(ctxPath_, ctxSubtrack_, ctxExplicitSubtrack_);
            break;
        case 3:
            if (!ctxPath_.empty()) actions.requestExportTrackWav(ctxPath_, ctxSubtrack_, ctxExplicitSubtrack_);
            break;
        case 4:
            if (!ctxPath_.empty()) actions.requestExportTrackMidi(ctxPath_, ctxSubtrack_, ctxExplicitSubtrack_);
            break;
        case 5:
            if (ctxExplicitSubtrack_ && !ctxPath_.empty()) actions.addPaths({ctxPath_});
            break;
        default: break;
        }
        break;
    case DlgKind::SetFoldersRoot:
        if (view.settings) {
            settings::Settings s = *view.settings;
            s.library.quickFoldersRoot = d.text;
            actions.applySettings(s);
            quickDirInit_ = false;
        }
        break;
    case DlgKind::ZipInstall:
        actions.confirmZipInstall();
        break;
    case DlgKind::None: break;
    }
}

void PlayerScreen::changeSetting(int row, int dir, const PlayerView& view, PlayerActions& actions)
{
    if (!view.settings || dir == 0) return;
    settings::Settings s = *view.settings;
    switch (row) {
    case 0: {   // urzadzenie audio: domyslne + lista z ostatniego odswiezenia
        std::vector<const std::string*> ids;
        static const std::string kDefault;
        ids.push_back(&kDefault);
        for (const AudioDeviceItem& d : view.audioDevices) ids.push_back(&d.id);
        const int n = static_cast<int>(ids.size());
        int cur = -1;
        for (int i = 0; i < n; ++i)
            if (*ids[static_cast<std::size_t>(i)] == s.audio.device) cur = i;
        const int next = cur >= 0 ? (cur + dir + n) % n : (dir > 0 ? 0 : n - 1);
        s.audio.device = *ids[static_cast<std::size_t>(next)];
        break;
    }
    case 1: s.playback.loopCount = static_cast<std::uint32_t>(
                std::clamp<long long>(static_cast<long long>(s.playback.loopCount) + dir, 0, 99)); break;
    case 2: s.playback.fadeMs = static_cast<std::uint32_t>(
                std::clamp<long long>(static_cast<long long>(s.playback.fadeMs) + 250LL * dir, 0, 30000)); break;
    case 3: s.playback.nonLoopEnd = s.playback.nonLoopEnd == NonLoopEnd::Stop ? NonLoopEnd::FadeOut : NonLoopEnd::Stop; break;
    case 4: s.playback.volume = std::clamp(s.playback.volume + 0.05f * static_cast<float>(dir), 0.0f, 1.0f); break;
    case 5: s.ui.language = s.ui.language == i18n::Language::Pl ? i18n::Language::En : i18n::Language::Pl; break;
    case 6: s.ui.gd3Language = s.ui.gd3Language == format::Gd3Language::Jp ? format::Gd3Language::En : format::Gd3Language::Jp; break;
    case 7: s.ui.rowTicks = stepRowTicks(nearestRowTicks(s.ui.rowTicks), -dir); break;   // Prawo = dluzszy wiersz
    case 8:   // [E3-sec] strzalki tylko WYLACZAJA; wlaczanie wylacznie przez activateSetting (dialog potwierdzenia)
        if (!s.library.allowNetworkPaths) return;
        s.library.allowNetworkPaths = false;
        break;
    case 9: s.ui.showButtonHints = !s.ui.showButtonHints; break;
    case 11: {
        const int cur = static_cast<int>(s.ui.layout);
        s.ui.layout = static_cast<settings::UiLayout>((cur + dir + 3) % 3);
        if (s.ui.layout == settings::UiLayout::PianoRoll)
            s.ui.masterScopeView = settings::MasterScopeView::RainbowEq;
        break;
    }
    case 12:
        if (portraitMode_) s.ui.fontScaleTransportPortrait = stepPanelFontScale(s.ui.fontScaleTransportPortrait, dir);
        else s.ui.fontScaleTransport = stepPanelFontScale(s.ui.fontScaleTransport, dir);
        break;
    case 13:
        if (portraitMode_) s.ui.fontScalePlaylistPortrait = stepPanelFontScale(s.ui.fontScalePlaylistPortrait, dir);
        else s.ui.fontScalePlaylist = stepPanelFontScale(s.ui.fontScalePlaylist, dir);
        break;
    case 14:
        if (portraitMode_) s.ui.fontScaleTrackerPortrait = stepPanelFontScale(s.ui.fontScaleTrackerPortrait, dir);
        else s.ui.fontScaleTracker = stepPanelFontScale(s.ui.fontScaleTracker, dir);
        break;
    case 15:
        if (portraitMode_) s.ui.fontScaleInfoPortrait = stepPanelFontScale(s.ui.fontScaleInfoPortrait, dir);
        else s.ui.fontScaleInfo = stepPanelFontScale(s.ui.fontScaleInfo, dir);
        break;
    case 17:
        s.library.folderClickMode = s.library.folderClickMode == settings::FolderClickMode::ReplaceActive
                                        ? settings::FolderClickMode::SeparatePlaylists
                                        : settings::FolderClickMode::ReplaceActive;
        break;
    case 19: {
        const int cur = static_cast<int>(s.playback.lpfMode);
        s.playback.lpfMode = static_cast<LpfMode>((cur + dir + 3) % 3);
        break;
    }
    case 20:
        s.playback.hpfFilter = !s.playback.hpfFilter;
        break;
    default:
        if (const CoreRowDef* cd = coreDefForRow(row)) {
            cycleChipCore(s.playback.cores, *cd, dir);
            break;
        }
        return;
    }
    actions.applySettings(s);
}

void PlayerScreen::activateSetting(int row, int dir, const PlayerView& view, PlayerActions& actions)
{
    if (row == 8 && view.settings && !view.settings->library.allowNetworkPaths) {
        openDialog(DlgKind::NetworkConfirm);
        return;
    }
    changeSetting(row, dir, view, actions);
}

void PlayerScreen::applyModal(const NavEvent& ev, const PlayerView& view, PlayerActions& actions)
{
    if (bindingsOpen_) { applyBindings(ev, view, actions); return; }
    if (dlg_.kind == DlgKind::None && browser_.isOpen()) { applyBrowser(ev, view, actions); return; }   // [E4]
    if (settingsOpen_ && dlg_.kind != DlgKind::NetworkConfirm && dlg_.kind != DlgKind::SetFoldersRoot) {
        const std::vector<int> visRows = settingsRowsForTab(setTab_);
        auto posInVis = [&]() -> int {
            for (int i = 0; i < static_cast<int>(visRows.size()); ++i)
                if (visRows[static_cast<std::size_t>(i)] == setSel_) return i;
            return 0;
        };
        switch (ev.action) {
        case Action::Back:
        case Action::ToggleSettings:
            if (!ev.repeat) settingsOpen_ = false;
            break;
        case Action::PrevTab:
        case Action::NextTab:
            if (!ev.repeat) {
                setTab_ = (setTab_ + (ev.action == Action::NextTab ? 1 : kSettingsTabs - 1)) % kSettingsTabs;
                const auto nextVis = settingsRowsForTab(setTab_);
                if (!nextVis.empty()) setSel_ = nextVis.front();
                setScroll_ = 0;
            }
            break;
        case Action::Up:
            if (!visRows.empty()) {
                const int p = std::max(0, posInVis() - 1);
                setSel_ = visRows[static_cast<std::size_t>(p)];
            }
            break;
        case Action::Down:
            if (!visRows.empty()) {
                const int p = std::min(static_cast<int>(visRows.size()) - 1, posInVis() + 1);
                setSel_ = visRows[static_cast<std::size_t>(p)];
            }
            break;
        case Action::Left: changeSetting(setSel_, -1, view, actions); break;
        case Action::Right: changeSetting(setSel_, +1, view, actions); break;
        case Action::Confirm:
            if (ev.repeat) break;
            if (setSel_ == 0) { actions.refreshAudioDevices(); break; }   // odswiezenie listy urzadzen
            if (setSel_ == 10) { openBindings(view); break; }
            if (setSel_ == 16) {
                openPicker(BrowserMode::SelectFoldersRoot, view, actions, nav_ && nav_->lastInputWasPad());
                break;
            }
            activateSetting(setSel_, +1, view, actions);
            break;
        case Action::PlayPause: if (!ev.repeat) actions.togglePlay(); break;
        default: break;
        }
        return;
    }
    if (ev.repeat && ev.action != Action::Up && ev.action != Action::Down) return;
    switch (ev.action) {
    case Action::Back:
        if (dlg_.kind == DlgKind::Report && !(view.notice && view.notice->needsAck)) actions.dismissNotice();
        if (dlg_.kind == DlgKind::ZipInstall) actions.cancelZipInstall();
        closeDialog();   // potwierdzenie (needsAck) wymaga Accept
        break;
    case Action::Confirm:
        if ((dlg_.kind == DlgKind::DeleteList || dlg_.kind == DlgKind::ClearList || dlg_.kind == DlgKind::DeleteEntry ||
             dlg_.kind == DlgKind::NetworkConfirm || dlg_.kind == DlgKind::ZipInstall) &&
            dlg_.sel == 0) {
            if (dlg_.kind == DlgKind::ZipInstall) actions.cancelZipInstall();
            closeDialog();   // "Nie" / "Anuluj"
        } else confirmDialog(view, actions);
        break;
    case Action::Left:
    case Action::Right:
        if (dlg_.kind == DlgKind::DeleteList || dlg_.kind == DlgKind::ClearList || dlg_.kind == DlgKind::DeleteEntry ||
            dlg_.kind == DlgKind::NetworkConfirm || dlg_.kind == DlgKind::ZipInstall)
            dlg_.sel = ev.action == Action::Left ? 0 : 1;
        break;
    case Action::Up:
        if (dlg_.kind == DlgKind::EntryMenu || dlg_.kind == DlgKind::SelectPlaylist ||
            dlg_.kind == DlgKind::FolderMenu || dlg_.kind == DlgKind::FolderTrackMenu)
            dlg_.sel = std::max(0, dlg_.sel - 1);
        break;
    case Action::Down:
        if (dlg_.kind == DlgKind::EntryMenu) {
            const int maxIdx = entryIsCloud(view, dlg_.index) ? 5 : 4;
            dlg_.sel = std::min(maxIdx, dlg_.sel + 1);
        } else if (dlg_.kind == DlgKind::FolderMenu) {
            dlg_.sel = std::min(3, dlg_.sel + 1);
        } else if (dlg_.kind == DlgKind::FolderTrackMenu) {
            dlg_.sel = std::min(ctxExplicitSubtrack_ ? 3 : 2, dlg_.sel + 1);
        } else if (dlg_.kind == DlgKind::SelectPlaylist && view.playlists && view.playlists->playlistCount() > 0) {
            dlg_.sel = std::min(static_cast<int>(view.playlists->playlistCount()) - 1, dlg_.sel + 1);
        }
        break;
    default: break;
    }
}

void PlayerScreen::drawModal(NavInput& nav, const PlayerView& view, PlayerActions& actions, float W, float H)
{
    if (!modalOpen()) return;
    const Palette& p = palette();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(W, H));
    ImGui::SetNextWindowFocus();
    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;
    if (!ImGui::Begin("##modal", nullptr, flags)) { ImGui::End(); return; }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool isPopupMenu = dlg_.anchor.has_value() &&
                             (dlg_.kind == DlgKind::EntryMenu || dlg_.kind == DlgKind::FolderMenu ||
                              dlg_.kind == DlgKind::FolderTrackMenu || dlg_.kind == DlgKind::SelectPlaylist);
    if (!isPopupMenu) dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), col32(p.overlay));
    if (bindingsOpen_) drawBindings(nav, view, actions, W, H);
    else if (dlg_.kind == DlgKind::None && browser_.isOpen()) drawBrowser(nav, view, actions, W, H);   // [E4]
    else if (settingsOpen_ && dlg_.kind != DlgKind::NetworkConfirm && dlg_.kind != DlgKind::SetFoldersRoot) drawSettings(view, actions, W, H);
    else drawDialog(view, actions, W, H);
    ImGui::End();
}

void PlayerScreen::drawSettings(const PlayerView& view, PlayerActions& actions, float W, float H)
{
    const Palette& p = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImGuiIO& io = ImGui::GetIO();
    const bool isTouch = (io.ConfigFlags & ImGuiConfigFlags_IsTouchScreen) != 0;
    const std::vector<int> visRows = settingsRowsForTab(setTab_);
    const float rowH = isTouch ? lh * 1.95f : lh * 1.42f;
    const float tabH = isTouch ? lh * 1.80f : (lh + 6.0f * dpi);
    const float bw = std::min(W - 8.0f * dpi, lh * 46.0f);
    const float footerH = isTouch ? lh * 2.2f : lh * 9.6f;
    const float maxDialogH = std::max(lh * 14.0f, H - 8.0f * dpi);
    const float idealListH = rowH * static_cast<float>(visRows.size());
    const float bar = isTouch ? lh * 1.80f : (lh + 4.0f * dpi);
    const float bh = std::min(maxDialogH, bar + tabH + lh * 0.8f + idealListH + footerH);
    const float x0 = (W - bw) * 0.5f;
    const float y0 = std::max(4.0f * dpi, (H - bh) * 0.5f);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bh), col32(p.dialog));
    // Pasek tytulu i obramowanie + przycisk Zamknij [X] po prawej (kluczowy na dotyku).
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bar), col32(p.focusHeader));
    dl->AddText(ImVec2(x0 + 8.0f * dpi, y0 + (bar - lh) * 0.5f), col32(p.text), tr(Str::SetTitle));
    {
        const char* closeLbl = tr(Str::BrwBtnClose);
        const ImVec2 cs = ImGui::CalcTextSize(closeLbl);
        const float cw = cs.x + 14.0f * dpi;
        const ImVec2 ca(x0 + bw - cw - 3.0f * dpi, y0 + 2.0f * dpi), cb(x0 + bw - 3.0f * dpi, y0 + bar - 2.0f * dpi);
        const bool chov = ImGui::IsMouseHoveringRect(ca, cb);
        dl->AddRectFilled(ca, cb, col32(chov ? withAlpha(p.error, 0.35f) : p.panel));
        dl->AddRect(ca, cb, col32(chov ? p.error : p.border));
        dl->AddText(ImVec2(ca.x + (cw - cs.x) * 0.5f, ca.y + (cb.y - ca.y - cs.y) * 0.5f),
                    col32(chov ? p.text : p.accent), closeLbl);
        if (chov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            settingsOpen_ = false;
            return;
        }
    }
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bh), col32(p.focusBorder), 0.0f, 0, 2.0f * dpi);

    // Pasek zakladek: Wszystkie | Audio | Wyglad | Biblioteka | Rdzenie (LB/RB lub klik).
    const Str tabStrs[kSettingsTabs] = {Str::SetTabAll, Str::SetTabAudio, Str::SetTabUi, Str::SetTabLibrary, Str::SetTabCores};
    const float tabY = y0 + bar + 3.0f * dpi;
    const float tabGap = 4.0f * dpi;
    const float tabW = (bw - 24.0f * dpi - tabGap * static_cast<float>(kSettingsTabs - 1)) / static_cast<float>(kSettingsTabs);
    for (int t = 0; t < kSettingsTabs; ++t) {
        const float tx0 = x0 + 12.0f * dpi + static_cast<float>(t) * (tabW + tabGap);
        const ImVec2 ta(tx0, tabY), tb(tx0 + tabW, tabY + tabH);
        const bool active = t == setTab_;
        const bool hov = ImGui::IsMouseHoveringRect(ta, tb);
        dl->AddRectFilled(ta, tb, col32(active ? withAlpha(p.accent, 0.25f) : (hov ? p.gridBeat : p.panelHeader)));
        dl->AddRect(ta, tb, col32(active ? p.accent : (hov ? p.focusBorder : p.border)));
        const char* lbl = tr(tabStrs[t]);
        const ImVec2 ts = ImGui::CalcTextSize(lbl);
        dl->AddText(ImVec2(ta.x + std::max(4.0f * dpi, (tabW - ts.x) * 0.5f), ta.y + (tabH - ts.y) * 0.5f),
                    col32(active || hov ? p.accent : p.text), lbl);
        if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            setTab_ = t;
            const auto nv = settingsRowsForTab(setTab_);
            if (!nv.empty()) setSel_ = nv.front();
            setScroll_ = 0;
        }
    }
    if (!view.settings) {
        clippedText(dl, x0 + 8.0f * dpi, x0 + bw - 8.0f * dpi, tabY + tabH + 8.0f * dpi, col32(p.textDim), "-");
        return;
    }
    const settings::Settings& s = *view.settings;
    const float labelX = x0 + 12.0f * dpi;
    const float valX0 = x0 + bw * 0.46f, valX1 = x0 + bw - 12.0f * dpi;

    struct Row { Str label; std::string value; bool adjustable; };
    char tmp[64];
    std::vector<Row> rows;
    {
        std::string dev;
        if (s.audio.device.empty()) {
            dev = tr(Str::SetAudioDefault);
            for (const AudioDeviceItem& d : view.audioDevices)
                if (d.isDefault) dev += " (" + sanitizeForDisplay(d.name) + ")";
        } else {
            dev = s.audio.device + " ?";
            for (const AudioDeviceItem& d : view.audioDevices)
                if (d.id == s.audio.device) dev = sanitizeForDisplay(d.name);
        }
        if (view.audioNoOutput) dev += "  [" + std::string(tr(Str::SetAudioNoOutput)) + "]";
        else if (view.audioFellBackToDefault) dev += "  [" + std::string(tr(Str::SetAudioFallback)) + "]";
        rows.push_back({Str::SetAudio, dev, true});
    }
    if (s.playback.loopCount == 0) rows.push_back({Str::SetLoops, tr(Str::SetLoopsInf), true});
    else { std::snprintf(tmp, sizeof tmp, "%u", s.playback.loopCount); rows.push_back({Str::SetLoops, tmp, true}); }
    std::snprintf(tmp, sizeof tmp, "%.2f s", static_cast<double>(s.playback.fadeMs) / 1000.0);
    rows.push_back({Str::SetFade, tmp, true});
    rows.push_back({Str::SetNonLoop, tr(s.playback.nonLoopEnd == NonLoopEnd::Stop ? Str::SetStop : Str::SetFadeOut), true});
    std::snprintf(tmp, sizeof tmp, "%d%%", static_cast<int>(s.playback.volume * 100.0f + 0.5f));
    rows.push_back({Str::SetVolume, tmp, true});
    rows.push_back({Str::SetLanguage, s.ui.language == i18n::Language::Pl ? "Polski" : "English", true});
    rows.push_back({Str::SetGd3, s.ui.gd3Language == format::Gd3Language::Jp ? "JP (日本語)" : "EN", true});
    rows.push_back({Str::SetRowLen, rowTicksLabel(s.ui.rowTicks), true});
    rows.push_back({Str::SetNetwork, std::string(tr(view.allowNetworkPaths ? Str::SetOn : Str::SetOff)) +
                                         (view.networkForcedByFlag ? "  (" + std::string(tr(Str::SetNetworkForced)) + ")" : std::string()), true});
    rows.push_back({Str::SetHints, tr(s.ui.showButtonHints ? Str::SetHintsAlways : Str::SetHintsPadOnly), true});
    rows.push_back({Str::SetBindings, tr(Str::SetBindingsOpen), false});
    rows.push_back({Str::SetLayout,
                    tr(s.ui.layout == settings::UiLayout::PianoRoll ? Str::SetLayoutPianoRoll
                       : s.ui.layout == settings::UiLayout::Compact ? Str::SetLayoutCompact
                                                                    : Str::SetLayoutClassic),
                    true});
    const std::string orientTag = isTouch ? (portraitMode_ ? (lang() == Lang::Pl ? " (pion)" : " (port.)")
                                                           : (lang() == Lang::Pl ? " (poziom)" : " (land.)"))
                                          : std::string();
    rows.push_back({Str::SetFontTransport, formatPanelFontScale(panelFontTransport(view)) + orientTag, true});
    rows.push_back({Str::SetFontPlaylist, formatPanelFontScale(panelFontPlaylist(view)) + orientTag, true});
    rows.push_back({Str::SetFontTracker, formatPanelFontScale(panelFontTracker(view)) + orientTag, true});
    rows.push_back({Str::SetFontInfo, formatPanelFontScale(panelFontInfo(view)) + orientTag, true});
    rows.push_back({Str::SetFoldersRoot,
                    s.library.quickFoldersRoot.empty() ? std::string(tr(Str::SetFoldersRootEmpty))
                                                       : sanitizeForDisplay(s.library.quickFoldersRoot),
                    false});
    rows.push_back({Str::SetFolderClickMode,
                    tr(s.library.folderClickMode == settings::FolderClickMode::SeparatePlaylists
                           ? Str::SetFolderModeSeparate
                           : Str::SetFolderModeReplace),
                    true});
    rows.push_back({Str::SetYm2151Core, kCoreRows[0].opts[activeCoreIndex(kCoreRows[0], s.playback.cores)].name, true});
    rows.push_back({Str::SetWarmFilter,
                    tr(s.playback.lpfMode == LpfMode::High ? Str::SetLpfHigh
                       : s.playback.lpfMode == LpfMode::Lo ? Str::SetLpfLo : Str::SetLpfOff),
                    true});
    rows.push_back({Str::SetHpfFilter, tr(s.playback.hpfFilter ? Str::SetFilterOn : Str::SetFilterOff), true});
    for (std::size_t k = 1; k < std::size(kCoreRows); ++k) {
        const CoreRowDef& cd = kCoreRows[k];
        rows.push_back({cd.label, cd.opts[activeCoreIndex(cd, s.playback.cores)].name, true});
    }

    const float listTop = tabY + tabH + lh * 0.4f;
    const float listBottom = y0 + bh - footerH;
    const int visCap = std::max(1, static_cast<int>((listBottom - listTop) / rowH));
    const int totalVis = static_cast<int>(visRows.size());
    const int maxSetScroll = std::max(0, totalVis - visCap);
    int selVisIdx = 0;
    for (int vi = 0; vi < totalVis; ++vi)
        if (visRows[static_cast<std::size_t>(vi)] == setSel_) { selVisIdx = vi; break; }
    if (selVisIdx < setScroll_) setScroll_ = selVisIdx;
    if (selVisIdx >= setScroll_ + visCap) setScroll_ = selVisIdx - visCap + 1;
    if (maxSetScroll > 0 && ImGui::IsMouseHoveringRect(ImVec2(x0, listTop), ImVec2(x0 + bw, listBottom)) && io.MouseWheel != 0.0f) {
        setWheelAccum_ += io.MouseWheel * 1.5f;
        const int steps = static_cast<int>(setWheelAccum_);
        if (steps != 0) {
            setScroll_ -= steps;
            setWheelAccum_ -= static_cast<float>(steps);
        }
    }
    setScroll_ = std::clamp(setScroll_, 0, maxSetScroll);

    const float stepBtnW = std::max(lh * 1.8f, 24.0f * dpi);
    float ry = listTop;
    dl->PushClipRect(ImVec2(x0 + 2.0f * dpi, listTop), ImVec2(x0 + bw - 2.0f * dpi, listBottom), true);
    for (int vi = setScroll_; vi < totalVis && vi < setScroll_ + visCap; ++vi) {
        const int i = visRows[static_cast<std::size_t>(vi)];
        const Row& r = rows[static_cast<std::size_t>(i)];
        const ImVec2 a(x0 + 3.0f * dpi, ry), b(x0 + bw - (maxSetScroll > 0 ? 8.0f : 3.0f) * dpi, ry + rowH);
        const ImVec2 decA(valX0, ry + 2.0f * dpi), decB(valX0 + stepBtnW, ry + rowH - 2.0f * dpi);
        const ImVec2 incA(valX1 - stepBtnW, ry + 2.0f * dpi), incB(valX1, ry + rowH - 2.0f * dpi);
        const bool hover = ImGui::IsMouseHoveringRect(a, b);
        const bool decHov = r.adjustable && ImGui::IsMouseHoveringRect(decA, decB);
        const bool incHov = r.adjustable && ImGui::IsMouseHoveringRect(incA, incB);
        if (hover && (isTouch ? touchTapReleased(dpi) : ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
            setSel_ = i;
            if (i == 10) openBindings(view);
            else if (i == 16) {
                openPicker(BrowserMode::SelectFoldersRoot, view, actions, false);
            } else if (r.adjustable) {
                if (decHov) activateSetting(i, -1, view, actions);
                else if (incHov) activateSetting(i, +1, view, actions);
                else {
                    const float mx = io.MousePos.x;
                    if (mx >= valX0) activateSetting(i, mx < (valX0 + valX1) * 0.5f ? -1 : +1, view, actions);
                    else if (isTouch) activateSetting(i, +1, view, actions);
                }
            }
        }
        // [E3-sec] kolko nie przelacza urzadzenia audio (0) ani sciezek sieciowych (8): przypadkowa zmiana jest kosztowna.
        if (hover && r.adjustable && i != 0 && i != 8 && maxSetScroll == 0 && !isTouch && io.MouseWheel != 0.0f)
            changeSetting(i, io.MouseWheel > 0 ? +1 : -1, view, actions);
        const bool isSel = i == setSel_;
        if (isSel) dl->AddRectFilled(a, b, col32(p.cursorCell));
        const ImU32 tc = col32(isSel ? p.cursorText : p.text);
        const float ty = ry + (rowH - lh) * 0.5f;
        clippedText(dl, labelX, valX0 - 6.0f * dpi, ty, tc, tr(r.label));
        if (r.adjustable) {
            dl->AddRectFilled(decA, decB, col32(decHov ? withAlpha(p.accent, 0.30f) : p.panelHeader));
            dl->AddRect(decA, decB, col32(decHov ? p.focusBorder : p.border));
            const ImVec2 lt = ImGui::CalcTextSize("<");
            dl->AddText(ImVec2(decA.x + (stepBtnW - lt.x) * 0.5f, ty), col32(decHov ? p.accent : p.text), "<");

            dl->AddRectFilled(incA, incB, col32(incHov ? withAlpha(p.accent, 0.30f) : p.panelHeader));
            dl->AddRect(incA, incB, col32(incHov ? p.focusBorder : p.border));
            const ImVec2 gt = ImGui::CalcTextSize(">");
            dl->AddText(ImVec2(incA.x + (stepBtnW - gt.x) * 0.5f, ty), col32(incHov ? p.accent : p.text), ">");

            const float midX0 = decB.x + 6.0f * dpi;
            const float midX1 = incA.x - 6.0f * dpi;
            const ImVec2 vt = ImGui::CalcTextSize(r.value.c_str());
            const float vx = midX0 + std::max(0.0f, (midX1 - midX0 - vt.x) * 0.5f);
            clippedText(dl, vx, midX1, ty, col32(isSel ? p.cursorText : p.accent), r.value.c_str());
        } else {
            std::string v = (i == 10 || i == 16) ? "[ " + r.value + " ]" : r.value;
            clippedText(dl, valX0, valX1, ty, col32(isSel ? p.cursorText : p.textDim), v.c_str());
        }
        ry += rowH;
    }
    dl->PopClipRect();
    if (maxSetScroll > 0) {
        const float th = listBottom - listTop;
        const float bhSb = std::max(10.0f * dpi, th * static_cast<float>(visCap) / static_cast<float>(totalVis));
        const float bySb = listTop + (th - bhSb) * static_cast<float>(setScroll_) / static_cast<float>(maxSetScroll);
        dl->AddRectFilled(ImVec2(x0 + bw - 6.0f * dpi, bySb), ImVec2(x0 + bw - 3.0f * dpi, bySb + bhSb), col32(p.border));
    }
    if (!isTouch) {
        ry = listBottom + lh * 0.3f;
        // Przycisk sprawdzania i instalacji aktualizacji z GitHub Releases (Windows).
        {
            const bool busy = view.appUpdateBusy;
            const char* updLbl = busy
                ? (lang() == Lang::Pl ? "Sprawdzanie..." : "Checking...")
                : (lang() == Lang::Pl ? "Aktualizuj (GitHub)" : "Update (GitHub)");
            const ImVec2 us = ImGui::CalcTextSize(updLbl);
            const float uw = us.x + 14.0f * dpi;
            const ImVec2 ua(x0 + bw - uw - 10.0f * dpi, ry), ub(x0 + bw - 10.0f * dpi, ry + lh + 4.0f * dpi);
            const bool uhov = !busy && ImGui::IsMouseHoveringRect(ua, ub);
            dl->AddRectFilled(ua, ub, col32(busy ? p.panelHeader : (uhov ? withAlpha(p.accent, 0.30f) : p.panel)));
            dl->AddRect(ua, ub, col32(busy ? p.border : (uhov ? p.focusBorder : p.accent)));
            dl->AddText(ImVec2(ua.x + 7.0f * dpi, ua.y + 2.0f * dpi), col32(busy ? p.textDim : p.accent), updLbl);
            if (uhov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) actions.requestAppUpdate();
            if (!view.appUpdateStatus.empty()) {
                clippedText(dl, labelX, ua.x - 8.0f * dpi, ry + 2.0f * dpi, col32(p.accent), view.appUpdateStatus.c_str());
            } else {
                dl->AddText(ImVec2(labelX, ry), col32(p.textDim), tr(Str::SetControls));
            }
        }
        ry += lh * 1.4f;
        for (Str st : {Str::SetCtl1, Str::SetCtl2, Str::SetCtl3, Str::SetCtl4, Str::SetCtl6, Str::SetCtl5}) {
            clippedText(dl, labelX, x0 + bw - 8.0f * dpi, ry, col32(p.text), tr(st));
            ry += lh * 1.2f;
        }
        clippedText(dl, labelX, x0 + bw - 8.0f * dpi, y0 + bh - lh * 1.4f, col32(p.textDim), tr(Str::SetHint));
    }
#if defined(__ANDROID__)
    else {
        const float uy0 = listBottom + 3.0f * dpi;
        const float uy1 = y0 + bh - 3.0f * dpi;
        const bool busy = androidUpdateBusy();
        const std::string status = androidUpdateStatus();
        const char* btnLbl = busy
            ? (lang() == Lang::Pl ? "Pobieranie..." : "Updating...")
            : (lang() == Lang::Pl ? "Aktualizuj APK" : "Update APK");
        const ImVec2 bs = ImGui::CalcTextSize(btnLbl);
        const float btnW = std::min(bw * 0.48f, bs.x + 18.0f * dpi);
        const ImVec2 ba(labelX, uy0), bb(labelX + btnW, uy1);
        const bool bhov = !busy && ImGui::IsMouseHoveringRect(ba, bb);
        dl->AddRectFilled(ba, bb, col32(busy ? p.panelHeader : (bhov ? withAlpha(p.accent, 0.30f) : p.panel)));
        dl->AddRect(ba, bb, col32(busy ? p.border : (bhov ? p.focusBorder : p.accent)));
        dl->AddText(ImVec2(ba.x + std::max(4.0f * dpi, (btnW - bs.x) * 0.5f),
                           ba.y + (bb.y - ba.y - bs.y) * 0.5f),
                    col32(busy ? p.textDim : p.accent), btnLbl);
        if (bhov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            androidStartSelfUpdate();
        }
        const float stX0 = bb.x + 8.0f * dpi;
        const float stX1 = x0 + bw - 10.0f * dpi;
        if (stX1 > stX0 + 20.0f * dpi) {
            const std::string txt = status.empty()
                ? (lang() == Lang::Pl ? "GitHub Releases (zachowuje ustawienia)" : "GitHub Releases (keeps settings)")
                : status;
            clippedText(dl, stX0, stX1, ba.y + (bb.y - ba.y - lh) * 0.5f,
                        col32(status.empty() ? p.textDim : p.text), txt.c_str());
        }
    }
#endif
}

void PlayerScreen::drawDialog(const PlayerView& view, PlayerActions& actions, float W, float H)
{
    const Palette& p = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const bool clickOk = dlg_.age > 0;   // klik, ktory otworzyl okno, nie moze go od razu potwierdzic
    ++dlg_.age;

    const bool report = dlg_.kind == DlgKind::Report;
    const bool isMenu = dlg_.kind == DlgKind::EntryMenu || dlg_.kind == DlgKind::FolderMenu ||
                        dlg_.kind == DlgKind::FolderTrackMenu || dlg_.kind == DlgKind::SelectPlaylist;
    const float pad = isMenu ? 6.0f * dpi : 12.0f * dpi;

    // Zawartosc: tytul, tekst (zawijany), pozycje/pole tekstowe, przyciski.
    std::string title, body;
    std::vector<std::string> items;
    std::vector<std::string> buttons;   // indeks przycisku == wynik
    switch (dlg_.kind) {
    case DlgKind::NewList: title = tr(Str::DlgNewList); break;
    case DlgKind::RenameList: title = tr(Str::DlgRenameList); break;
    case DlgKind::SetFoldersRoot: title = tr(Str::DlgFoldersRoot); break;
    case DlgKind::DeleteList: {
        title = tr(Str::PlDelete);
        const bool ok = view.playlists && dlg_.index < view.playlists->playlistCount();
        body = fmt1(tr(Str::DlgDeleteList), ok ? sanitizeForDisplay(view.playlists->playlist(dlg_.index).name).c_str() : "?");
        buttons = {tr(Str::DlgNo), tr(Str::DlgYes)};
        break;
    }
    case DlgKind::ClearList: {
        title = tr(Str::PlClear);
        const bool ok = view.playlists && view.playlists->playlistCount() > 0;
        const std::string nm = ok ? sanitizeForDisplay(view.playlists->playlist(view.playlists->activeIndex()).name) : "?";
        body = fmt1(tr(Str::DlgClearList), nm.c_str());
        buttons = {tr(Str::DlgNo), tr(Str::DlgYes)};
        break;
    }
    case DlgKind::SelectPlaylist:
        title = tr(Str::DlgSelectList);
        if (view.playlists) {
            for (std::size_t i = 0; i < view.playlists->playlistCount(); ++i) {
                const auto& l = view.playlists->playlist(i);
                char pb[256];
                std::snprintf(pb, sizeof pb, "%zu. %s (%zu)", i + 1, sanitizeForDisplay(l.name).c_str(), l.entries.size());
                items.emplace_back(pb);
            }
        }
        break;
    case DlgKind::DeleteEntry: {
        title = tr(Str::PlDelete);
        std::string t = "?";
        if (view.playlists && view.playlists->playlistCount()) {
            const auto& l = view.playlists->playlist(view.playlists->activeIndex());
            if (dlg_.index < l.entries.size())
                t = entryTitle(l.entries[dlg_.index], view.meta,
                               jp(view) ? format::Gd3Language::Jp : format::Gd3Language::En);
        }
        body = fmt1(tr(Str::DlgDeleteEntry), t.c_str());
        buttons = {tr(Str::DlgNo), tr(Str::DlgYes)};
        break;
    }
    case DlgKind::NetworkConfirm:
        title = tr(Str::SetNetwork);
        body = tr(Str::DlgNetworkWarn);
        buttons = {tr(Str::DlgNo), tr(Str::DlgYes)};
        break;
    case DlgKind::ZipInstall: {
        title = tr(Str::DlgZipInstallTitle);
        const auto u8dir = view.zip.targetDir.generic_u8string();
        const std::string dirStr(u8dir.begin(), u8dir.end());
        char zb[1024];
        std::snprintf(zb, sizeof zb, tr(Str::DlgZipInstallBody),
                      sanitizeForDisplay(view.zip.archiveName).c_str(),
                      static_cast<unsigned>(view.zip.musicFiles),
                      sanitizeForDisplay(dirStr).c_str());
        body = zb;
        buttons = {tr(Str::MenuCancel), tr(Str::DlgZipInstallBtn)};
        break;
    }
    case DlgKind::EntryMenu:
        title = tr(Str::PanelPlaylist);
        items = {tr(Str::MenuPlay), tr(Str::MenuRemove), tr(Str::MenuMoveUp), tr(Str::MenuMoveDown),
                 tr(Str::MenuAddTrackAsNewPl), tr(Str::MenuExportTrackWav), tr(Str::MenuExportTrackMidi)};
        if (entryIsCloud(view, dlg_.index)) items.emplace_back(tr(Str::MenuDownload));
        items.emplace_back(tr(Str::MenuCancel));
        break;
    case DlgKind::FolderMenu:
        title = tr(Str::FoldersTitle);
        items = {tr(Str::MenuOpenFolder), tr(Str::MenuAddFolderToActivePl), tr(Str::MenuAddFolderAsNewPl),
                 tr(Str::MenuExportFolderWav), tr(Str::MenuExportFolderMidi), tr(Str::MenuCancel)};
        break;
    case DlgKind::FolderTrackMenu:
        title = tr(Str::FolderTracksTitle);
        items = {tr(Str::MenuPlay), tr(Str::MenuAddToActivePl), tr(Str::MenuAddTrackAsNewPl),
                 tr(Str::MenuExportTrackWav), tr(Str::MenuExportTrackMidi)};
        if (ctxExplicitSubtrack_) items.emplace_back(tr(Str::MenuAddAllFromFile));
        items.emplace_back(tr(Str::MenuCancel));
        break;
    case DlgKind::Report:
        title = tr(Str::DlgInfo);
        if (view.notice) {
            body = sanitizeForDisplay(view.notice->text);
            for (std::size_t i = 0; i < view.notice->details.size() && i < 12; ++i)
                items.push_back(sanitizeForDisplay(view.notice->details[i]));
            if (view.notice->details.size() > 12) items.push_back("...");
        }
        buttons = {view.notice && view.notice->needsAck ? tr(Str::DlgAckSave) : tr(Str::DlgOk)};
        break;
    case DlgKind::None: return;
    }

    float bw = std::min(W - 8.0f * dpi, lh * (report ? 56.0f : 40.0f));
    if (isMenu) {
        float maxW = ImGui::CalcTextSize(title.c_str()).x;
        for (const std::string& it : items) maxW = std::max(maxW, ImGui::CalcTextSize(it.c_str()).x);
        bw = std::clamp(maxW + 28.0f * dpi, lh * 14.0f, std::min(W - 8.0f * dpi, lh * 32.0f));
    }
    const float textW = bw - 2.0f * pad;

    const bool textMode = dlg_.kind == DlgKind::NewList || dlg_.kind == DlgKind::RenameList ||
                          dlg_.kind == DlgKind::SetFoldersRoot;
    const float bodyH = body.empty() ? 0.0f
                                     : ImGui::CalcTextSize(body.c_str(), nullptr, false, textW).y + lh * 0.6f;
    const float itemH = lh * 1.5f;
    float contentH = bodyH + (textMode ? lh * 4.6f : 0.0f) + itemH * static_cast<float>(items.size());
    if (report) contentH = bodyH + lh * 1.3f * static_cast<float>(items.size());
    const float btnH = lh + 6.0f * dpi;
    const float bar = lh + 4.0f * dpi;
    const float bh = std::min(H - 8.0f * dpi, bar + pad + contentH + (buttons.empty() ? 0.0f : btnH + pad) + pad * 0.5f);
    float x0 = (W - bw) * 0.5f;
    float y0 = std::max(4.0f * dpi, (H - bh) * 0.5f);
    if (isMenu && dlg_.anchor) {
        x0 = std::clamp(dlg_.anchor->x, 4.0f * dpi, std::max(4.0f * dpi, W - bw - 4.0f * dpi));
        y0 = std::clamp(dlg_.anchor->y, 4.0f * dpi, std::max(4.0f * dpi, H - bh - 4.0f * dpi));
    }
    // Klikniecie poza menu kontekstowym (lewy lub prawy przycisk) natychmiast je zamyka.
    if (isMenu && clickOk &&
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) &&
        !ImGui::IsMouseHoveringRect(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bh))) {
        closeDialog();
        return;
    }
    // Delikatny cien pod menu kontekstowym dla czytelnosci.
    if (isMenu && dlg_.anchor)
        dl->AddRectFilled(ImVec2(x0 + 3.0f * dpi, y0 + 3.0f * dpi), ImVec2(x0 + bw + 3.0f * dpi, y0 + bh + 3.0f * dpi),
                          IM_COL32(0, 0, 0, 120));
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bh), col32(p.dialog));
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bar), col32(p.focusHeader));
    dl->AddText(ImVec2(x0 + 6.0f * dpi, y0 + 2.0f * dpi), col32(p.text), title.c_str());
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + bw, y0 + bh), col32(p.focusBorder), 0.0f, 0, 2.0f * dpi);

    float cy = y0 + bar + pad;
    const float cx = x0 + pad;
    if (!body.empty()) {
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(cx, cy), col32(report && view.notice && view.notice->error ? p.error : p.text),
                    body.c_str(), nullptr, textW);
        cy += bodyH;
    }

    if (textMode) {
        dl->AddText(ImVec2(cx, cy), col32(p.textDim), tr(Str::DlgName));
        cy += lh * 1.3f;
        char buf[520];
        std::snprintf(buf, sizeof buf, "%s", dlg_.text.c_str());
        ImGui::SetCursorScreenPos(ImVec2(cx, cy));
        ImGui::SetNextItemWidth(textW);
        if (dlg_.focusText) { ImGui::SetKeyboardFocusHere(); dlg_.focusText = false; }
        const bool entered = ImGui::InputText("##name", buf, 512, ImGuiInputTextFlags_EnterReturnsTrue);
        dlg_.text = buf;
        cy += lh * 1.9f;
        if (clickOk && entered) { confirmDialog(view, actions); return; }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { closeDialog(); return; }
        clippedText(dl, cx, cx + textW, cy - lh * 0.3f, col32(p.textDim), "Enter / A  OK    Esc / B");
    }

    if (dlg_.kind == DlgKind::EntryMenu || dlg_.kind == DlgKind::SelectPlaylist ||
        dlg_.kind == DlgKind::FolderMenu || dlg_.kind == DlgKind::FolderTrackMenu) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const ImVec2 a(x0 + 4.0f * dpi, cy), b(x0 + bw - 4.0f * dpi, cy + itemH);
            const bool hover = ImGui::IsMouseHoveringRect(a, b);
            if (hover) dlg_.sel = static_cast<int>(i);
            const bool isSel = dlg_.sel == static_cast<int>(i);
            if (isSel) dl->AddRectFilled(a, b, col32(p.cursorCell));
            clippedText(dl, a.x + 8.0f * dpi, b.x - 4.0f * dpi, cy + (itemH - lh) * 0.5f,
                        col32(isSel ? p.cursorText : p.text), items[i].c_str());
            if (hover && clickOk && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { confirmDialog(view, actions); return; }
            cy += itemH;
        }
    }
    if (report) {
        for (const std::string& it : items) {
            clippedText(dl, cx, cx + textW, cy, col32(p.textDim), it.c_str());
            cy += lh * 1.3f;
        }
    }

    if (!buttons.empty()) {
        ButtonFlow flow;
        flow.dl = dl;
        flow.x0 = cx;
        flow.right = x0 + bw - pad;
        flow.cx = cx;
        flow.cy = y0 + bh - btnH - pad;
        flow.h = btnH;
        flow.dpi = dpi;
        for (std::size_t i = 0; i < buttons.size(); ++i) {
            const bool hotSel = !report && static_cast<int>(i) == dlg_.sel;
            if (flow.button(buttons[i], true, hotSel, nullptr, hotSel || report) && clickOk) {
                if (report) { confirmDialog(view, actions); return; }
                if (i == 1) { confirmDialog(view, actions); return; }
                if (dlg_.kind == DlgKind::ZipInstall) actions.cancelZipInstall();
                closeDialog();
                return;
            }
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && textMode) closeDialog();
}

} // namespace vgmplay::ui
