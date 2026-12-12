// Panel PLAYLISTA: zakladki (wiele playlist), lista wpisow, sterowanie powtarzaniem/losowaniem,
// dodawanie, import/eksport M3U. Czyta PlayerView (PaylistModel tylko do odczytu), zamierzenia
// wysyla przez PlayerActions. Kolory wylacznie z palette().
#include "vgmplay_ui/player_screen.h"

#include "screen_util.h"
#include "vgmplay/format.hpp"
#include "vgmplay_ui/format.h"
#include "vgmplay_ui/layout_config.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay_ui/theme.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace vgmplay::ui {
using namespace detail;

void PlayerScreen::toggleLanguage(const PlayerView& view, PlayerActions& actions)
{
    if (view.settings) {
        settings::Settings s = *view.settings;
        s.ui.language = s.ui.language == i18n::Language::Pl ? i18n::Language::En : i18n::Language::Pl;
        actions.applySettings(s);
    } else {
        setLang(lang() == Lang::En ? Lang::Pl : Lang::En);
    }
}

void PlayerScreen::toggleGd3(const PlayerView& view, PlayerActions& actions)
{
    if (view.settings) {
        settings::Settings s = *view.settings;
        s.ui.gd3Language = s.ui.gd3Language == format::Gd3Language::Jp ? format::Gd3Language::En
                                                                       : format::Gd3Language::Jp;
        actions.applySettings(s);
    } else {
        gd3Jp_ = !gd3Jp_;
    }
}

namespace {

const playlist::Playlist* activeList(const PlayerView& v, std::size_t* index = nullptr)
{
    if (!v.playlists || v.playlists->playlistCount() == 0) return nullptr;
    const std::size_t a = v.playlists->activeIndex();
    if (index) *index = a;
    return &v.playlists->playlist(a);
}

std::string pathToUtf8Str(const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path utf8StrToPath(const std::string& s)
{
    return std::filesystem::path(reinterpret_cast<const char8_t*>(s.c_str()));
}

std::string lowerAscii(std::string s)
{
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool containsNoCase(const std::string& haystack, const std::string& needleLower)
{
    if (needleLower.empty()) return true;
    return lowerAscii(haystack).find(needleLower) != std::string::npos;
}

bool isM3uExt(const std::filesystem::path& p)
{
    const std::string ext = lowerAscii(pathToUtf8Str(p.extension()));
    return ext == ".m3u" || ext == ".m3u8";
}

bool isMo3Ext(const std::filesystem::path& p)
{
    return lowerAscii(pathToUtf8Str(p.extension())) == ".mo3";
}

bool isZipExt(const std::filesystem::path& p)
{
    return lowerAscii(pathToUtf8Str(p.extension())) == ".zip";
}

struct DirProbe {
    bool hasSubdirs = false;
    bool hasMusic = false;
};

DirProbe probeDir(const std::filesystem::path& dir)
{
    DirProbe out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code tec;
        if (it->is_symlink(tec)) continue;
        if (it->is_directory(tec) && !tec) {
            out.hasSubdirs = true;
        } else if (it->is_regular_file(tec) && !tec) {
            const auto p = it->path();
            if (format::isSupportedExtension(p) || isM3uExt(p)) out.hasMusic = true;
        }
        if (out.hasSubdirs && out.hasMusic) break;
    }
    return out;
}

} // namespace

void PlayerScreen::loadQuickFolders(const std::filesystem::path& dir, const PlayerView& view)
{
    quickDir_ = dir;
    quickDirInit_ = true;
    quickScroll_ = 0;
    quickScrollTarget_ = 0.0f;
    quickScrollSmooth_ = 0.0f;
    quickItems_.clear();

    if (dir.empty()) {
        // Widok poczatkowy: ostatnio uzywane foldery + dyski lokalne.
        if (view.settings) {
            for (const std::string& rf : view.settings->library.recentFolders) {
                if (rf.empty()) continue;
                const std::filesystem::path p = utf8StrToPath(rf);
                std::string lbl = pathToUtf8Str(p.filename());
                if (lbl.empty()) lbl = rf;
                const DirProbe dp = probeDir(p);
                quickItems_.push_back({sanitizeForDisplay(lbl) + "  (" + sanitizeForDisplay(rf) + ")", p,
                                       QuickItemKind::Folder, dp.hasSubdirs, dp.hasMusic});
            }
        }
#if defined(_WIN32)
        const DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if ((mask & (1u << i)) == 0) continue;
            wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};
            const UINT dt = GetDriveTypeW(root);
            if (dt == DRIVE_UNKNOWN || dt == DRIVE_NO_ROOT_DIR) continue;
            if (dt == DRIVE_REMOTE && !view.allowNetworkPaths) continue;
            std::string lbl(1, static_cast<char>('A' + i));
            lbl += ":\\";
            quickItems_.push_back({lbl, std::filesystem::path(root), QuickItemKind::Drive, true, false});
        }
#elif defined(__ANDROID__)
        static constexpr const char* kAndroidRoots[] = {
            "/storage/emulated/0/Music",
            "/storage/emulated/0/Download",
            "/storage/emulated/0",
        };
        for (const char* rootPath : kAndroidRoots) {
            std::error_code ec;
            const std::filesystem::path p(rootPath);
            if (std::filesystem::is_directory(p, ec)) {
                const DirProbe dp = probeDir(p);
                quickItems_.push_back({rootPath, p, QuickItemKind::Drive, dp.hasSubdirs, dp.hasMusic});
            }
        }
#endif
        return;
    }

    std::error_code ec;
    constexpr std::size_t kMaxItems = 500;
    for (std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && quickItems_.size() < kMaxItems; it.increment(ec)) {
        std::error_code tec;
        if (it->is_symlink(tec)) continue;
        const std::filesystem::path p = it->path();
        if (it->is_directory(tec) && !tec) {
            const std::string nm = sanitizeForDisplay(pathToUtf8Str(p.filename()));
            if (nm.empty()) continue;
            const DirProbe dp = probeDir(p);
            quickItems_.push_back({nm, p, QuickItemKind::Folder, dp.hasSubdirs, dp.hasMusic});
        } else if (it->is_regular_file(tec) && !tec) {
            if (isM3uExt(p)) {
                const std::string nm = sanitizeForDisplay(pathToUtf8Str(p.stem()));
                if (!nm.empty()) quickItems_.push_back({nm, p, QuickItemKind::M3u, false, true});
            } else if (isMo3Ext(p)) {
                const std::string nm = sanitizeForDisplay(pathToUtf8Str(p.stem()));
                if (!nm.empty()) quickItems_.push_back({nm, p, QuickItemKind::Mo3, false, true});
            } else if (isZipExt(p)) {
                const std::string nm = sanitizeForDisplay(pathToUtf8Str(p.filename()));
                if (!nm.empty()) quickItems_.push_back({nm, p, QuickItemKind::Zip, false, true});
            }
        }
    }
    std::sort(quickItems_.begin(), quickItems_.end(), [](const QuickFolderItem& a, const QuickFolderItem& b) {
        auto rank = [](QuickItemKind k) {
            return k == QuickItemKind::Folder ? 0
                 : k == QuickItemKind::M3u    ? 1
                 : k == QuickItemKind::Mo3    ? 2
                 : k == QuickItemKind::Zip    ? 3 : 4;
        };
        const int ka = rank(a.kind);
        const int kb = rank(b.kind);
        if (ka != kb) return ka < kb;
        return lowerAscii(a.label) < lowerAscii(b.label);
    });
}

void PlayerScreen::drawQuickFolders(NavInput& nav, const PlayerView& view, PlayerActions& actions,
                                    float x, float y, float w, float h)
{
    if (w < 40.0f || h < 24.0f) return;
    const std::string curRoot = view.settings ? view.settings->library.quickFoldersRoot : std::string();
    if (!quickDirInit_ || curRoot != lastQuickFoldersRoot_) {
        lastQuickFoldersRoot_ = curRoot;
        std::filesystem::path startDir;
        if (!curRoot.empty())
            startDir = utf8StrToPath(curRoot);
        else if (view.settings && !view.settings->library.recentFolders.empty())
            startDir = utf8StrToPath(view.settings->library.recentFolders.front());
        else if (view.track && !view.track->path.empty())
            startDir = view.track->path.parent_path();
        std::error_code ec;
        if (!startDir.empty() && !std::filesystem::is_directory(startDir, ec)) startDir.clear();
        loadQuickFolders(startDir, view);
        if (!startDir.empty() && selectedFolderDir_.empty()) requestFolderTracks(startDir, view);
    }

    const Palette& p = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();

    // Ramka i mini-pasek naglowka panelu folderow.
    const float hdrH = lh + 4.0f * dpi;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + hdrH), col32(p.panelHeader));
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), col32(p.border));

    float cx = x + 3.0f * dpi;
    auto miniBtn = [&](const char* lbl, bool enabled, const char* tip) {
        const float bw = ImGui::CalcTextSize(lbl).x + 8.0f * dpi;
        const ImVec2 a(cx, y + dpi), b(cx + bw, y + hdrH - dpi);
        const bool hov = enabled && ImGui::IsMouseHoveringRect(a, b);
        dl->AddRectFilled(a, b, col32(p.panel));
        dl->AddRect(a, b, col32(hov ? p.focusBorder : p.border));
        dl->AddText(ImVec2(a.x + 4.0f * dpi, y + 2.0f * dpi),
                    col32(!enabled ? withAlpha(p.textDim, 0.45f) : (hov ? p.accent : p.text)), lbl);
        if (hov && tip) ImGui::SetTooltip("%s", tip);
        cx = b.x + 3.0f * dpi;
        return hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    };

    if (miniBtn("^", !quickDir_.empty(), tr(Str::FoldersUp))) {
        const std::filesystem::path par = quickDir_.parent_path();
        loadQuickFolders((par.empty() || par == quickDir_) ? std::filesystem::path{} : par, view);
    }
    if (miniBtn(":", true, tr(Str::FoldersDrives))) {
        loadQuickFolders({}, view);
    }
    if (miniBtn("+", !quickDir_.empty(), tr(Str::FoldersTipAdd))) {
        nav.setFocus(Panel::Playlist);
        actions.addPaths({quickDir_});
    }
    if (miniBtn("...", true, tr(Str::SetFoldersRoot))) {
        openPicker(BrowserMode::SelectFoldersRoot, view, actions, false);
    }
    const std::string hdrText = quickDir_.empty()
                                    ? std::string(tr(Str::FoldersTitle))
                                    : sanitizeForDisplay(pathToUtf8Str(quickDir_));
    clippedText(dl, cx + 2.0f * dpi, x + w - 4.0f * dpi, y + 2.0f * dpi, col32(p.accent), hdrText.c_str());

    // Przewijana lista podfolderow.
    const float listTop = y + hdrH + 2.0f * dpi;
    const float listBottom = y + h - 2.0f * dpi;
    const float rowH = lh + 2.0f * dpi;
    const int vis = std::max(1, static_cast<int>((listBottom - listTop) / rowH));
    const int total = static_cast<int>(quickItems_.size());
    const int maxScr = std::max(0, total - vis);

    if (ImGui::IsMouseHoveringRect(ImVec2(x, listTop), ImVec2(x + w, listBottom)) && io.MouseWheel != 0.0f) {
        quickScrollTarget_ -= io.MouseWheel;
    }
    quickScrollTarget_ = std::clamp(quickScrollTarget_, 0.0f, static_cast<float>(maxScr));
    quickScroll_ = static_cast<int>(std::lround(quickScrollTarget_));
    const float qDt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    if (qDt > 0.0f) {
        if (isTouchScreen()) {
            quickScrollSmooth_ = quickScrollTarget_;
        } else {
            const float alpha = 1.0f - std::exp(-qDt * 10.0f);
            quickScrollSmooth_ += (quickScrollTarget_ - quickScrollSmooth_) * alpha;
            if (std::fabs(quickScrollTarget_ - quickScrollSmooth_) < 0.005f)
                quickScrollSmooth_ = quickScrollTarget_;
        }
    } else {
        quickScrollSmooth_ = quickScrollTarget_;
    }
    quickScrollSmooth_ = std::clamp(quickScrollSmooth_, 0.0f, static_cast<float>(maxScr));

    if (total == 0) {
        clippedText(dl, x + 5.0f * dpi, x + w - 4.0f * dpi, listTop + dpi, col32(p.textDim), tr(Str::FoldersEmpty));
        return;
    }

    const float addBtnW = std::max(ImGui::CalcTextSize("+").x + 8.0f * dpi,
                                   isTouchScreen() ? lh * 1.9f : 0.0f);
    const float sbSpace = maxScr > 0 ? 5.0f * dpi : 2.0f * dpi;
    const int firstIdx = std::max(0, static_cast<int>(std::floor(quickScrollSmooth_)));
    const float subPx = (quickScrollSmooth_ - static_cast<float>(firstIdx)) * rowH;
    std::optional<std::filesystem::path> navigateTo;
    dl->PushClipRect(ImVec2(x + 1.0f, listTop), ImVec2(x + w - 1.0f, listBottom), true);
    for (int r = 0; r <= vis + 1; ++r) {
        const int idx = firstIdx + r;
        if (idx >= total) break;
        const QuickFolderItem& item = quickItems_[static_cast<std::size_t>(idx)];
        const float ry = listTop + static_cast<float>(r) * rowH - subPx;
        if (ry + rowH < listTop || ry > listBottom) continue;
        const ImVec2 rowA(x + 2.0f * dpi, ry), rowB(x + w - sbSpace, ry + rowH);
        const ImVec2 addA(rowB.x - addBtnW, ry + dpi), addB(rowB.x, ry + rowH - dpi);
        const bool inClip = io.MousePos.y >= listTop && io.MousePos.y <= listBottom;
        const bool isDrive = item.kind == QuickItemKind::Drive;
        const bool isGroupFile = item.kind == QuickItemKind::M3u || item.kind == QuickItemKind::Mo3;
        // Folder bez bezposrednich plikow muzycznych (pusty, z podfolderami lub plikami .zip) zawsze otwiera sie przy kliknieciu.
        const bool opensDir = isDrive || (item.kind == QuickItemKind::Folder && !item.hasMusic);
        // Prawy mini-przycisk: ">" (wejdz w podfoldery) dla folderu z muzyka i podfolderami; "+" dla kontenera bez muzyki.
        const bool showOpenBtn = item.kind == QuickItemKind::Folder && item.hasSubdirs && item.hasMusic;
        const bool showAddBtn = item.kind == QuickItemKind::Folder && !item.hasMusic;
        const bool hasRightBtn = showOpenBtn || showAddBtn;
        const bool hovRightBtn = hasRightBtn && inClip && ImGui::IsMouseHoveringRect(addA, addB);
        const float nameRight = hasRightBtn ? addA.x : rowB.x;
        const bool hovRow = inClip && !hovRightBtn && ImGui::IsMouseHoveringRect(rowA, ImVec2(nameRight, rowB.y));

        const bool isSelectedFolder = !isDrive && !selectedFolderDir_.empty() && item.path == selectedFolderDir_;
        if (isSelectedFolder) dl->AddRectFilled(rowA, rowB, col32(withAlpha(p.accent, 0.16f)));
        if (hovRow || hovRightBtn) dl->AddRectFilled(rowA, rowB, col32(p.gridBeat));
        std::string line;
        if (isDrive) line = "[" + item.label + "]";
        else if (item.kind == QuickItemKind::M3u) line = "[M3U] " + item.label;
        else if (item.kind == QuickItemKind::Mo3) line = "[MO3] " + item.label;
        else if (item.kind == QuickItemKind::Zip) line = "[ZIP] " + item.label;
        else line = opensDir ? (item.label + "/") : item.label;
        clippedText(dl, rowA.x + 2.0f * dpi, nameRight - 2.0f * dpi, ry + dpi,
                    col32((hovRow || isSelectedFolder) ? p.accent : p.text), line.c_str());

        if (hasRightBtn) {
            dl->AddRectFilled(addA, addB, col32(hovRightBtn ? withAlpha(p.accent, 0.30f) : p.panelHeader));
            dl->AddRect(addA, addB, col32(hovRightBtn ? p.focusBorder : p.border));
            dl->AddText(ImVec2(addA.x + 4.0f * dpi, ry + dpi), col32(hovRightBtn ? p.accent : p.text),
                        showOpenBtn ? ">" : "+");
        }

        const bool touchMode = isTouchScreen();
        const bool activateClick = touchMode ? touchTapReleased(dpi) : ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (hovRightBtn) {
            ImGui::SetTooltip("%s", tr(showOpenBtn ? Str::FoldersTipOpen : Str::FoldersTipAdd));
            if (activateClick) {
                nav.setFocus(Panel::Playlist);
                if (showOpenBtn) {
                    navigateTo = item.path;
                } else {
                    actions.addPaths({item.path});
                }
            }
        } else if (hovRow) {
            const Str tip = item.kind == QuickItemKind::Zip ? Str::FoldersTipZip
                          : isGroupFile ? Str::FoldersTipM3u
                          : (opensDir ? Str::FoldersTipOpen : Str::FolderTracksTitle);
            ImGui::SetTooltip("%s", tr(tip));
            if (activateClick) {
                nav.setFocus(Panel::Playlist);
                if (item.kind == QuickItemKind::Zip) {
                    actions.inspectZipArchive(item.path);
                } else if (opensDir) {
                    navigateTo = item.path;
                } else if (item.kind == QuickItemKind::M3u) {
                    actions.loadM3uToPlaylist(item.path);
                } else if (item.kind == QuickItemKind::Mo3) {
                    // Pokaz podutwory pliku .mo3 w kolumnie "Utwory w katalogu" bez nadpisywania playlisty.
                    folderTracksLister_.cancel();
                    folderTracksLoading_ = false;
                    selectedFolderDir_ = item.path;
                    folderTrackEntries_.clear();
                    BrowserEntry be;
                    be.kind = EntryKind::File;
                    be.name = pathToUtf8Str(item.path.filename());
                    be.path = item.path;
                    folderTrackEntries_.push_back(std::move(be));
                    folderTracksNeedMeta_ = true;
                    folderTrackSel_ = 0;
                    folderTrackScroll_ = 0;
                    folderTrackScrollTarget_ = 0.0f;
                    folderTrackScrollSmooth_ = 0.0f;
                } else {
                    requestFolderTracks(item.path, view);
                }
            } else if (!isDrive && item.kind == QuickItemKind::Folder && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                nav.setFocus(Panel::Playlist);
                ctxPath_ = item.path;
                openDialog(DlgKind::FolderMenu, 0, {}, io.MousePos);
            }
        }
    }
    dl->PopClipRect();
    if (maxScr > 0) {
        const float th = listBottom - listTop;
        const float bh = std::max(8.0f * dpi, th * vis / static_cast<float>(total));
        const float by = listTop + (th - bh) * quickScrollSmooth_ / static_cast<float>(maxScr);
        dl->AddRectFilled(ImVec2(x + w - 4.0f * dpi, by), ImVec2(x + w - 2.0f * dpi, by + bh), col32(p.border));
    }
    if (navigateTo) {
        loadQuickFolders(*navigateTo, view);
        if (!navigateTo->empty()) requestFolderTracks(*navigateTo, view);
    }
}

void PlayerScreen::requestFolderTracks(const std::filesystem::path& dir, const PlayerView& view)
{
    selectedFolderDir_ = dir;
    folderTrackEntries_.clear();
    folderTrackSel_ = 0;
    folderTrackScroll_ = 0;
    folderTrackScrollTarget_ = 0.0f;
    folderTrackScrollSmooth_ = 0.0f;
    if (dir.empty()) {
        folderTracksLister_.cancel();
        folderTracksLoading_ = false;
        return;
    }
    ListOptions opts;
    opts.mode = BrowserMode::AddFiles;
    opts.allowNetwork = view.allowNetworkPaths;
    opts.maxEntries = 5000;
    folderTracksLister_.request(dir, opts);
    folderTracksLoading_ = true;
}

void PlayerScreen::pollFolderTracks()
{
    if (!folderTracksLoading_) return;
    if (auto res = folderTracksLister_.poll()) {
        folderTracksLoading_ = false;
        folderTrackEntries_.clear();
        for (BrowserEntry& e : res->entries) {
            if (e.kind == EntryKind::File && !e.blocked) folderTrackEntries_.push_back(std::move(e));
        }
        folderTracksNeedMeta_ = !folderTrackEntries_.empty();
        folderTrackSel_ = 0;
        folderTrackScroll_ = 0;
        folderTrackScrollTarget_ = 0.0f;
        folderTrackScrollSmooth_ = 0.0f;
    }
}

void PlayerScreen::drawFolderTracks(NavInput& nav, const PlayerView& view, PlayerActions& actions,
                                    float x, float y, float w, float h)
{
    if (w < 40.0f || h < 24.0f) return;
    if (folderTracksNeedMeta_) {
        folderTracksNeedMeta_ = false;
        std::vector<std::filesystem::path> metaPaths;
        metaPaths.reserve(folderTrackEntries_.size());
        for (const auto& fe : folderTrackEntries_) metaPaths.push_back(fe.path);
        actions.requestMetaForPaths(std::move(metaPaths));
    }

    const Palette& p = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const format::Gd3Language gl = jp(view) ? format::Gd3Language::Jp : format::Gd3Language::En;

    // Rozwin pliki wielosciezkowe (NSF/MO3/SID/GBS/...) na pojedyncze pozycje wg odczytanych metadanych.
    struct FolderRow {
        FolderTrackRef ref;
        std::string label;
        std::uint64_t durationMs = 0;
    };
    std::vector<FolderRow> displayRows;
    displayRows.reserve(folderTrackEntries_.size());
    folderDisplayTracks_.clear();
    folderDisplayTracks_.reserve(folderTrackEntries_.size());
    for (const BrowserEntry& fe : folderTrackEntries_) {
        const TrackDisplay* td = view.meta ? view.meta->find(fe.path) : nullptr;
        if (td && td->subtrackCount > 1) {
            const std::string baseName = sanitizeForDisplay(pathToUtf8Str(fe.path.stem()));
            for (std::uint16_t s = 0; s < td->subtrackCount; ++s) {
                FolderRow row;
                row.ref = FolderTrackRef{fe.path, s, true};
                std::string stTitle;
                if (s < td->subtracks.size()) {
                    stTitle = sanitizeForDisplay(td->subtracks[s].title);
                    row.durationMs = td->subtracks[s].durationMs;
                }
                if (!stTitle.empty()) {
                    char tb[256];
                    std::snprintf(tb, sizeof tb, "[%u/%u] %s", static_cast<unsigned>(s) + 1u,
                                  static_cast<unsigned>(td->subtrackCount), stTitle.c_str());
                    row.label = tb;
                } else {
                    char tb[256];
                    std::snprintf(tb, sizeof tb, "%s #%u", baseName.c_str(), static_cast<unsigned>(s) + 1u);
                    row.label = tb;
                }
                folderDisplayTracks_.push_back(row.ref);
                displayRows.push_back(std::move(row));
            }
        } else {
            FolderRow row;
            row.ref = FolderTrackRef{fe.path, 0, false};
            row.label = sanitizeForDisplay(fe.name);
            if (td) {
                const std::string& t = gl == format::Gd3Language::Jp && !td->trackJp.empty() ? td->trackJp : td->trackEn;
                if (!t.empty()) row.label = sanitizeForDisplay(t);
                row.durationMs = td->durationMs;
            }
            folderDisplayTracks_.push_back(row.ref);
            displayRows.push_back(std::move(row));
        }
    }

    const bool isActiveSource = view.playbackSource == PlaybackSource::FolderView;
    const float hdrH = lh + 4.0f * dpi;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + hdrH), col32(isActiveSource ? p.focusHeader : p.panelHeader));
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), col32(isActiveSource ? p.accent : p.border));

    // Mini przycisk "+" po prawej naglowka: dodaj wszystkie utwory z katalogu do aktywnej playlisty.
    const float addW = ImGui::CalcTextSize("+").x + 8.0f * dpi;
    const ImVec2 addA(x + w - addW - 3.0f * dpi, y + dpi), addB(x + w - 3.0f * dpi, y + hdrH - dpi);
    const bool canAddAll = !selectedFolderDir_.empty() && !displayRows.empty();
    const bool hovAdd = canAddAll && ImGui::IsMouseHoveringRect(addA, addB);
    dl->AddRectFilled(addA, addB, col32(hovAdd ? withAlpha(p.accent, 0.28f) : p.panel));
    dl->AddRect(addA, addB, col32(hovAdd ? p.focusBorder : p.border));
    dl->AddText(ImVec2(addA.x + 4.0f * dpi, y + 2.0f * dpi),
                col32(!canAddAll ? withAlpha(p.textDim, 0.45f) : (hovAdd ? p.accent : p.text)), "+");
    if (hovAdd) {
        ImGui::SetTooltip("%s", tr(Str::MenuAddFolderToActivePl));
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            nav.setFocus(Panel::Playlist);
            actions.addPaths({selectedFolderDir_});
        }
    }

    std::string hdr = tr(Str::FolderTracksTitle);
    if (!selectedFolderDir_.empty()) {
        std::string fn = pathToUtf8Str(selectedFolderDir_.filename());
        if (fn.empty()) fn = pathToUtf8Str(selectedFolderDir_);
        char buf[192];
        std::snprintf(buf, sizeof buf, "%s  (%zu)", sanitizeForDisplay(fn).c_str(), displayRows.size());
        hdr = buf;
    }
    clippedText(dl, x + 5.0f * dpi, addA.x - 4.0f * dpi, y + 2.0f * dpi,
                col32(isActiveSource ? p.accent : p.text), hdr.c_str());

    const float listTop = y + hdrH + 2.0f * dpi;
    const float listBottom = y + h - 2.0f * dpi;
    const float rowH = lh + 2.0f * dpi;
    const int vis = std::max(1, static_cast<int>((listBottom - listTop) / rowH));
    const std::string filterNeedle = lowerAscii(std::string(plFilterBuf_));
    std::vector<std::size_t> filteredIdx;
    filteredIdx.reserve(displayRows.size());
    for (std::size_t i = 0; i < displayRows.size(); ++i) {
        const FolderRow& fr = displayRows[i];
        if (filterNeedle.empty() || containsNoCase(fr.label, filterNeedle) ||
            containsNoCase(pathToUtf8Str(fr.ref.path.filename()), filterNeedle)) {
            filteredIdx.push_back(i);
        }
    }
    const int total = static_cast<int>(filteredIdx.size());
    const int maxScr = std::max(0, total - vis);

    if (ImGui::IsMouseHoveringRect(ImVec2(x, listTop), ImVec2(x + w, listBottom)) && io.MouseWheel != 0.0f) {
        folderTrackScrollTarget_ -= io.MouseWheel;
    }
    folderTrackScrollTarget_ = std::clamp(folderTrackScrollTarget_, 0.0f, static_cast<float>(maxScr));
    folderTrackScroll_ = static_cast<int>(std::lround(folderTrackScrollTarget_));
    const float fDt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    if (fDt > 0.0f) {
        if (isTouchScreen()) {
            folderTrackScrollSmooth_ = folderTrackScrollTarget_;
        } else {
            const float alpha = 1.0f - std::exp(-fDt * 10.0f);
            folderTrackScrollSmooth_ += (folderTrackScrollTarget_ - folderTrackScrollSmooth_) * alpha;
            if (std::fabs(folderTrackScrollTarget_ - folderTrackScrollSmooth_) < 0.005f)
                folderTrackScrollSmooth_ = folderTrackScrollTarget_;
        }
    } else {
        folderTrackScrollSmooth_ = folderTrackScrollTarget_;
    }
    folderTrackScrollSmooth_ = std::clamp(folderTrackScrollSmooth_, 0.0f, static_cast<float>(maxScr));

    if (folderTracksLoading_) {
        clippedText(dl, x + 5.0f * dpi, x + w - 4.0f * dpi, listTop + dpi, col32(p.textDim), tr(Str::FolderTracksLoading));
        return;
    }
    if (total == 0) {
        clippedText(dl, x + 5.0f * dpi, x + w - 4.0f * dpi, listTop + dpi, col32(p.textDim), tr(Str::FolderTracksEmpty));
        return;
    }

    const float sbSpace = maxScr > 0 ? 5.0f * dpi : 2.0f * dpi;
    const float numW = ImGui::CalcTextSize(total >= 1000 ? "0000" : "000").x + 6.0f * dpi;
    const float lenW = ImGui::CalcTextSize("00:00").x + 6.0f * dpi;
    const int firstIdx = std::max(0, static_cast<int>(std::floor(folderTrackScrollSmooth_)));
    const float subPx = (folderTrackScrollSmooth_ - static_cast<float>(firstIdx)) * rowH;
    const std::wstring playingKey = isActiveSource && !view.folderViewTrackPath.empty()
                                        ? pathKey(view.folderViewTrackPath) : std::wstring();

    int hoverOrigIdx = -1;
    dl->PushClipRect(ImVec2(x + 1.0f, listTop), ImVec2(x + w - 1.0f, listBottom), true);
    for (int r = 0; r <= vis + 1; ++r) {
        const int vIdx = firstIdx + r;
        if (vIdx >= total) break;
        const int idx = static_cast<int>(filteredIdx[static_cast<std::size_t>(vIdx)]);
        const FolderRow& fr = displayRows[static_cast<std::size_t>(idx)];
        const float ry = listTop + static_cast<float>(r) * rowH - subPx;
        if (ry + rowH < listTop || ry > listBottom) continue;
        const ImVec2 a(x + 2.0f * dpi, ry), b(x + w - sbSpace, ry + rowH);
        const bool inClip = io.MousePos.y >= listTop && io.MousePos.y <= listBottom;
        const bool hover = inClip && ImGui::IsMouseHoveringRect(a, b);
        if (hover) hoverOrigIdx = idx;
        const bool isSel = idx == folderTrackSel_;
        const bool isCur = !playingKey.empty() && pathKey(fr.ref.path) == playingKey &&
                           (!fr.ref.explicitSubtrack || fr.ref.subtrack == view.folderViewSubtrack);
        if (isSel) dl->AddRectFilled(a, b, col32(p.gridBar));
        else if (hover) dl->AddRectFilled(a, b, col32(p.gridBeat));
        const bool isZip = isZipExt(fr.ref.path);
        const ImU32 tc = col32(isCur ? p.playing : ((hover || isZip) ? p.accent : p.text));
        char num[16];
        std::snprintf(num, sizeof num, "%c%d", isCur ? '>' : ' ', idx + 1);
        clippedText(dl, a.x + 2.0f * dpi, a.x + 2.0f * dpi + numW, ry + dpi, tc, num);

        float textRight = b.x - 2.0f * dpi;
        if (fr.durationMs > 0) {
            const std::string len = formatTime(static_cast<double>(fr.durationMs) / 1000.0);
            const float lw = ImGui::CalcTextSize(len.c_str()).x;
            dl->AddText(ImVec2(b.x - lw - 3.0f * dpi, ry + dpi), tc, len.c_str());
            textRight = b.x - lenW;
        }
        const std::string displayLbl = isZip ? ("[ZIP] " + fr.label) : fr.label;
        clippedText(dl, a.x + 2.0f * dpi + numW, textRight, ry + dpi, tc, displayLbl.c_str());
    }
    dl->PopClipRect();

    if (maxScr > 0) {
        const float th = listBottom - listTop;
        const float bh = std::max(8.0f * dpi, th * vis / static_cast<float>(total));
        const float by = listTop + (th - bh) * folderTrackScrollSmooth_ / static_cast<float>(maxScr);
        dl->AddRectFilled(ImVec2(x + w - 4.0f * dpi, by), ImVec2(x + w - 2.0f * dpi, by + bh), col32(p.border));
    }

    const bool isTouch = isTouchScreen();
    if (hoverOrigIdx >= 0 && !isTouch && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        nav.setFocus(Panel::Playlist);
        folderTrackSel_ = hoverOrigIdx;
    }
    if (hoverOrigIdx >= 0 && (isTouch ? touchTapReleased(dpi) : ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))) {
        nav.setFocus(Panel::Playlist);
        folderTrackSel_ = hoverOrigIdx;
        const FolderTrackRef& ref = folderDisplayTracks_[static_cast<std::size_t>(hoverOrigIdx)];
        if (isZipExt(ref.path)) {
            actions.inspectZipArchive(ref.path);
        } else {
            actions.playFolderTrack(folderDisplayTracks_, static_cast<std::size_t>(hoverOrigIdx));
        }
    }
    if (hoverOrigIdx >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        nav.setFocus(Panel::Playlist);
        folderTrackSel_ = hoverOrigIdx;
        const FolderTrackRef& ref = folderDisplayTracks_[static_cast<std::size_t>(hoverOrigIdx)];
        ctxPath_ = ref.path;
        ctxSubtrack_ = ref.subtrack;
        ctxExplicitSubtrack_ = ref.explicitSubtrack;
        openDialog(DlgKind::FolderTrackMenu, static_cast<std::size_t>(hoverOrigIdx), {}, io.MousePos);
    }
}

namespace {

} // namespace

void PlayerScreen::applyPlaylist(const NavEvent& ev, const PlayerView& view, PlayerActions& actions)
{
    // Wiersze 0 i 1 mapy fokusu: przyciski (lista playlist / sterowanie); wiersz 2: lista wpisow.
    if (pGrid_.row < 2) {
        switch (ev.action) {
        case Action::Left: pGrid_.moveCol(-1); break;
        case Action::Right: pGrid_.moveCol(1); break;
        case Action::Up: pGrid_.moveRow(-1); break;
        case Action::Down: pGrid_.moveRow(1); break;
        case Action::Confirm: if (!ev.repeat) activate_ = true; break;
        default: break;
        }
        return;
    }
    std::size_t ai = 0;
    const playlist::Playlist* pl = activeList(view, &ai);
    if (!pl) {
        if (ev.action == Action::Up && !ev.repeat) pGrid_.moveRow(-1);
        return;
    }
    const long long n = static_cast<long long>(pl->entries.size());
    plSel_ = std::clamp<long long>(plSel_, 0, std::max<long long>(0, n - 1));
    const std::size_t sel = static_cast<std::size_t>(plSel_);
    const int page = std::max(1, plVisible_ - 1);
    switch (ev.action) {
    case Action::Up:
        if (plSel_ == 0 && !ev.repeat) pGrid_.moveRow(-1);   // z gory listy do przyciskow
        plSel_ = std::max<long long>(0, plSel_ - 1);
        break;
    case Action::Down: plSel_ = std::min<long long>(std::max<long long>(0, n - 1), plSel_ + 1); break;
    case Action::PageUp: plSel_ = std::max<long long>(0, plSel_ - page); break;
    case Action::PageDown: plSel_ = std::min<long long>(std::max<long long>(0, n - 1), plSel_ + page); break;
    case Action::Left:
        if (view.playlists->playlistCount() > 1 && !ev.repeat)
            actions.selectPlaylist((ai + view.playlists->playlistCount() - 1) % view.playlists->playlistCount());
        break;
    case Action::Right:
        if (view.playlists->playlistCount() > 1 && !ev.repeat)
            actions.selectPlaylist((ai + 1) % view.playlists->playlistCount());
        break;
    case Action::Confirm:
        if (ev.repeat) break;
        if (n == 0) openPicker(BrowserMode::AddFiles, view, actions, nav_ && nav_->lastInputWasPad());
        else actions.playEntry(sel);
        break;
    case Action::Delete: // klawiatura: od razu (wpis, nie plik); pad (X) pyta o potwierdzenie
        if (n > 0 && !ev.repeat) actions.removeEntry(sel);
        break;
    case Action::ToggleSolo: // pad X
        if (n > 0 && !ev.repeat) openDialog(DlgKind::DeleteEntry, sel);
        break;
    case Action::Menu: // pad Y
        if (n > 0 && !ev.repeat) openDialog(DlgKind::EntryMenu, sel);
        break;
    case Action::MoveUp:
        if (sel > 0 && n > 0) { actions.moveEntry(sel, sel - 1); --plSel_; }
        break;
    case Action::MoveDown:
        if (n > 0 && sel + 1 < static_cast<std::size_t>(n)) { actions.moveEntry(sel, sel + 1); ++plSel_; }
        break;
    default: break;
    }
}

void PlayerScreen::drawPlaylist(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                                float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##playlist", x, y, w, h)) { ImGui::End(); return; }
    const bool compact = view.settings && (view.settings->ui.layout == settings::UiLayout::Compact ||
                                           view.settings->ui.layout == settings::UiLayout::PianoRoll);
    const float baseLh = ImGui::GetTextLineHeight(); // przed zmiana skali czcionki: geometria kolumn nie zalezy od fontScalePlaylist
    const float plScale = (view.settings && view.settings->ui.fontScalePlaylist > 0.0f)
                              ? view.settings->ui.fontScalePlaylist
                              : (compact ? CompactLayoutConfig::FONT_SCALE : 1.0f);
    // Blok wewnatrz okna: PopFont() MUSI wykonac sie PRZED ImGui::End() (w tym przy wczesnych return).
    {
    struct FontGuard {
        bool pushed = false;
        explicit FontGuard(float scale)
        {
            if (std::fabs(scale - 1.0f) > 0.005f) {
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
                pushed = true;
            }
        }
        ~FontGuard() { if (pushed) ImGui::PopFont(); }
    } fontGuard(plScale);
    if (clickedInside()) nav.setFocus(Panel::Playlist);
    pGrid_.begin();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool focused = nav.focus() == Panel::Playlist;
    const ImGuiIO& io = ImGui::GetIO();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();

    std::size_t ai = 0;
    const playlist::Playlist* pl = activeList(view, &ai);
    const std::size_t listCount = view.playlists ? view.playlists->playlistCount() : 0;
    const long long n = pl ? static_cast<long long>(pl->entries.size()) : 0;

    char title[160];
    if (pl) std::snprintf(title, sizeof title, "%s  %lld", tr(Str::PanelPlaylist), n);
    else std::snprintf(title, sizeof title, "%s", tr(Str::PanelPlaylist));
    const float bar = drawFrame(dl, title, focused);
    // Przycisk filtra [F] / [X] po prawej stronie paska tytulu panelu.
    const char* fLbl = plFilterOpen_ ? "X" : "F";
    const float fBtnW = ImGui::CalcTextSize("F").x + 10.0f * dpi;
    const ImVec2 fBtnA(wp.x + w - fBtnW - 4.0f * dpi, wp.y + dpi), fBtnB(wp.x + w - 4.0f * dpi, wp.y + bar - dpi);
    const bool fBtnHov = ImGui::IsMouseHoveringRect(fBtnA, fBtnB);
    dl->AddRectFilled(fBtnA, fBtnB, col32(plFilterOpen_ ? withAlpha(p.accent, 0.25f) : (fBtnHov ? p.gridBeat : p.panel)));
    dl->AddRect(fBtnA, fBtnB, col32(plFilterOpen_ ? p.accent : (fBtnHov ? p.focusBorder : p.border)));
    dl->AddText(ImVec2(fBtnA.x + (fBtnW - ImGui::CalcTextSize(fLbl).x) * 0.5f, wp.y + 2.0f * dpi),
                col32(plFilterOpen_ || fBtnHov ? p.accent : p.text), fLbl);
    if (fBtnHov) {
        ImGui::SetTooltip("%s", tr(Str::FilterTip));
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            plFilterOpen_ = !plFilterOpen_;
            if (plFilterOpen_) plFilterFocus_ = true;
            else plFilterBuf_[0] = '\0';
        }
    }
    if (focused) {
        const char* hint = tr(Str::PlHint);
        const float hw = ImGui::CalcTextSize(hint).x;
        if (hw + ImGui::CalcTextSize(title).x + fBtnW + lh * 4.0f < w)
            dl->AddText(ImVec2(fBtnA.x - hw - 8.0f * dpi, wp.y + 2.0f * dpi), col32(p.text), hint);
    }

    // Opcjonalny pasek filtra (Ctrl+F) nad trescia panelu (filtruje katalog i playliste naraz).
    float filterBarH = 0.0f;
    if (plFilterOpen_) {
        filterBarH = lh + 6.0f * dpi;
        const float fy = wp.y + bar + 2.0f * dpi;
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 4.0f * dpi, fy));
        ImGui::SetNextItemWidth(std::max(40.0f, w - 8.0f * dpi));
        if (plFilterFocus_) {
            ImGui::SetKeyboardFocusHere();
            plFilterFocus_ = false;
        }
        ImGui::InputTextWithHint("##plfilter", tr(Str::FilterPlaceholder), plFilterBuf_, sizeof(plFilterBuf_));
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            plFilterBuf_[0] = '\0';
            plFilterOpen_ = false;
        }
    }

    // W ukladzie Compact (gorny pas): [Foldery ~36%] | [Utwory z katalogu ~32%] | [Wlasciwa playlista ~32%].
    // W ukladzie Classic: zakladki [Katalog] | [Playlista].
    const bool sideBySide = compact && w >= baseLh * 24.0f;
    const bool hasLists = pl != nullptr;
    auto viaPad = [&] { return navActivated_ && nav.lastInputWasPad(); };
    const float bodyTop = wp.y + bar + 2.0f * dpi + filterBarH;
    const float listBottom = wp.y + h - 3.0f * dpi;
    const float bodyH = std::max(1.0f, listBottom - bodyTop);
    bool hoverSubPane = false;
    float lx0 = wp.x + 2.0f * dpi;
    float listTop = bodyTop;

    if (sideBySide) {
        const float innerX = wp.x + 3.0f * dpi;
        const float innerW = std::max(1.0f, w - 6.0f * dpi);
        const float foldersW = std::floor(innerW * 0.36f);
        const float folderTracksW = std::floor(innerW * 0.32f);
        const float plColX = innerX + foldersW + folderTracksW + 6.0f * dpi;
        const float plColW = std::max(1.0f, (wp.x + w - 3.0f * dpi) - plColX);

        // Kolumna 1: Foldery
        if (foldersW >= lh * 6.0f && bodyH >= lh * 3.0f) {
            if (ImGui::IsMouseHoveringRect(ImVec2(innerX, bodyTop), ImVec2(innerX + foldersW, listBottom)))
                hoverSubPane = true;
            drawQuickFolders(nav, view, actions, innerX, bodyTop, foldersW - 2.0f * dpi, bodyH);
        }
        const float sep1X = innerX + foldersW + dpi;
        dl->AddLine(ImVec2(sep1X, bodyTop), ImVec2(sep1X, listBottom), col32(p.border));

        // Kolumna 2: Utwory z zaznaczonego katalogu (odtwarzanie bezposrednie + prawy klik -> dodaj do playlisty)
        const float ftX = sep1X + 2.0f * dpi;
        if (folderTracksW >= lh * 6.0f && bodyH >= lh * 3.0f) {
            if (ImGui::IsMouseHoveringRect(ImVec2(ftX, bodyTop), ImVec2(ftX + folderTracksW, listBottom)))
                hoverSubPane = true;
            drawFolderTracks(nav, view, actions, ftX, bodyTop, folderTracksW - 2.0f * dpi, bodyH);
        }
        const float sep2X = ftX + folderTracksW + dpi;
        dl->AddLine(ImVec2(sep2X, bodyTop), ImVec2(sep2X, listBottom), col32(p.border));

        // Kolumna 3: Wlasciwa playlista (czytelny naglowek + rowna, estetyczna siatka 2 rzedow przyciskow + lista)
        const bool plActiveSource = view.playbackSource == PlaybackSource::Playlist;
        const float plHdrH = std::max(lh * 1.48f, lh + 6.0f * dpi);
        dl->AddRectFilled(ImVec2(plColX, bodyTop), ImVec2(plColX + plColW, bodyTop + plHdrH),
                          col32(plActiveSource ? p.focusHeader : p.panelHeader));
        dl->AddRect(ImVec2(plColX, bodyTop), ImVec2(plColX + plColW, listBottom),
                    col32(plActiveSource ? p.accent : p.border));

        ImFont* font = ImGui::GetFont();
        const float baseFontSize = ImGui::GetFontSize();
        const float hdrFontSize = baseFontSize * 1.12f;
        const float btnFontSize = baseFontSize * 1.04f;
        const float gapX = 3.0f * dpi;
        const float gapY = 3.0f * dpi;
        const float gx0 = plColX + 3.0f * dpi;
        const float gx1 = plColX + plColW - 3.0f * dpi;
        const float gw = std::max(1.0f, gx1 - gx0);

        auto gridBtn = [&](int r, int c, ImVec2 a, ImVec2 b, const std::string& label, float fsize,
                           bool enabled, bool active = false, const char* tip = nullptr) {
            pGrid_.reg(r, c);
            const bool ring = ringAt(pGrid_, focused, r, c);
            const bool hover = enabled && ImGui::IsMouseHoveringRect(a, b);
            dl->AddRectFilled(a, b, col32(active ? withAlpha(p.accent, 0.25f) : (hover ? p.gridBeat : p.panelHeader)));
            dl->AddRect(a, b, col32(hover ? p.focusBorder : (active ? p.accent : p.border)));
            const ImVec2 ts = font->CalcTextSizeA(fsize, FLT_MAX, 0.0f, label.c_str());
            dl->PushClipRect(a, b, true);
            const float tx = a.x + std::max(3.0f * dpi, (b.x - a.x - ts.x) * 0.5f);
            const float ty = a.y + (b.y - a.y - ts.y) * 0.5f;
            dl->AddText(font, fsize, ImVec2(tx, ty),
                        col32(!enabled ? withAlpha(p.textDim, 0.45f) : (active || hover ? p.accent : p.text)),
                        label.c_str());
            dl->PopClipRect();
            if (ring) drawFocusRing(dl, a, b, dpi);
            if (hover && tip) ImGui::SetTooltip("%s", tip);
            const bool clicked = hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            const bool act = enabled && activatedAt(pGrid_, focused, r, c);
            navActivated_ = !clicked && act;
            return clicked || act;
        };

        // Naglowek wlasciwej playlisty: [<] [  1/N Nazwa  ] [>]
        {
            const float arrowW = std::clamp(plHdrH * 1.15f, lh * 1.6f, gw * 0.14f);
            if (gridBtn(0, 0, ImVec2(gx0, bodyTop + dpi), ImVec2(gx0 + arrowW, bodyTop + plHdrH - dpi),
                        "<", hdrFontSize, listCount > 1, false, tr(Str::PlPrevList))) {
                nav.setFocus(Panel::Playlist);
                actions.selectPlaylist((ai + listCount - 1) % listCount);
            }
            const ImVec2 na(gx0 + arrowW + gapX, bodyTop + dpi);
            const ImVec2 nb(gx1 - arrowW - gapX, bodyTop + plHdrH - dpi);
            const bool hovName = listCount > 1 && ImGui::IsMouseHoveringRect(na, nb);
            dl->AddRectFilled(na, nb, col32(hovName ? p.gridBeat : p.panel));
            dl->AddRect(na, nb, col32(hovName ? p.focusBorder : p.border));
            std::string nm = hasLists ? sanitizeForDisplay(pl->name) : std::string("-");
            char pos[32];
            std::snprintf(pos, sizeof pos, "%zu/%zu  ", hasLists ? ai + 1 : 0, listCount);
            const std::string full = std::string(pos) + nm;
            const ImVec2 ts = font->CalcTextSizeA(hdrFontSize, FLT_MAX, 0.0f, full.c_str());
            dl->PushClipRect(ImVec2(na.x + 4.0f * dpi, na.y), ImVec2(nb.x - 4.0f * dpi, nb.y), true);
            const float tx = na.x + std::max(4.0f * dpi, (nb.x - na.x - ts.x) * 0.5f);
            const float ty = na.y + (nb.y - na.y - ts.y) * 0.5f;
            dl->AddText(font, hdrFontSize, ImVec2(tx, ty), col32(plActiveSource || hovName ? p.accent : p.text), full.c_str());
            dl->PopClipRect();
            if (hovName) {
                ImGui::SetTooltip("%s", tr(Str::DlgSelectList));
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    nav.setFocus(Panel::Playlist);
                    openDialog(DlgKind::SelectPlaylist, ai, {}, ImVec2(na.x, nb.y + 2.0f * dpi));
                    dlg_.sel = static_cast<int>(ai);
                }
            }
            if (gridBtn(0, 1, ImVec2(gx1 - arrowW, bodyTop + dpi), ImVec2(gx1, bodyTop + plHdrH - dpi),
                        ">", hdrFontSize, listCount > 1, false, tr(Str::PlNextList))) {
                nav.setFocus(Panel::Playlist);
                actions.selectPlaylist((ai + 1) % listCount);
            }
        }

        // 2 estetyczne, rowne wiersze przyciskow na cala szerokosc kolumny playlisty.
        const float btnRowH = std::max(lh * 1.42f, lh + 5.0f * dpi);
        float ry = bodyTop + plHdrH + gapY;
        // Wiersz 1: [+] [Nazwa] [Wyczysc] [Usun] [M3U wej.] [M3U wyj.]
        {
            const float plusW = std::clamp(btnRowH * 1.25f, lh * 1.6f, gw * 0.12f);
            const float remW = std::max(1.0f, gw - plusW - 5.0f * gapX);
            const float w5 = remW / 5.0f;
            float cx = gx0;
            if (gridBtn(0, 2, ImVec2(cx, ry), ImVec2(cx + plusW, ry + btnRowH), "+", btnFontSize,
                        hasLists, false, tr(Str::PlNew))) {
                nav.setFocus(Panel::Playlist);
                char nm[96];
                std::snprintf(nm, sizeof nm, "%s %zu", tr(Str::DefaultListName), listCount + 1);
                openDialog(DlgKind::NewList, 0, nm);
            }
            cx += plusW + gapX;
            if (gridBtn(0, 3, ImVec2(cx, ry), ImVec2(cx + w5, ry + btnRowH), tr(Str::PlRename), btnFontSize, hasLists)) {
                nav.setFocus(Panel::Playlist);
                openDialog(DlgKind::RenameList, ai, pl->name);
            }
            cx += w5 + gapX;
            if (gridBtn(0, 4, ImVec2(cx, ry), ImVec2(cx + w5, ry + btnRowH), tr(Str::PlClear), btnFontSize, n > 0)) {
                nav.setFocus(Panel::Playlist);
                openDialog(DlgKind::ClearList, ai);
            }
            cx += w5 + gapX;
            if (gridBtn(0, 5, ImVec2(cx, ry), ImVec2(cx + w5, ry + btnRowH), tr(Str::PlDelete), btnFontSize, listCount > 1)) {
                nav.setFocus(Panel::Playlist);
                openDialog(DlgKind::DeleteList, ai);
            }
            cx += w5 + gapX;
            if (gridBtn(1, 4, ImVec2(cx, ry), ImVec2(cx + w5, ry + btnRowH), tr(Str::PlImport), btnFontSize, hasLists)) {
                nav.setFocus(Panel::Playlist);
                openPicker(BrowserMode::ImportM3u, view, actions, viaPad());
            }
            cx += w5 + gapX;
            if (gridBtn(1, 5, ImVec2(cx, ry), ImVec2(gx1, ry + btnRowH), tr(Str::PlExport), btnFontSize, n > 0)) {
                nav.setFocus(Panel::Playlist);
                openPicker(BrowserMode::ExportM3u, view, actions, viaPad());
            }
        }
        // Wiersz 2: [Losuj] [Powtarzaj: ...] [+ Pliki] [+ Folder]
        ry += btnRowH + gapY;
        {
            const float availW = std::max(1.0f, gw - 3.0f * gapX);
            const float wShuf = availW * 0.23f;
            const float wRep = availW * 0.33f;
            const float wAdd = availW * 0.22f;
            float cx = gx0;
            if (gridBtn(1, 0, ImVec2(cx, ry), ImVec2(cx + wShuf, ry + btnRowH), tr(Str::PlShuffle), btnFontSize, n > 1)) {
                nav.setFocus(Panel::Playlist);
                actions.shufflePlaylist();
            }
            cx += wShuf + gapX;
            {
                using playlist::RepeatMode;
                const Str rs = view.repeat == RepeatMode::Off ? Str::PlRepeatOff
                               : view.repeat == RepeatMode::One ? Str::PlRepeatOne : Str::PlRepeatAll;
                if (gridBtn(1, 1, ImVec2(cx, ry), ImVec2(cx + wRep, ry + btnRowH), tr(rs), btnFontSize,
                            true, view.repeat != RepeatMode::Off, tr(Str::PlRepeatTip))) {
                    nav.setFocus(Panel::Playlist);
                    actions.setRepeat(view.repeat == RepeatMode::Off ? RepeatMode::All
                                      : view.repeat == RepeatMode::All ? RepeatMode::One : RepeatMode::Off);
                }
            }
            cx += wRep + gapX;
            if (gridBtn(1, 2, ImVec2(cx, ry), ImVec2(cx + wAdd, ry + btnRowH), tr(Str::PlAddFiles), btnFontSize,
                        hasLists, false, tr(Str::BtnOpen))) {
                nav.setFocus(Panel::Playlist);
                openPicker(BrowserMode::AddFiles, view, actions, viaPad());
            }
            cx += wAdd + gapX;
            if (gridBtn(1, 3, ImVec2(cx, ry), ImVec2(gx1, ry + btnRowH), tr(Str::PlAddFolder), btnFontSize, hasLists)) {
                nav.setFocus(Panel::Playlist);
                openPicker(BrowserMode::AddFolder, view, actions, viaPad());
            }
        }
        ry += btnRowH + gapY;
        if (view.scan.active) {
            char sb[128];
            std::snprintf(sb, sizeof sb, tr(Str::PlScanning), static_cast<unsigned long long>(view.scan.files),
                          static_cast<unsigned long long>(view.scan.dirs));
            const float cancelW = std::min(gw * 0.32f, lh * 6.0f);
            clippedText(dl, gx0, gx1 - cancelW - gapX, ry + (btnRowH - lh) * 0.5f, col32(p.notice), sb);
            if (gridBtn(1, 6, ImVec2(gx1 - cancelW, ry), ImVec2(gx1, ry + btnRowH), tr(Str::PlCancel), btnFontSize, true))
                actions.cancelScan();
            ry += btnRowH + gapY;
        }
        dl->AddLine(ImVec2(plColX + dpi, ry - dpi), ImVec2(plColX + plColW - dpi, ry - dpi), col32(p.border));
        lx0 = plColX + 2.0f * dpi;
        listTop = ry + dpi;
    } else {
        // Uklad Classic: przelacznik [Katalog] | [Playlista] na gorze panelu.
        const float tabH = lh + 4.0f * dpi;
        const float tabW = (w - 10.0f * dpi) * 0.5f;
        const ImVec2 t1a(wp.x + 4.0f * dpi, bodyTop), t1b(wp.x + 4.0f * dpi + tabW, bodyTop + tabH);
        const ImVec2 t2a(t1b.x + 2.0f * dpi, bodyTop), t2b(wp.x + w - 4.0f * dpi, bodyTop + tabH);
        auto drawTab = [&](ImVec2 a, ImVec2 b, const char* lbl, bool active) {
            const bool hov = ImGui::IsMouseHoveringRect(a, b);
            dl->AddRectFilled(a, b, col32(active ? withAlpha(p.accent, 0.24f) : (hov ? p.gridBeat : p.panelHeader)));
            dl->AddRect(a, b, col32(active ? p.accent : (hov ? p.focusBorder : p.border)));
            const ImVec2 ts = ImGui::CalcTextSize(lbl);
            dl->AddText(ImVec2(a.x + std::max(4.0f * dpi, (b.x - a.x - ts.x) * 0.5f), a.y + 2.0f * dpi),
                        col32(active || hov ? p.accent : p.text), lbl);
            return hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        };
        if (drawTab(t1a, t1b, tr(Str::TabPlaylist), !classicShowFolders_)) { nav.setFocus(Panel::Playlist); classicShowFolders_ = false; }
        if (drawTab(t2a, t2b, tr(Str::TabFolderBrowser), classicShowFolders_)) { nav.setFocus(Panel::Playlist); classicShowFolders_ = true; }

        if (classicShowFolders_) {
            const float fTop = bodyTop + tabH + 3.0f * dpi;
            const float availH = std::max(1.0f, listBottom - fTop);
            const float fldH = std::floor(availH * 0.42f);
            drawQuickFolders(nav, view, actions, wp.x + 3.0f * dpi, fTop, w - 6.0f * dpi, fldH - 2.0f * dpi);
            drawFolderTracks(nav, view, actions, wp.x + 3.0f * dpi, fTop + fldH + 2.0f * dpi, w - 6.0f * dpi,
                             std::max(1.0f, availH - fldH - 2.0f * dpi));
            pGrid_.reg(2, 0);
            pGrid_.end();
            fontGuard.~FontGuard();
            fontGuard.pushed = false;
            ImGui::End();
            return;
        }

        const float btnH = lh + 4.0f * dpi;
        ButtonFlow flow;
        flow.dl = dl;
        flow.x0 = wp.x + 4.0f * dpi;
        flow.right = wp.x + w - 4.0f * dpi;
        flow.cx = flow.x0;
        flow.cy = bodyTop + tabH + 3.0f * dpi;
        flow.h = btnH;
        flow.dpi = dpi;
        // Przycisk panelu: mysz albo potwierdzenie padem/klawiatura na zaznaczonym elemencie mapy fokusu.
        auto btn = [&](int r, int c, const std::string& label, bool enabled, bool active = false, const char* tip = nullptr) {
            pGrid_.reg(r, c);
            const bool ring = ringAt(pGrid_, focused, r, c);
            const bool clicked = flow.button(label, enabled, active, tip, ring);
            const bool act = enabled && activatedAt(pGrid_, focused, r, c);
            navActivated_ = !clicked && act;   // pad -> wbudowana przegladarka, mysz/klawiatura -> okno systemowe
            return clicked || act;
        };
        if (btn(0, 0, "<", listCount > 1, false, tr(Str::PlPrevList))) {
            nav.setFocus(Panel::Playlist);
            actions.selectPlaylist((ai + listCount - 1) % listCount);
        }
        {
            std::string nm = hasLists ? sanitizeForDisplay(pl->name) : std::string("-");
            char pos[24];
            std::snprintf(pos, sizeof pos, "%zu/%zu ", hasLists ? ai + 1 : 0, listCount);
            flow.text(std::string(pos) + nm, w * 0.42f, col32(p.accent));
        }
        if (btn(0, 1, ">", listCount > 1, false, tr(Str::PlNextList))) {
            nav.setFocus(Panel::Playlist);
            actions.selectPlaylist((ai + 1) % listCount);
        }
        if (btn(0, 2, "+", hasLists, false, tr(Str::PlNew))) {
            nav.setFocus(Panel::Playlist);
            char nm[96];
            std::snprintf(nm, sizeof nm, "%s %zu", tr(Str::DefaultListName), listCount + 1);
            openDialog(DlgKind::NewList, 0, nm);
        }
        if (btn(0, 3, tr(Str::PlRename), hasLists)) {
            nav.setFocus(Panel::Playlist);
            openDialog(DlgKind::RenameList, ai, pl->name);
        }
        if (btn(0, 4, tr(Str::PlClear), n > 0)) {
            nav.setFocus(Panel::Playlist);
            openDialog(DlgKind::ClearList, ai);
        }
        if (btn(0, 5, tr(Str::PlDelete), listCount > 1)) {
            nav.setFocus(Panel::Playlist);
            openDialog(DlgKind::DeleteList, ai);
        }
        flow.newline();
        if (btn(1, 0, tr(Str::PlShuffle), n > 1)) { nav.setFocus(Panel::Playlist); actions.shufflePlaylist(); }
        {
            using playlist::RepeatMode;
            const Str rs = view.repeat == RepeatMode::Off ? Str::PlRepeatOff
                           : view.repeat == RepeatMode::One ? Str::PlRepeatOne : Str::PlRepeatAll;
            if (btn(1, 1, tr(rs), true, view.repeat != RepeatMode::Off, tr(Str::PlRepeatTip))) {
                nav.setFocus(Panel::Playlist);
                actions.setRepeat(view.repeat == RepeatMode::Off ? RepeatMode::All
                                  : view.repeat == RepeatMode::All ? RepeatMode::One : RepeatMode::Off);
            }
        }
        if (btn(1, 2, tr(Str::PlAddFiles), hasLists, false, tr(Str::BtnOpen))) { nav.setFocus(Panel::Playlist); openPicker(BrowserMode::AddFiles, view, actions, viaPad()); }
        if (btn(1, 3, tr(Str::PlAddFolder), hasLists)) { nav.setFocus(Panel::Playlist); openPicker(BrowserMode::AddFolder, view, actions, viaPad()); }
        if (btn(1, 4, tr(Str::PlImport), hasLists)) { nav.setFocus(Panel::Playlist); openPicker(BrowserMode::ImportM3u, view, actions, viaPad()); }
        if (btn(1, 5, tr(Str::PlExport), n > 0)) { nav.setFocus(Panel::Playlist); openPicker(BrowserMode::ExportM3u, view, actions, viaPad()); }
        if (view.scan.active) {
            flow.newline();
            char sb[128];
            std::snprintf(sb, sizeof sb, tr(Str::PlScanning), static_cast<unsigned long long>(view.scan.files),
                          static_cast<unsigned long long>(view.scan.dirs));
            flow.text(sb, w * 0.7f, col32(p.notice));
            if (btn(1, 6, tr(Str::PlCancel), true)) actions.cancelScan();
        }
        listTop = flow.bottom() + 4.0f * dpi;
    }
    pGrid_.reg(2, 0);
    const bool listActive = focused && pGrid_.row == 2;
    const float rowH = lh + 2.0f * dpi;
    plVisible_ = std::max(1, static_cast<int>((listBottom - listTop) / rowH));
    const float lx1 = wp.x + w - 6.0f * dpi;

    if (!pl || n == 0) {
        const char* msg = view.playlistsLoading ? tr(Str::PlLoadingLists) : tr(Str::PlEmpty);
        clippedText(dl, lx0 + 4.0f * dpi, lx1, listTop + dpi, col32(p.textDim), msg);
        if (!pl) { plSel_ = 0; }
        pGrid_.end();
        fontGuard.~FontGuard();
        fontGuard.pushed = false;
        ImGui::End();
        return;
    }

    // Zmiana playlisty lub biezacego wpisu: selekcja podaza za kursorem odtwarzania.
    bool revealSel = false;
    if (plLastList_ != ai) {
        plLastList_ = ai;
        plLastCursor_ = -2;
        plScroll_ = 0;
        plScrollTarget_ = 0.0f;
        plScrollSmooth_ = 0.0f;
        plScrollInit_ = false;
        plSel_ = std::max<long long>(0, pl->cursor);
        revealSel = true;
    }
    if (pl->cursor != plLastCursor_) {
        plLastCursor_ = pl->cursor;
        if (pl->cursor >= 0) {
            plSel_ = pl->cursor;
            revealSel = true;
        }
    }
    plSel_ = std::clamp<long long>(plSel_, 0, n - 1);
    if (plSel_ != plLastSel_) {
        plLastSel_ = plSel_;
        revealSel = true;
    }
    const int maxScroll = static_cast<int>(std::max<long long>(0, n - plVisible_));
    if (revealSel) {
        if (plSel_ < plScroll_) {
            plScroll_ = static_cast<int>(plSel_);
            plScrollTarget_ = static_cast<float>(plScroll_);
        }
        if (plSel_ >= plScroll_ + plVisible_) {
            plScroll_ = static_cast<int>(plSel_) - plVisible_ + 1;
            plScrollTarget_ = static_cast<float>(plScroll_);
        }
    }
    if (ImGui::IsWindowHovered() && !hoverSubPane && io.MouseWheel != 0.0f) {
        plScrollTarget_ -= io.MouseWheel;
    }
    plScrollTarget_ = std::clamp(plScrollTarget_, 0.0f, static_cast<float>(maxScroll));
    plScroll_ = static_cast<int>(std::lround(plScrollTarget_));
    const float pDt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    if (!plScrollInit_ || pDt <= 0.0f) {
        plScrollSmooth_ = plScrollTarget_;
        plScrollInit_ = true;
    } else {
        if (isTouchScreen()) {
            plScrollSmooth_ = plScrollTarget_;
        } else {
            const float alpha = 1.0f - std::exp(-pDt * 10.0f);
            plScrollSmooth_ += (plScrollTarget_ - plScrollSmooth_) * alpha;
            if (std::fabs(plScrollTarget_ - plScrollSmooth_) < 0.005f)
                plScrollSmooth_ = plScrollTarget_;
        }
    }
    plScrollSmooth_ = std::clamp(plScrollSmooth_, 0.0f, static_cast<float>(maxScroll));

    const format::Gd3Language gl = jp(view) ? format::Gd3Language::Jp : format::Gd3Language::En;
    const std::string plFilterNeedle = lowerAscii(std::string(plFilterBuf_));
    std::vector<long long> plVisIndices;
    if (!plFilterNeedle.empty()) {
        plVisIndices.reserve(static_cast<std::size_t>(n));
        for (long long i = 0; i < n; ++i) {
            const playlist::Entry& e = pl->entries[static_cast<std::size_t>(i)];
            const std::string t = entryTitle(e, view.meta, gl);
            if (containsNoCase(t, plFilterNeedle) || containsNoCase(pathToUtf8Str(e.path.filename()), plFilterNeedle))
                plVisIndices.push_back(i);
        }
    }
    const long long shownCount = plFilterNeedle.empty() ? n : static_cast<long long>(plVisIndices.size());
    const float numW = ImGui::CalcTextSize(n >= 1000 ? "0000" : "000").x + 6.0f * dpi;
    const float lenW = ImGui::CalcTextSize("00:00").x + 8.0f * dpi;
    const int firstRow = std::max(0, static_cast<int>(std::floor(plScrollSmooth_)));
    const float subRowPx = (plScrollSmooth_ - static_cast<float>(firstRow)) * rowH;
    int hoverRow = -1;
    dl->PushClipRect(ImVec2(lx0, listTop), ImVec2(lx1, listBottom), true);
    for (int r = 0; r <= plVisible_ + 1; ++r) {
        const long long vi = static_cast<long long>(firstRow) + r;
        if (vi >= shownCount) break;
        const long long i = plFilterNeedle.empty() ? vi : plVisIndices[static_cast<std::size_t>(vi)];
        const float ry = listTop + static_cast<float>(r) * rowH - subRowPx;
        if (ry + rowH < listTop || ry > listBottom) continue;
        const ImVec2 a(lx0, ry), b(lx1, ry + rowH);
        const bool inClip = io.MousePos.y >= listTop && io.MousePos.y <= listBottom;
        const bool hover = inClip && ImGui::IsMouseHoveringRect(a, b);
        if (hover) hoverRow = static_cast<int>(i);
        const bool isSel = i == plSel_;
        const bool isCur = i == pl->cursor && view.playbackSource == PlaybackSource::Playlist;
        if (isSel) dl->AddRectFilled(a, b, col32(listActive ? p.cursorCell : p.gridBar));
        else if (hover) dl->AddRectFilled(a, b, col32(p.gridBeat));
        const ImU32 tc = col32(isSel && listActive ? p.cursorText : (isCur ? p.playing : p.text));
        const playlist::Entry& e = pl->entries[static_cast<std::size_t>(i)];
        char num[16];
        std::snprintf(num, sizeof num, "%c%lld", isCur ? '>' : ' ', i + 1);
        clippedText(dl, a.x + 3.0f * dpi, a.x + 3.0f * dpi + numW, ry + dpi, tc, num);
        const std::uint64_t ms = entryDurationMs(e, view.meta);
        char len[16] = "--:--";
        if (ms > 0) std::snprintf(len, sizeof len, "%s", formatTime(static_cast<double>(ms) / 1000.0).c_str());
        const float lw = ImGui::CalcTextSize(len).x;
        dl->AddText(ImVec2(b.x - lw - 4.0f * dpi, ry + dpi), tc, len);
        const std::string t = entryTitle(e, view.meta, gl);
        clippedText(dl, a.x + 3.0f * dpi + numW, b.x - lenW, ry + dpi, tc, t.c_str());
    }
    dl->PopClipRect();
    if (maxScroll > 0) {
        const float th = listBottom - listTop;
        const float bh = std::max(8.0f * dpi, th * plVisible_ / static_cast<float>(n));
        const float by = listTop + (th - bh) * plScrollSmooth_ / static_cast<float>(maxScroll);
        dl->AddRectFilled(ImVec2(wp.x + w - 4.0f * dpi, by), ImVec2(wp.x + w - 2.0f * dpi, by + bh), col32(p.border));
    }

    // ---- mysz: wybor, dwuklik = odtworz, prawy = menu, przeciaganie = przenies; dotyk: tap (release bez scrolla) = odtworz ----
    const bool isTouch = isTouchScreen();
    if (hoverRow >= 0 && !isTouch && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        nav.setFocus(Panel::Playlist);
        plSel_ = hoverRow;
        dragFrom_ = hoverRow;
        dragging_ = false;
        dragStart_ = io.MousePos;
    }
    if (hoverRow >= 0 && (isTouch ? touchTapReleased(dpi) : ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))) {
        nav.setFocus(Panel::Playlist);
        plSel_ = hoverRow;
        actions.playEntry(static_cast<std::size_t>(hoverRow));
        dragFrom_ = -1;
    }
    if (hoverRow >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        nav.setFocus(Panel::Playlist);
        plSel_ = hoverRow;
        openDialog(DlgKind::EntryMenu, static_cast<std::size_t>(hoverRow), {}, io.MousePos);
        dragFrom_ = -1;
    }
    if (dragFrom_ >= 0) {
        if (!io.MouseDown[0]) {
            if (dragging_ && hoverRow >= 0 && hoverRow != dragFrom_) {
                actions.moveEntry(static_cast<std::size_t>(dragFrom_), static_cast<std::size_t>(hoverRow));
                plSel_ = hoverRow;
            }
            dragFrom_ = -1;
            dragging_ = false;
        } else {
            const float dy = io.MousePos.y - dragStart_.y;
            if (std::abs(dy) > 4.0f * dpi) dragging_ = true;
            if (dragging_) { // przeciaganie przy krawedzi przewija liste
                if (io.MousePos.y < listTop) {
                    plScrollTarget_ = std::max(0.0f, plScrollTarget_ - 0.5f);
                    plScroll_ = static_cast<int>(std::lround(plScrollTarget_));
                } else if (io.MousePos.y > listBottom) {
                    plScrollTarget_ = std::min(static_cast<float>(maxScroll), plScrollTarget_ + 0.5f);
                    plScroll_ = static_cast<int>(std::lround(plScrollTarget_));
                }
                if (hoverRow >= 0) {
                    const float ly = listTop + static_cast<float>(hoverRow - plScroll_) * rowH;
                    const float lineY = hoverRow > dragFrom_ ? ly + rowH : ly;
                    dl->AddLine(ImVec2(lx0, lineY), ImVec2(lx1, lineY), col32(p.accent), 2.0f * dpi);
                }
            }
        }
    }
    pGrid_.end();
    } // ~FontGuard -> PopFont() przed ImGui::End()
    ImGui::End();
}

} // namespace vgmplay::ui
