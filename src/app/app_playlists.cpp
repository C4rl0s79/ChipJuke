// AppController: playlisty, ustawienia, sesja, import/eksport M3U, skan folderow, metadane.
// Wszystko na watku UI; operacje na dysku zleca IoWorker (osobny watek), skan folderu - ScanJob.
#include "app_controller.h"

#include "vgmplay_ui/file_browser.h"
#include "vgmplay_ui/pattern_view.h"
#include "vgmplay_ui/strings.h"

#include <algorithm>
#include <cwctype>
#include <random>
#include <set>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace vgmplay::app {
namespace fs = std::filesystem;
namespace {

constexpr auto kNoticeLife = std::chrono::seconds(10);
constexpr auto kSessionTick = std::chrono::seconds(30);
constexpr std::size_t kMaxDetails = 12;

std::string u8(const fs::path& p)
{
    const auto s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

bool isSupportedMusicFile(const fs::path& p)
{
    return format::isSupportedExtension(p);
}

template <class... A>
std::string fmt(const char* f, A... a)
{
    char b[1024];
    std::snprintf(b, sizeof b, f, a...);
    return b;
}

std::string truncUtf8(std::string s, std::size_t maxBytes)
{
    if (s.size() <= maxBytes) return s;
    s.resize(maxBytes);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u) s.pop_back();
    if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xC0u) s.pop_back();
    return s;
}

std::string trim(const std::string& s)
{
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string lowerExt(const fs::path& p)
{
    std::string e = u8(p.extension());
    for (char& c : e) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return e;
}

std::string safePlaylistName(const fs::path& p, const char* fallback)
{
    std::string s = p.filename().empty() ? u8(p) : u8(p.filename());
    s = trim(truncUtf8(s, 100));
    return s.empty() ? std::string(fallback) : s;
}

void deduplicateEntries(std::vector<playlist::Entry>& entries, const playlist::Playlist* existing)
{
    std::set<std::pair<std::wstring, std::uint16_t>> seen;
    if (existing) {
        for (const auto& e : existing->entries) seen.emplace(ui::pathKey(e.path), e.subtrack);
    }
    std::vector<playlist::Entry> out;
    out.reserve(entries.size());
    for (auto& e : entries) {
        if (seen.emplace(ui::pathKey(e.path), e.subtrack).second) out.push_back(std::move(e));
    }
    entries = std::move(out);
}

} // namespace

// ------------------------------------------------------------------ ustawienia

void AppController::loadSettingsAtStart()
{
    persist_ = !options_.settingsFile.empty();
    if (persist_) {
        std::error_code ec;
        const bool existed = std::filesystem::exists(options_.settingsFile, ec) && !ec;
        std::vector<Warning> warnings;
        auto r = settings::loadSettings(options_.settingsFile, &warnings, options_.allowNetworkPaths);
        if (r.ok()) {
            settings_ = std::move(r.value());
#if defined(_WIN32)
            if (!existed) {
                const LANGID lid = GetUserDefaultUILanguage();
                settings_.ui.language = (PRIMARYLANGID(lid) == LANG_POLISH) ? i18n::Language::Pl : i18n::Language::En;
            }
#endif
        } else {
            settingsBlocked_ = true;   // oryginal zostaje (kopia .bad); nie nadpisujemy bez wiedzy uzytkownika
            postNotice(ui::tr(ui::Str::NtSettingsBad),
                       {std::string("settings.json: ") + ui::errorCodeName(r.error().code) + " " + r.error().message},
                       true, true);
        }
        rowTicks_ = std::clamp<std::uint32_t>(settings_.ui.rowTicks, 64u, ui::kVgmTickRate);
    } else {
        settings_.ui.rowTicks = rowTicks_;
        settings_.playback.volume = volume_;
        if (options_.noAppDataNotice) postNotice(ui::tr(ui::Str::NtNoAppData), {}, true);
    }
    settings_.ui.rowTicks = rowTicks_;
    repeat_ = static_cast<playlist::RepeatMode>(settings_.playback.repeat);   // [E3] zapamietany tryb powtarzania
    volume_ = std::clamp(settings_.playback.volume, 0.0f, 1.0f);
    view_.patternRowTicks = rowTicks_;
}

void AppController::applyRuntimeSettings(const settings::Settings& old, bool initial)
{
    const settings::Settings& n = settings_;
    if (initial || n.playback.loopCount != old.playback.loopCount) send(engine::cmd::SetLoopCount{n.playback.loopCount});
    if (initial || n.playback.fadeMs != old.playback.fadeMs) send(engine::cmd::SetFade{n.playback.fadeMs});
    if (initial || n.playback.nonLoopEnd != old.playback.nonLoopEnd) send(engine::cmd::SetEndBehavior{n.playback.nonLoopEnd});
    if (initial || n.playback.cores != old.playback.cores) send(engine::cmd::SetCores{n.playback.cores});
    if (initial || n.playback.lpfMode != old.playback.lpfMode) send(engine::cmd::SetLpfMode{n.playback.lpfMode});
    if (initial || n.playback.hpfFilter != old.playback.hpfFilter) send(engine::cmd::SetHpfFilter{n.playback.hpfFilter});
    if (initial || n.playback.volume != old.playback.volume) {
        volume_ = std::clamp(n.playback.volume, 0.0f, 1.0f);
        view_.volume = volume_;
        send(engine::cmd::SetVolume{volume_});
    }
    if (!initial && n.ui.rowTicks != old.ui.rowTicks) setPatternRowTicks(n.ui.rowTicks);
    if (!initial && n.audio.device != old.audio.device) switchAudioDevice();   // [E3] ponowne otwarcie wyjscia
}

void AppController::applySettings(const settings::Settings& s)
{
    const settings::Settings old = settings_;
    settings::Settings n = s;
    n.session = old.session;   // sesje zapisuje kontroler
    n.playback.volume = std::clamp(n.playback.volume, 0.0f, 1.0f);
    n.playback.loopCount = std::min<std::uint32_t>(n.playback.loopCount, 99u);
    n.playback.fadeMs = std::min<std::uint32_t>(n.playback.fadeMs, 30000u);
    n.ui.rowTicks = std::clamp<std::uint32_t>(n.ui.rowTicks, 64u, ui::kVgmTickRate);
    settings_ = std::move(n);
    if (io_ && old.library.allowNetworkPaths != settings_.library.allowNetworkPaths)   // [E3-sec] od razu, bez restartu
        io_->setAllowNetworkPaths(options_.allowNetworkPaths || settings_.library.allowNetworkPaths);
    applyRuntimeSettings(old, false);
    markSettingsDirty();
}

settings::Settings AppController::settingsForSave() const
{
    settings::Settings s = settings_;
    if (!restoreActive_) {
        if (track_) {
            s.session.trackPath = u8(track_->path);
            s.session.trackSubtrack = track_->subtrack;
            const auto st = view_.transport.state;
            s.session.positionMs = st == engine::TransportState::Ended || view_.sampleRate == 0
                                       ? 0
                                       : view_.transport.audibleFrame * 1000 / view_.sampleRate;
        } else if (inflight_.empty()) {
            s.session = {};
        }
    }
    return s;
}

void AppController::markSettingsDirty()
{
    if (!persist_) return;
    settingsDirty_ = true;
    settingsDirtyAt_ = std::chrono::steady_clock::now();
}

void AppController::markPlaylistsDirty()
{
    if (!persist_) return;
    playlistsDirty_ = true;
    playlistsDirtyAt_ = std::chrono::steady_clock::now();
}

void AppController::flushPersistence(bool force)
{
    if (!io_ || !persist_) return;
    const auto now = std::chrono::steady_clock::now();
    const auto delay = std::chrono::milliseconds(options_.saveDelayMs);
    if (!force && view_.transport.state == engine::TransportState::Playing && lastSessionTick_.time_since_epoch().count() != 0 &&
        now - lastSessionTick_ >= kSessionTick) {
        lastSessionTick_ = now;
        markSettingsDirty();   // pozycja w utworze (sesja) - rzadko, nie co klatke
    }
    if (force || (settingsDirty_ && now - settingsDirtyAt_ >= delay)) {
        if (!settingsBlocked_) io_->saveSettings(settingsForSave());
        settingsDirty_ = false;
    }
    if (force || (playlistsDirty_ && now - playlistsDirtyAt_ >= delay)) {
        if (playlistsReady_ && !playlistsBlocked_) io_->savePlaylists(model_);
        playlistsDirty_ = false;
    }
}

// ------------------------------------------------------------------ komunikaty

void AppController::postNotice(std::string text, std::vector<std::string> details, bool error, bool needsAck)
{
    if (notice_ && notice_->needsAck) {   // nie gubimy pytania o potwierdzenie; kolejne trafia do szczegolow
        if (needsAck) {
            notice_->details.push_back(std::move(text));
            for (auto& d : details) notice_->details.push_back(std::move(d));
        }
        return;
    }
    if (details.size() > kMaxDetails) details.resize(kMaxDetails);
    ui::Notice n;
    n.text = std::move(text);
    n.details = std::move(details);
    n.error = error;
    n.needsAck = needsAck;
    n.serial = ++noticeSerial_;
    notice_ = std::move(n);
    noticeUntil_ = std::chrono::steady_clock::now() + kNoticeLife;
}

void AppController::dismissNotice()
{
    if (!notice_) return;
    if (notice_->needsAck) {   // uzytkownik wie o kopii .bak/.bad: zapis nowych danych dozwolony
        settingsBlocked_ = false;
        playlistsBlocked_ = false;
        markSettingsDirty();
        markPlaylistsDirty();
    }
    notice_.reset();
}

// ------------------------------------------------------------------ skrzynka (dowolny watek)

void AppController::postInbox(std::function<void()> fn)
{
    {
        std::lock_guard lock(inboxMutex_);
        inbox_.push_back(std::move(fn));
    }
    if (wake_) wake_();
}

void AppController::submitPaths(std::vector<fs::path> paths)
{
    postInbox([this, p = std::move(paths)] { addPathsNow(p); });
}

void AppController::submitFolder(const fs::path& folder)
{
    postInbox([this, folder] { addFolderNow(folder); });
}

void AppController::submitFoldersRoot(const fs::path& folder)
{
    postInbox([this, folder] { setFoldersRoot(folder); });
}

void AppController::recordRecentFolder(const fs::path& folder)
{
    if (folder.empty()) return;
    postInbox([this, folder] {
        const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
        if (!ui::isPathAllowed(folder, net) || (!net && ui::isNetworkRedirected(folder))) return;
        const auto next = ui::pushRecentFolder(settings_.library.recentFolders, u8(folder));
        if (next != settings_.library.recentFolders) {
            settings_.library.recentFolders = next;
            markSettingsDirty();
        }
    });
}

void AppController::submitImportM3u(const fs::path& file)
{
    postInbox([this, file] { if (io_) io_->importM3u(file); });
}

void AppController::submitExportM3u(const fs::path& file, bool overwrite)
{
    postInbox([this, file, overwrite] {
        if (!io_ || model_.playlistCount() == 0) return;
        playlist::M3uExportOptions o;
        o.baseDir = file.parent_path();
        io_->exportM3u(file, playlist::exportM3u(model_.playlist(model_.activeIndex()), o), overwrite);
    });
}

void AppController::processInbox()
{
    if (!playlistsReady_) return;   // zlecenia czekaja na wczytanie playlist
    std::vector<std::function<void()>> work;
    {
        std::lock_guard lock(inboxMutex_);
        work.swap(inbox_);
    }
    for (auto& fn : work) fn();
}

void AppController::openStartupFile(const fs::path& file)
{
    std::error_code ec;
    fs::path abs = fs::absolute(file, ec);
    startupFile_ = ec ? file : abs;
    if (playlistsReady_) restoreSession();
}

// ------------------------------------------------------------------ playlisty

void AppController::installDefaultPlaylists()
{
    model_ = playlist::PlaylistModel{};
    (void)model_.addPlaylist(settings_.ui.language == i18n::Language::Pl ? "Playlista" : "Playlist");
    playlistsReady_ = true;
    restoreSession();
}

std::optional<std::size_t> AppController::findList(const std::string& name) const
{
    for (std::size_t i = 0; i < model_.playlistCount(); ++i)
        if (model_.playlist(i).name == name) return i;
    return std::nullopt;
}

bool AppController::nothingLoaded() const
{
    if (track_ || !inflight_.empty() || restoreActive_) return false;
    std::lock_guard lock(const_cast<std::mutex&>(mutex_));
    return latestId_ == handledId_;
}

void AppController::handlePlaylistsLoaded(Result<playlist::PlaylistModel>& r)
{
    if (r.ok()) {
        model_ = std::move(r.value());
    } else {
        model_ = playlist::PlaylistModel{};
        playlistsBlocked_ = true;   // plik zostaje (kopia .bak); zapis dopiero po potwierdzeniu
        postNotice(ui::tr(ui::Str::NtPlaylistsBad),
                   {std::string("playlists.json: ") + ui::errorCodeName(r.error().code) + " " + r.error().message},
                   true, true);
    }
    if (model_.playlistCount() == 0)
        (void)model_.addPlaylist(settings_.ui.language == i18n::Language::Pl ? "Playlista" : "Playlist");
    playlistsReady_ = true;
    // Metadane w tle: najpierw aktywna lista, potem reszta.
    if (model_.playlistCount() > 0) queueMetaFor(model_.playlist(model_.activeIndex()).entries);
    for (std::size_t i = 0; i < model_.playlistCount(); ++i)
        if (i != model_.activeIndex()) queueMetaFor(model_.playlist(i).entries);
    restoreSession();
}

void AppController::addAndPlay(const fs::path& path)
{
    const std::size_t list = model_.activeIndex();
    const ui::TrackDisplay* known = metaStore_.find(path);
    const std::uint16_t wantSub = (known && known->subtrackCount > 1 && known->defaultSubtrack < known->subtrackCount)
                                      ? known->defaultSubtrack
                                      : 0u;
    const auto& entries = model_.playlist(list).entries;
    std::size_t idx = entries.size();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (ui::pathKey(entries[i].path) == ui::pathKey(path) && entries[i].subtrack == wantSub) {
            idx = i;
            break;
        }
    }
    if (idx == entries.size() && wantSub != 0) {
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (ui::pathKey(entries[i].path) == ui::pathKey(path)) {
                idx = i;
                break;
            }
        }
    }
    bool awaitingDefault = false;
    if (idx == entries.size()) {
        playlist::Entry e;
        e.path = path;
        e.expandable = true;
        std::size_t first = 0;
        if (addEntries(list, {e}, false, &first) == 0) {
            loadFileEx(path, true, loader::kDefaultSubtrack);
            return;
        }
        if (known && known->subtrackCount > 1 && first + wantSub < model_.playlist(list).entries.size()) {
            idx = first + wantSub;
        } else {
            idx = first;
            awaitingDefault = (known == nullptr);
        }
    }
    (void)model_.setCursor(list, static_cast<std::int64_t>(idx));
    markPlaylistsDirty();
    if (awaitingDefault) {
        pendingDefaultSubtrackPath_ = path;
        loadFileEx(path, true, loader::kDefaultSubtrack);
    } else {
        loadFileEx(path, true, model_.playlist(list).entries[idx].subtrack);
    }
}

void AppController::restoreSession()
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    if (startupFile_) {   // plik z wiersza polecen ma pierwszenstwo; sesja nie jest wznawiana
        const fs::path f = *startupFile_;
        startupFile_.reset();
        addAndPlay(f);
        return;
    }
    const playlist::Playlist& l = model_.playlist(model_.activeIndex());
    if (l.cursor < 0 || static_cast<std::size_t>(l.cursor) >= l.entries.size()) return;
    const playlist::Entry& curEntry = l.entries[static_cast<std::size_t>(l.cursor)];
    const fs::path path = curEntry.path;
    const std::uint16_t subtrack = curEntry.subtrack;
    {   // [E3-sec] sciezka UNC (takze z trackPath sesji) nie jest wznawiana automatycznie bez --allow-network-paths:
        // otwarcie moze wyslac dane logowania Windows do serwera wskazanego w pliku.
        const auto isUnc = [](const std::wstring& w) {
            const auto sep = [](wchar_t ch) { return ch == L'\\' || ch == L'/'; };
            return w.size() >= 2 && sep(w[0]) && sep(w[1]);
        };
        const std::wstring sess = fs::path(std::u8string(settings_.session.trackPath.begin(), settings_.session.trackPath.end())).wstring();
        if (!options_.allowNetworkPaths && (isUnc(path.wstring()) || isUnc(sess))) return;
    }
    Restore r;
    r.path = path;
    r.subtrack = subtrack;
    const bool same = !settings_.session.trackPath.empty() &&
                      ui::pathKey(fs::path(std::u8string(settings_.session.trackPath.begin(),
                                                          settings_.session.trackPath.end()))) == ui::pathKey(path) &&
                      settings_.session.trackSubtrack == subtrack;
    r.positionMs = same ? settings_.session.positionMs : 0;
    restore_ = r;
    restoreActive_ = true;
    loadFileEx(path, false, subtrack);   // bez automatycznego odtwarzania: pauza na zapisanej pozycji
}

void AppController::loadCursor(bool autoplay)
{
    if (model_.playlistCount() == 0) return;
    const playlist::Playlist& l = model_.playlist(model_.activeIndex());
    if (l.cursor < 0 || static_cast<std::size_t>(l.cursor) >= l.entries.size()) return;
    const playlist::Entry& e = l.entries[static_cast<std::size_t>(l.cursor)];
    playbackSource_ = ui::PlaybackSource::Playlist;
    restore_.reset();
    restoreActive_ = false;
    loadFileEx(e.path, autoplay, e.subtrack);
}

void AppController::onTrackEnded()
{
    if (playbackSource_ == ui::PlaybackSource::FolderView && !folderViewTracks_.empty() && track_) {
        if (folderViewCursor_ < 0 || static_cast<std::size_t>(folderViewCursor_) >= folderViewTracks_.size()) return;
        const auto& curRef = folderViewTracks_[static_cast<std::size_t>(folderViewCursor_)];
        if (ui::pathKey(curRef.path) != ui::pathKey(track_->path) ||
            (curRef.explicitSubtrack && curRef.subtrack != track_->subtrack))
            return;
        const std::int64_t n = static_cast<std::int64_t>(folderViewTracks_.size());
        std::int64_t nextIdx = folderViewCursor_;
        if (repeat_ == playlist::RepeatMode::One) {
            // ten sam utwor
        } else if (folderViewCursor_ + 1 < n) {
            nextIdx = folderViewCursor_ + 1;
        } else if (repeat_ == playlist::RepeatMode::All) {
            nextIdx = 0;
        } else {
            return;
        }
        folderViewCursor_ = nextIdx;
        const auto& nextRef = folderViewTracks_[static_cast<std::size_t>(nextIdx)];
        loadFileEx(nextRef.path, true, nextRef.explicitSubtrack ? nextRef.subtrack : loader::kDefaultSubtrack);
        autoAdvancing_ = true;
        return;
    }
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    const playlist::Playlist& l = model_.playlist(model_.activeIndex());
    // Auto-advance tylko gdy gra biezacy wpis kursora (nie plik spoza playlisty / usuniety wpis).
    if (l.cursor < 0 || static_cast<std::size_t>(l.cursor) >= l.entries.size() || !track_) return;
    const playlist::Entry& curEntry = l.entries[static_cast<std::size_t>(l.cursor)];
    if (ui::pathKey(curEntry.path) != ui::pathKey(track_->path) || curEntry.subtrack != track_->subtrack)
        return;
    auto r = model_.next(repeat_);   // One: ten sam indeks; Off za koncem: NotFound (zostaje Ended)
    if (!r.ok()) return;
    markPlaylistsDirty();
    loadCursor(true);
    autoAdvancing_ = true;
}

std::size_t AppController::addEntries(std::size_t list, std::vector<playlist::Entry> entries, bool playIfIdle,
                                      std::size_t* firstIndex)
{
    if (entries.empty() || list >= model_.playlistCount()) return 0;
    const std::size_t addedFiles = entries.size();
    const std::size_t beforeSize = model_.playlist(list).entries.size();
    auto r = model_.insert(list, beforeSize, entries);
    if (!r.ok()) {
        postNotice(ui::trError(r.error().code), {r.error().message}, true);
        return 0;
    }
    if (firstIndex) *firstIndex = beforeSize;
    // Rozwin od razu pliki wielosciezkowe, ktorych metadane sa juz w metaStore_.
    for (const auto& e : entries) {
        if (!e.expandable) continue;
        if (const ui::TrackDisplay* d = metaStore_.find(e.path); d && d->subtrackCount > 1)
            (void)expandMetaEntries(e.path, *d);
    }
    markPlaylistsDirty();
    queueMetaFor(entries);
    if (playIfIdle && list == model_.activeIndex() && nothingLoaded()) {
        (void)model_.setCursor(list, static_cast<std::int64_t>(beforeSize));
        loadCursor(options_.autoplay);
    }
    return addedFiles;
}

void AppController::queueMetaFor(const std::vector<playlist::Entry>& entries)
{
    if (!io_) return;
    std::vector<fs::path> paths;
    for (const auto& e : entries)
        if (!metaStore_.find(e.path)) paths.push_back(e.path);
    if (!paths.empty()) io_->queueMeta(std::move(paths));
}

void AppController::addPathsNow(const std::vector<fs::path>& paths)
{
    if (model_.playlistCount() == 0) return;
    std::vector<fs::path> nonZip;
    nonZip.reserve(paths.size());
    bool zipStarted = false;
    for (const fs::path& p : paths) {
        if (!zipStarted && loader::isZipExtension(p)) {
            zipStarted = true;
            inspectZipArchive(p);
        } else if (!loader::isZipExtension(p)) {
            nonZip.push_back(p);
        }
    }
    if (nonZip.empty()) return;
    // Rozpoznanie plik/katalog robi IoWorker (dysk poza watkiem UI); wynik wraca przez handleIo() -> addClassifiedNow().
    if (io_) {
        io_->classifyPaths(nonZip, model_.playlist(model_.activeIndex()).name);   // cel zapamietany teraz, nie po rozpoznaniu
        return;
    }
    std::vector<ClassifiedPath> flat;   // bez workera: tylko po rozszerzeniu (bez dotykania dysku)
    flat.reserve(nonZip.size());
    for (const fs::path& p : nonZip) flat.push_back(ClassifiedPath{p, false});
    addClassifiedNow(flat);
}

void AppController::addClassifiedNow(const std::vector<ClassifiedPath>& paths, const std::string& listName)
{
    if (model_.playlistCount() == 0) return;
    // Playlista z chwili zlecenia (po nazwie); gdy w miedzyczasie zniknela - aktywna, z komunikatem.
    std::size_t list = model_.activeIndex();
    std::string target = model_.playlist(list).name;
    bool gone = false;
    if (!listName.empty()) {
        if (const auto found = findList(listName)) {
            list = *found;
            target = listName;
        } else {
            gone = true;
        }
    }
    std::vector<playlist::Entry> entries;
    unsigned skipped = 0;
    bool folders = false;
    for (const ClassifiedPath& cp : paths) {
        const fs::path& p = cp.path;
        if (cp.isDirectory) {
            addFolderNow(p, target);
            folders = true;
        } else if (isSupportedMusicFile(p)) {
            playlist::Entry e;
            e.path = p;
            e.expandable = true;
            entries.push_back(std::move(e));
        } else {
            ++skipped;
        }
    }
    const std::size_t n = addEntries(list, std::move(entries), true);
    if (n > 0) {
        std::string t = fmt(ui::tr(ui::Str::NtAdded), static_cast<unsigned>(n),
                            model_.playlist(list).name.c_str());
        if (skipped) t += "; " + fmt(ui::tr(ui::Str::NtSkipped), skipped);
        postNotice(t, gone ? std::vector<std::string>{ui::tr(ui::Str::NtListGone)} : std::vector<std::string>{});
    } else if (skipped && !folders) {
        postNotice(ui::tr(ui::Str::NtNonVgm), {}, true);
    } else if (gone && folders) {
        postNotice(ui::tr(ui::Str::NtListGone));
    }
}

std::size_t AppController::ensurePlaylist(const std::string& name, bool activate)
{
    const std::string clean = name.empty() ? std::string("Playlist") : trim(truncUtf8(name, 100));
    const std::string finalName = clean.empty() ? std::string("Playlist") : clean;
    if (const auto found = findList(finalName)) {
        if (activate) (void)model_.setActive(*found);
        return *found;
    }
    auto r = model_.addPlaylist(finalName);
    if (r.ok()) {
        if (activate) (void)model_.setActive(r.value());
        markPlaylistsDirty();
        return r.value();
    }
    return model_.playlistCount() > 0 ? model_.activeIndex() : 0;
}

void AppController::loadM3uToPlaylist(const fs::path& file)
{
    if (file.empty() || !io_) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(file, net) || (!net && ui::isNetworkRedirected(file))) {
        postNotice(ui::tr(ui::Str::NtImportFail), {}, true);
        return;
    }
    postInbox([this, file] {
        if (io_) io_->importM3u(file, true);
    });
}

void AppController::loadFileToPlaylist(const fs::path& file)
{
    if (file.empty()) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(file, net) || (!net && ui::isNetworkRedirected(file))) {
        postNotice(ui::tr(ui::Str::NtNonVgm), {}, true);
        return;
    }
    postInbox([this, file] {
        const std::string name = file.stem().empty() ? safePlaylistName(file, "Track") : truncUtf8(u8(file.stem()), 100);
        const std::size_t list = ensurePlaylist(name, true);
        if (list >= model_.playlistCount()) return;
        const std::size_t oldN = model_.playlist(list).entries.size();
        if (oldN > 0) (void)model_.remove(list, 0, oldN);
        playlist::Entry e;
        e.path = file;
        e.expandable = true;
        const std::size_t n = addEntries(list, {std::move(e)}, false);
        if (n > 0) {
            (void)model_.setCursor(list, 0);
            if (list == model_.activeIndex()) loadCursor(options_.autoplay);
        }
        markPlaylistsDirty();
    });
}

void AppController::loadFolderToActivePlaylist(const fs::path& folder)
{
    if (folder.empty()) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(folder, net) || (!net && ui::isNetworkRedirected(folder))) {
        postNotice(ui::tr(ui::Str::NtScanFailed), {}, true);
        return;
    }
    postInbox([this, folder] {
        if (settings_.library.folderClickMode != settings::FolderClickMode::SeparatePlaylists) {
            addFolderNow(folder, {}, true, false, false, true);
            return;
        }
        // Tryb "osobne playlisty": sprawdz bezposrednia zawartosc folderu (podfoldery, .m3u/.m3u8, .mo3, luzne pliki).
        std::vector<fs::path> subdirs, m3us, mo3s, directTracks;
        std::error_code ec;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code tec;
            if (it->is_symlink(tec)) continue;
            const fs::path p = it->path();
            if (it->is_directory(tec) && !tec) {
                subdirs.push_back(p);
            } else if (it->is_regular_file(tec) && !tec) {
                const std::string ext = lowerExt(p);
                if (ext == ".m3u" || ext == ".m3u8") m3us.push_back(p);
                else if (ext == ".mo3") mo3s.push_back(p);
                else if (isSupportedMusicFile(p)) directTracks.push_back(p);
            }
        }
        auto sortPaths = [](std::vector<fs::path>& v) {
            std::sort(v.begin(), v.end(), [](const fs::path& a, const fs::path& b) {
                return ui::pathKey(a) < ui::pathKey(b);
            });
        };
        sortPaths(subdirs);
        sortPaths(m3us);
        sortPaths(mo3s);
        sortPaths(directTracks);

        if (subdirs.empty() && m3us.empty() && mo3s.empty()) {
            addFolderNow(folder, safePlaylistName(folder, "Folder"), true, true, true, true);
            return;
        }
        bool activateFirst = true;
        if (!directTracks.empty()) {
            const std::size_t list = ensurePlaylist(safePlaylistName(folder, "Folder"), activateFirst);
            activateFirst = false;
            if (list < model_.playlistCount()) {
                std::vector<playlist::Entry> entries;
                entries.reserve(directTracks.size());
                for (const auto& p : directTracks) {
                    playlist::Entry e;
                    e.path = p;
                    e.expandable = true;
                    entries.push_back(std::move(e));
                }
                deduplicateEntries(entries, nullptr);
                if (!entries.empty()) {
                    const std::size_t oldN = model_.playlist(list).entries.size();
                    if (oldN > 0) (void)model_.remove(list, 0, oldN);
                    const std::size_t n = addEntries(list, std::move(entries), false);
                    if (n > 0) {
                        (void)model_.setCursor(list, 0);
                        if (list == model_.activeIndex()) loadCursor(options_.autoplay);
                    }
                }
            }
        }
        for (const auto& sd : subdirs) {
            addFolderNow(sd, safePlaylistName(sd, "Folder"), true, true, activateFirst, true);
            activateFirst = false;
        }
        for (const auto& m3u : m3us) {
            if (io_) io_->importM3u(m3u, true);
        }
        for (const auto& mo3 : mo3s) {
            const std::string name = mo3.stem().empty() ? safePlaylistName(mo3, "MO3") : truncUtf8(u8(mo3.stem()), 100);
            const std::size_t list = ensurePlaylist(name, activateFirst);
            activateFirst = false;
            if (list < model_.playlistCount()) {
                const std::size_t oldN = model_.playlist(list).entries.size();
                if (oldN > 0) (void)model_.remove(list, 0, oldN);
                playlist::Entry e;
                e.path = mo3;
                e.expandable = true;
                const std::size_t n = addEntries(list, {std::move(e)}, true);
                if (n > 0 && model_.playlist(list).cursor < 0) (void)model_.setCursor(list, 0);
            }
        }
    });
}

void AppController::addFolderNow(const fs::path& folder, const std::string& listName, bool replace,
                                 bool createOrSelect, bool activate, bool recursive)
{
    library::ScanOptions opts;
    opts.recursive = recursive;
    auto r = library::ScanJob::start(folder, opts);
    if (!r.ok()) {
        postNotice(ui::tr(ui::Str::NtScanFailed), {r.error().message}, true);
        return;
    }
    ScanEntry se;
    se.job = std::move(r.value());
    se.root = folder;
    se.replace = replace;
    se.createOrSelect = createOrSelect;
    se.activate = activate;
    if (!listName.empty()) se.listName = listName;
    else if (model_.playlistCount() > 0) se.listName = model_.playlist(model_.activeIndex()).name;
    scans_.push_back(std::move(se));
}

void AppController::processScans()
{
    for (std::size_t i = 0; i < scans_.size();) {
        if (!scans_[i].job->done()) { ++i; continue; }
        auto res = scans_[i].job->takeResult();
        const std::string listName = scans_[i].listName;
        const bool replace = scans_[i].replace;
        const bool createOrSelect = scans_[i].createOrSelect;
        const bool activate = scans_[i].activate;
        scans_.erase(scans_.begin() + static_cast<std::ptrdiff_t>(i));
        if (!res) continue;
        if (res->cancelled) { postNotice(ui::tr(ui::Str::NtScanCancelled)); continue; }
        std::vector<playlist::Entry> entries;
        entries.reserve(res->files.size());
        for (const auto& f : res->files) {
            playlist::Entry e;
            e.path = f.path;
            e.expandable = true;
            entries.push_back(std::move(e));
        }
        std::size_t list = findList(listName).value_or(model_.activeIndex());
        std::size_t n = 0;
        if (createOrSelect && !entries.empty()) {
            list = ensurePlaylist(listName, activate);
        }
        if (list < model_.playlistCount()) {
            if (replace) {
                deduplicateEntries(entries, nullptr);
                if (!entries.empty()) {
                    const std::size_t oldN = model_.playlist(list).entries.size();
                    if (oldN > 0) (void)model_.remove(list, 0, oldN);
                    n = addEntries(list, std::move(entries), false);
                    if (n > 0) {
                        (void)model_.setCursor(list, 0);
                        if (list == model_.activeIndex()) loadCursor(options_.autoplay);
                    }
                }
            } else {
                deduplicateEntries(entries, &model_.playlist(list));
                n = addEntries(list, std::move(entries), true);
            }
        }
        std::vector<std::string> details;
        if (res->truncatedByMaxFiles || res->truncatedByMaxDepth) details.push_back(ui::tr(ui::Str::NtScanTruncated));
        for (const Warning& w : res->warnings) {
            if (details.size() >= kMaxDetails) break;
            details.push_back(std::string(ui::trWarning(w.code)) + ": " + w.message);
        }
        postNotice(fmt(ui::tr(ui::Str::NtScanDone), static_cast<unsigned>(n)), std::move(details));
    }
}

void AppController::importM3uDone(ImportDone& d)
{
    if (d.tooBig) { postNotice(ui::tr(ui::Str::NtTooBig), {}, true); return; }
    if (!d.result || !d.result->ok()) {
        postNotice(ui::tr(ui::Str::NtImportFail), {d.result ? d.result->error().message : std::string()}, true);
        return;
    }
    playlist::M3uImportResult& imp = d.result->value();
    std::string base = d.file.stem().empty() ? std::string("M3U") : truncUtf8(u8(d.file.stem()), 100);
    std::size_t idx = 0;
    std::size_t added = 0;
    if (d.separatePlaylist) {
        deduplicateEntries(imp.entries, nullptr);
        idx = ensurePlaylist(base, true);
        if (idx < model_.playlistCount() && !imp.entries.empty()) {
            const std::size_t oldN = model_.playlist(idx).entries.size();
            if (oldN > 0) (void)model_.remove(idx, 0, oldN);
            added = addEntries(idx, std::move(imp.entries), false);
            if (added > 0) {
                (void)model_.setCursor(idx, 0);
                if (idx == model_.activeIndex()) loadCursor(options_.autoplay);
            }
        }
    } else {
        if (model_.playlistCount() == 0) {
            auto r = model_.addPlaylist(base);
            if (!r.ok()) { postNotice(ui::tr(ui::Str::NtImportFail), {}, true); return; }
            (void)model_.setActive(r.value());
        }
        idx = model_.activeIndex();
        deduplicateEntries(imp.entries, &model_.playlist(idx));
        added = addEntries(idx, std::move(imp.entries), false);
    }
    std::vector<std::string> details;
    for (const Warning& w : imp.warnings) {
        if (details.size() >= kMaxDetails) break;
        details.push_back(std::string(ui::trWarning(w.code)) + ": " + w.message);
    }
    markPlaylistsDirty();
    postNotice(fmt(ui::tr(ui::Str::NtImport), base.c_str(), static_cast<unsigned>(added), imp.rejected),
               std::move(details), imp.rejected > 0);
}

void AppController::handleIo()
{
    if (!io_) return;
    IoResults r = io_->take();
    if (r.playlists) handlePlaylistsLoaded(*r.playlists);
    bool expandedAny = false;
    for (MetaResult& m : r.meta) {
        ui::TrackDisplay d;
        if (const ui::TrackDisplay* old = metaStore_.find(m.path)) d = *old;
        if (m.cloud) {   // placeholder chmury: bez pobierania; uzytkownik moze wybrac "pobierz mimo to"
            d.cloud = true;
            d.failed = false;
        } else if (m.meta) {
            d.cloud = false;
            if (!m.meta->trackEn.empty() || !m.meta->trackJp.empty()) {
                d.trackEn = m.meta->trackEn;
                d.trackJp = m.meta->trackJp;
            }
            d.durationMs = m.meta->durationMs;
            d.subtrackCount = m.meta->subtrackCount;
            d.defaultSubtrack = m.meta->defaultSubtrack;
            d.subtracks.clear();
            if (m.meta->subtrackCount > 1) {
                d.subtracks.reserve(m.meta->subtracks.size());
                for (const auto& sm : m.meta->subtracks)
                    d.subtracks.push_back(ui::SubtrackDisplay{sm.title, sm.durationMs});
            }
            d.failed = false;
        } else {
            d.failed = true;   // nie ponawiamy; lista pokaze nazwe pliku
        }
        if (d.subtrackCount > 1 && expandMetaEntries(m.path, d)) expandedAny = true;
        metaStore_.put(m.path, std::move(d));
    }
    if (!r.meta.empty()) {   // [E3-sec] jedno przejscie po playlistach dla calego batcha (nie O(wyniki x wpisy))
        std::vector<playlist::EntryMetaUpdate> ups;
        ups.reserve(r.meta.size());
        for (const MetaResult& m : r.meta) {
            const ui::TrackDisplay* td = metaStore_.find(m.path);
            if (td && td->subtrackCount > 1) {
                for (std::uint16_t s = 0; s < td->subtracks.size(); ++s)
                    if (auto u = entryMetaUpdate(m.path, s)) ups.push_back(std::move(*u));
            } else {
                if (auto u = entryMetaUpdate(m.path, 0)) ups.push_back(std::move(*u));
            }
        }
        if (model_.updateEntryMeta(ups) > 0 || expandedAny) markPlaylistsDirty();   // [E3] tytul i dlugosc ze skanu do wpisow
    }
    for (ImportDone& d : r.imports) importM3uDone(d);
    for (std::size_t i = 0; i < r.classified.size(); ++i)
        addClassifiedNow(r.classified[i], i < r.classifiedTags.size() ? r.classifiedTags[i] : std::string());
    for (ExportDone& d : r.exports) {
        if (d.error) postNotice(ui::tr(ui::Str::NtExportFail), {d.error->message}, true);
        else postNotice(fmt(ui::tr(ui::Str::NtExportOk), u8(d.written.filename()).c_str()));   // faktyczna nazwa
    }
    for (AudioExportDone& d : r.audioExports) {
        if (d.error) {
            postNotice(ui::tr(ui::Str::NtExportFail), {d.error->message}, true);
        } else if (d.isFolder) {
            const char* fmtName = d.format == ExportFormat::Wav ? "WAV" : "MIDI";
            std::string msg = std::string(fmtName) + ": " + std::to_string(d.exportedFiles);
            if (d.skippedFiles > 0) msg += " (pominięto: " + std::to_string(d.skippedFiles) + ")";
            postNotice(fmt(ui::tr(ui::Str::NtExportOk), msg.c_str()), {u8(d.outPath)});
        } else if (d.format == ExportFormat::Midi) {
            std::vector<std::string> details;
            if (d.skippedMidiChannels > 0) {
                details.push_back("Ścieżki MIDI: " + std::to_string(d.exportedMidiTracks) +
                                  ", pominięte kanały: " + std::to_string(d.skippedMidiChannels));
            }
            postNotice(fmt(ui::tr(ui::Str::NtExportOk), u8(d.outPath.filename()).c_str()), std::move(details));
        } else {
            postNotice(fmt(ui::tr(ui::Str::NtExportOk), u8(d.outPath.filename()).c_str()));
        }
    }
    for (SaveFailure& f : r.saveFailures)
        postNotice(std::string(ui::tr(ui::Str::NtSaveFail)) + " (" + f.what + ")", {f.error.message}, true);
}

// ------------------------------------------------------------------ PlayerActions: playlisty

void AppController::playEntry(std::size_t index)
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    const std::size_t list = model_.activeIndex();
    if (index >= model_.playlist(list).entries.size()) return;
    (void)model_.setCursor(list, static_cast<std::int64_t>(index));
    markPlaylistsDirty();
    loadCursor(true);
}

void AppController::playFolderTrack(const std::vector<ui::FolderTrackRef>& folderTracks, std::size_t index)
{
    if (index >= folderTracks.size()) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    const ui::FolderTrackRef& target = folderTracks[index];
    if (loader::isZipExtension(target.path)) {
        inspectZipArchive(target.path);
        return;
    }
    if (!ui::isPathAllowed(target.path, net) || (!net && ui::isNetworkRedirected(target.path))) {
        postNotice(ui::tr(ui::Str::NtNonVgm), {}, true);
        return;
    }
    playbackSource_ = ui::PlaybackSource::FolderView;
    folderViewTracks_ = folderTracks;
    folderViewCursor_ = static_cast<std::int64_t>(index);
    restore_.reset();
    restoreActive_ = false;
    loadFileEx(target.path, true, target.explicitSubtrack ? target.subtrack : loader::kDefaultSubtrack);
}

void AppController::addSingleTrackToPlaylist(const fs::path& path, std::uint16_t subtrack, bool explicitSubtrack)
{
    if (path.empty() || model_.playlistCount() == 0) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(path, net) || (!net && ui::isNetworkRedirected(path))) {
        postNotice(ui::tr(ui::Str::NtNonVgm), {}, true);
        return;
    }
    const std::size_t list = model_.activeIndex();
    playlist::Entry e;
    e.path = path;
    e.subtrack = subtrack;
    e.expandable = !explicitSubtrack;   // pojedyncza podsciezka (NSF/MO3/SID): NIE rozwijaj calego pliku
    if (const ui::TrackDisplay* d = metaStore_.find(path)) {
        if (d->subtrackCount > 1 && subtrack < d->subtracks.size()) {
            e.title = d->subtracks[subtrack].title;
            e.durationMs = d->subtracks[subtrack].durationMs;
        } else {
            e.title = !d->trackEn.empty() ? d->trackEn : d->trackJp;
            e.durationMs = d->durationMs;
        }
    }
    std::vector<playlist::Entry> entries{std::move(e)};
    deduplicateEntries(entries, &model_.playlist(list));
    if (entries.empty()) return;
    const std::size_t added = addEntries(list, std::move(entries), false);
    if (added > 0) {
        postNotice(fmt(ui::tr(ui::Str::NtAdded), static_cast<unsigned>(added),
                       model_.playlist(list).name.c_str()));
    }
}

void AppController::requestMetaForPaths(std::vector<fs::path> paths)
{
    if (!io_ || paths.empty()) return;
    std::vector<fs::path> missing;
    missing.reserve(paths.size());
    for (fs::path& p : paths) {
        if (!metaStore_.find(p)) missing.push_back(std::move(p));
    }
    if (!missing.empty()) io_->queueMeta(std::move(missing));
}

void AppController::addFolderAsNewPlaylist(const fs::path& folder)
{
    if (folder.empty()) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(folder, net) || (!net && ui::isNetworkRedirected(folder))) {
        postNotice(ui::tr(ui::Str::NtScanFailed), {}, true);
        return;
    }
    postInbox([this, folder] {
        addFolderNow(folder, safePlaylistName(folder, "Folder"), false, true, true, true);
    });
}

void AppController::addTrackAsNewPlaylist(const fs::path& path, std::uint16_t subtrack, bool explicitSubtrack)
{
    if (path.empty()) return;
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!ui::isPathAllowed(path, net) || (!net && ui::isNetworkRedirected(path))) {
        postNotice(ui::tr(ui::Str::NtNonVgm), {}, true);
        return;
    }
    playlist::Entry e;
    e.path = path;
    e.subtrack = subtrack;
    e.expandable = !explicitSubtrack;
    std::string plName = safePlaylistName(path.stem(), "Playlist");
    if (const ui::TrackDisplay* d = metaStore_.find(path)) {
        if (d->subtrackCount > 1 && subtrack < d->subtracks.size()) {
            e.title = d->subtracks[subtrack].title;
            e.durationMs = d->subtracks[subtrack].durationMs;
        } else {
            e.title = !d->trackEn.empty() ? d->trackEn : d->trackJp;
            e.durationMs = d->durationMs;
        }
        if (!e.title.empty()) plName = e.title;
    }
    createPlaylist(plName);
    const std::size_t idx = model_.activeIndex();
    const std::size_t added = addEntries(idx, {std::move(e)}, false);
    if (added > 0) {
        postNotice(fmt(ui::tr(ui::Str::NtAdded), static_cast<unsigned>(added),
                       model_.playlist(idx).name.c_str()));
    }
}

void AppController::requestExportTrackWav(const fs::path& path, std::uint16_t subtrack, bool explicitSubtrack)
{
    if (path.empty()) return;
    pendingAudioExport_ = PendingAudioExport{ExportFormat::Wav, false, path, subtrack, explicitSubtrack};
    if (dialogHandler_) dialogHandler_(DialogRequest::ExportWavFile);
}

void AppController::requestExportTrackMidi(const fs::path& path, std::uint16_t subtrack, bool explicitSubtrack)
{
    if (path.empty()) return;
    pendingAudioExport_ = PendingAudioExport{ExportFormat::Midi, false, path, subtrack, explicitSubtrack};
    if (dialogHandler_) dialogHandler_(DialogRequest::ExportMidiFile);
}

void AppController::requestExportFolderWav(const fs::path& folder)
{
    if (folder.empty()) return;
    pendingAudioExport_ = PendingAudioExport{ExportFormat::Wav, true, folder, 0, false};
    if (dialogHandler_) dialogHandler_(DialogRequest::ExportWavFolder);
}

void AppController::requestExportFolderMidi(const fs::path& folder)
{
    if (folder.empty()) return;
    pendingAudioExport_ = PendingAudioExport{ExportFormat::Midi, true, folder, 0, false};
    if (dialogHandler_) dialogHandler_(DialogRequest::ExportMidiFolder);
}

std::string AppController::pendingExportSuggestedName() const
{
    if (!pendingAudioExport_) return "export";
    std::string stem = u8(pendingAudioExport_->sourcePath.stem());
    if (stem.empty()) stem = "export";
    if (!pendingAudioExport_->isFolder && pendingAudioExport_->explicitSubtrack) {
        stem += "_" + std::to_string(static_cast<unsigned>(pendingAudioExport_->subtrack) + 1u);
    }
    return stem + (pendingAudioExport_->format == ExportFormat::Wav ? ".wav" : ".mid");
}

std::string AppController::pendingExportSubdir() const
{
    if (!pendingAudioExport_) return "export";
    if (pendingAudioExport_->isFolder) {
        std::string fn = u8(pendingAudioExport_->sourcePath.filename());
        return fn.empty() ? "Folder" : fn;
    }
    if (track_ && track_->path == pendingAudioExport_->sourcePath && info_) {
        const std::string& g = !info_->tags.gameEn.empty() ? info_->tags.gameEn : info_->tags.gameJp;
        if (!g.empty()) return g;
    }
    std::string parent = u8(pendingAudioExport_->sourcePath.parent_path().filename());
    return parent.empty() ? "Other" : parent;
}

void AppController::submitExportAudioTarget(const fs::path& target)
{
    postInbox([this, target] {
        if (!pendingAudioExport_ || !io_ || target.empty()) return;
        const PendingAudioExport p = *pendingAudioExport_;
        pendingAudioExport_.reset();
        const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
        if (!ui::isPathAllowed(target, net) || (!net && ui::isNetworkRedirected(target))) {
            postNotice(ui::tr(ui::Str::NtExportFail), {"path rejected"}, true);
            return;
        }
        AudioExportJob job;
        job.format = p.format;
        job.isFolder = p.isFolder;
        job.sourcePath = p.sourcePath;
        job.subtrack = p.subtrack;
        job.explicitSubtrack = p.explicitSubtrack;
        job.outPath = target;
        job.wavOpts.sampleRate = 44100;
        job.wavOpts.loopCount = settings_.playback.loopCount == 0 ? 2u : settings_.playback.loopCount;
        job.wavOpts.cores = settings_.playback.cores;
        if (!options_.romDir.empty()) job.wavOpts.romDirs.push_back(options_.romDir);
        io_->queueAudioExport(std::move(job));
        postNotice(p.format == ExportFormat::Wav ? "Eksportowanie WAV..." : "Eksportowanie MIDI...");
    });
}

void AppController::playNext()
{
    if (playbackSource_ == ui::PlaybackSource::FolderView && !folderViewTracks_.empty()) {
        const std::int64_t n = static_cast<std::int64_t>(folderViewTracks_.size());
        std::int64_t nextIdx = folderViewCursor_ + 1;
        if (nextIdx >= n) {
            if (repeat_ == playlist::RepeatMode::All) nextIdx = 0;
            else return;
        }
        folderViewCursor_ = nextIdx;
        const auto& ref = folderViewTracks_[static_cast<std::size_t>(nextIdx)];
        loadFileEx(ref.path, true, ref.explicitSubtrack ? ref.subtrack : loader::kDefaultSubtrack);
        return;
    }
    if (!playlistsReady_) return;
    // Reczne "nastepny": One traktujemy jak Off (inaczej przycisk stalby w miejscu).
    auto r = model_.next(repeat_ == playlist::RepeatMode::All ? playlist::RepeatMode::All : playlist::RepeatMode::Off);
    if (!r.ok()) return;
    markPlaylistsDirty();
    loadCursor(true);
}

void AppController::playPrevious()
{
    const bool deepIn = view_.hasTrack() && view_.sampleRate > 0 &&
                        static_cast<double>(view_.transport.audibleFrame) > kPrevRestartSeconds * view_.sampleRate;
    if (deepIn) {   // dalej niz ~3 s: poczatek biezacego utworu
        seekToFrame(0);
        if (view_.transport.state == engine::TransportState::Ended) play();
        return;
    }
    if (playbackSource_ == ui::PlaybackSource::FolderView && !folderViewTracks_.empty()) {
        const std::int64_t n = static_cast<std::int64_t>(folderViewTracks_.size());
        std::int64_t prevIdx = folderViewCursor_ - 1;
        if (prevIdx < 0) {
            if (repeat_ == playlist::RepeatMode::All) prevIdx = n - 1;
            else if (view_.hasTrack()) {
                seekToFrame(0);
                if (view_.transport.state == engine::TransportState::Ended) play();
                return;
            } else {
                return;
            }
        }
        folderViewCursor_ = prevIdx;
        const auto& ref = folderViewTracks_[static_cast<std::size_t>(prevIdx)];
        loadFileEx(ref.path, true, ref.explicitSubtrack ? ref.subtrack : loader::kDefaultSubtrack);
        return;
    }
    if (!playlistsReady_) return;
    auto r = model_.previous(repeat_ == playlist::RepeatMode::All ? playlist::RepeatMode::All : playlist::RepeatMode::Off);
    if (r.ok()) {
        markPlaylistsDirty();
        loadCursor(true);
    } else if (view_.hasTrack()) {   // brak poprzedniego: poczatek utworu
        seekToFrame(0);
        if (view_.transport.state == engine::TransportState::Ended) play();
    }
}

void AppController::downloadEntry(std::size_t index)
{
    if (!playlistsReady_ || model_.playlistCount() == 0 || !io_) return;
    const auto& l = model_.playlist(model_.activeIndex());
    if (index >= l.entries.size()) return;
    const ui::TrackDisplay* d = metaStore_.find(l.entries[index].path);
    if (d && d->cloud) io_->queueMetaDownload(l.entries[index].path);
}

void AppController::removeEntry(std::size_t index)
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    if (model_.remove(model_.activeIndex(), index, 1).ok()) markPlaylistsDirty();
}

void AppController::moveEntry(std::size_t from, std::size_t to)
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    if (model_.move(model_.activeIndex(), from, 1, to).ok()) markPlaylistsDirty();
}

void AppController::shufflePlaylist()
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    std::random_device rd;
    const std::uint64_t seed = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
    if (model_.shuffle(model_.activeIndex(), seed).ok()) markPlaylistsDirty();
}

void AppController::setRepeat(playlist::RepeatMode mode)
{
    repeat_ = mode;
    const auto r = static_cast<settings::Repeat>(mode);   // wartosci jak playlist::RepeatMode
    if (settings_.playback.repeat != r) {
        settings_.playback.repeat = r;   // [E3] zapamietany tryb powtarzania
        markSettingsDirty();
    }
}

std::optional<playlist::EntryMetaUpdate> AppController::entryMetaUpdate(const std::filesystem::path& path,
                                                                        std::uint16_t subtrack) const
{
    const ui::TrackDisplay* d = metaStore_.find(path);
    if (!d || d->failed) return std::nullopt;
    if (d->subtrackCount > 1) {
        if (subtrack >= d->subtracks.size()) return std::nullopt;
        const auto& sd = d->subtracks[subtrack];
        if (sd.title.empty() && sd.durationMs == 0) return std::nullopt;
        return playlist::EntryMetaUpdate{path, sd.title, sd.durationMs, subtrack};
    }
    const std::string& title = !d->trackEn.empty() ? d->trackEn : d->trackJp;
    if (title.empty() && d->durationMs == 0) return std::nullopt;
    return playlist::EntryMetaUpdate{path, title, d->durationMs, 0};
}

void AppController::syncEntryMeta(const std::filesystem::path& path, std::uint16_t subtrack)
{
    if (auto u = entryMetaUpdate(path, subtrack))
        if (model_.updateEntryMeta(std::span<const playlist::EntryMetaUpdate>(&*u, 1)) > 0) markPlaylistsDirty();
}

bool AppController::expandMetaEntries(const std::filesystem::path& path, const ui::TrackDisplay& d)
{
    if (d.subtrackCount <= 1) return false;
    const std::size_t activeList = model_.activeIndex();
    bool adjustDefaultCursor = false;
    if (pendingDefaultSubtrackPath_ && ui::pathKey(*pendingDefaultSubtrackPath_) == ui::pathKey(path)) {
        if (activeList < model_.playlistCount()) {
            const auto& pl = model_.playlist(activeList);
            if (pl.cursor >= 0 && static_cast<std::size_t>(pl.cursor) < pl.entries.size()) {
                const auto& ce = pl.entries[static_cast<std::size_t>(pl.cursor)];
                if (ce.expandable && ui::pathKey(ce.path) == ui::pathKey(path)) adjustDefaultCursor = true;
            }
        }
        pendingDefaultSubtrackPath_.reset();
    }
    std::vector<playlist::Entry> expanded;
    expanded.reserve(d.subtrackCount);
    for (std::uint16_t i = 0; i < d.subtrackCount; ++i) {
        playlist::Entry e;
        e.path = path;
        e.subtrack = i;
        if (i < d.subtracks.size()) {
            e.title = d.subtracks[i].title;
            e.durationMs = d.subtracks[i].durationMs;
        }
        expanded.push_back(std::move(e));
    }
    const bool expandedAny = model_.expandFileEntries(path, expanded) > 0;
    if (expandedAny && adjustDefaultCursor && d.defaultSubtrack > 0 && d.defaultSubtrack < d.subtrackCount &&
        activeList < model_.playlistCount()) {
        const auto& pl = model_.playlist(activeList);
        const std::int64_t targetIdx = pl.cursor + static_cast<std::int64_t>(d.defaultSubtrack);
        if (pl.cursor >= 0 && targetIdx >= 0 && static_cast<std::size_t>(targetIdx) < pl.entries.size()) {
            const auto& te = pl.entries[static_cast<std::size_t>(targetIdx)];
            if (ui::pathKey(te.path) == ui::pathKey(path) && te.subtrack == d.defaultSubtrack)
                (void)model_.setCursor(activeList, targetIdx);
        }
    }
    return expandedAny;
}

void AppController::refreshAudioDevices()
{
    audioDevices_.clear();
    const auto r = audio_out::listDevices(audioCfg_.backend);
    if (r.ok())
        for (const audio_out::DeviceEntry& e : r.value()) audioDevices_.push_back({e.id, e.name, e.isDefault});
    audioDevicesLoaded_ = true;
    if (audioNoOutput_) switchAudioDevice();   // [E3-sec] reczne ponowienie (Confirm w wierszu urzadzenia / otwarcie ustawien)
}

void AppController::switchAudioDevice()
{
    audio_.stop();
    pcm_.discardPending();   // [E3-sec] konsument zatrzymany: stare PCM nie trafi do nowego urzadzenia
    audioCfg_.backend = options_.nullAudio ? audio_out::Config::Backend::Null : audio_out::Config::Backend::Default;
    audioCfg_.deviceId = settings_.audio.device;
    audioCfg_.sampleRate = view_.sampleRate;   // silnik renderuje w stalej czestotliwosci; resampler miniaudio/system dopasowuje kodek
    auto r = audio_.open(audioCfg_);
    bool fellBack = r.ok() && r.value().fellBackToDefault;
    std::string firstError = r.ok() ? std::string() : r.error().message;
    if (!r.ok() && !audioCfg_.deviceId.empty()) {   // wybrane urzadzenie niedostepne: wracamy do domyslnego
        audio_out::Config def = audioCfg_;
        def.deviceId.clear();
        r = audio_.open(def);
        fellBack = r.ok();   // [E3-sec] tylko po UDANYM drugim open
    }
    if (!r.ok() && audioCfg_.backend != audio_out::Config::Backend::Null) {   // oba nieudane: wyjscie Null (bez dzwieku)
        audio_out::Config nul = audioCfg_;
        nul.backend = audio_out::Config::Backend::Null;
        nul.deviceId.clear();
        auto rn = audio_.open(nul);
        if (rn.ok()) {
            const std::string msg = r.error().message.empty() ? firstError : r.error().message;
            audioFellBack_ = false;
            audioNoOutput_ = true;   // UI pokazuje "brak wyjscia"; ponawiane w pump() i przy Confirm w wierszu urzadzenia
            audioRetryAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
            audioError_ = msg;
            const auto s = audio_.start();
            if (!s.ok()) audioError_ = s.error().message;
            return;
        }
    }
    audioFellBack_ = fellBack;
    if (!r.ok()) {
        audioNoOutput_ = true;   // takze Null nie dziala: ponawiaj
        audioRetryAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
        audioError_ = r.error().message;
        return;
    }
    const bool wasNoOutput = audioNoOutput_;
    audioNoOutput_ = false;
    audioError_.clear();
    if (audioFellBack_ && !wasNoOutput) postNotice(ui::tr(ui::Str::SetAudioFallback), {settings_.audio.device});
    const auto s = audio_.start();
    if (!s.ok()) {
        audioError_ = s.error().message;
        if (!options_.nullAudio) {
            audio_out::Config nul = audioCfg_;
            nul.backend = audio_out::Config::Backend::Null;
            nul.deviceId.clear();
            if (audio_.open(nul).ok()) (void)audio_.start();
            audioNoOutput_ = true;
            audioRetryAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
        }
    }
}

void AppController::selectPlaylist(std::size_t index)
{
    if (!playlistsReady_) return;
    if (model_.setActive(index).ok()) markPlaylistsDirty();
}

void AppController::createPlaylist(const std::string& name)
{
    if (!playlistsReady_) return;
    const std::string n = truncUtf8(trim(name), 200);
    auto r = model_.addPlaylist(n);
    if (!r.ok()) { postNotice(ui::trError(r.error().code), {r.error().message}, true); return; }
    (void)model_.setActive(r.value());
    markPlaylistsDirty();
}

void AppController::renamePlaylist(std::size_t index, const std::string& name)
{
    if (!playlistsReady_ || index >= model_.playlistCount()) return;
    auto r = model_.renamePlaylist(index, truncUtf8(trim(name), 200));
    if (!r.ok()) { postNotice(ui::trError(r.error().code), {r.error().message}, true); return; }
    markPlaylistsDirty();
}

void AppController::deletePlaylist(std::size_t index)
{
    if (!playlistsReady_ || model_.playlistCount() <= 1 || index >= model_.playlistCount()) return;
    if (model_.removePlaylist(index).ok()) markPlaylistsDirty();
}

void AppController::clearPlaylist()
{
    if (!playlistsReady_ || model_.playlistCount() == 0) return;
    const std::size_t ai = model_.activeIndex();
    const std::size_t n = model_.playlist(ai).entries.size();
    if (n > 0 && model_.remove(ai, 0, n).ok()) markPlaylistsDirty();
}

void AppController::requestAddFolder()
{
    if (dialogHandler_) dialogHandler_(DialogRequest::AddFolder);
}

void AppController::requestSelectFoldersRoot()
{
    if (dialogHandler_) dialogHandler_(DialogRequest::SelectFoldersRoot);
}

void AppController::setFoldersRoot(const fs::path& folder)
{
    const bool net = options_.allowNetworkPaths || settings_.library.allowNetworkPaths;
    if (!folder.empty() && (!ui::isPathAllowed(folder, net) || (!net && ui::isNetworkRedirected(folder)))) {
        postNotice(ui::tr(ui::Str::NtScanFailed), {}, true);
        return;
    }
    settings_.library.quickFoldersRoot = folder.empty() ? std::string() : u8(folder);
    if (!folder.empty())
        settings_.library.recentFolders = ui::pushRecentFolder(settings_.library.recentFolders, settings_.library.quickFoldersRoot);
    markSettingsDirty();
}

void AppController::requestImportM3u()
{
    if (dialogHandler_) dialogHandler_(DialogRequest::ImportM3u);
}

void AppController::requestExportM3u()
{
    if (dialogHandler_) dialogHandler_(DialogRequest::ExportM3u);
}

void AppController::cancelScan()
{
    for (ScanEntry& s : scans_) s.job->cancel();
}

void AppController::inspectZipArchive(const fs::path& zipPath)
{
    if (zipPath.empty()) return;
    // Anuluj ewentualne poprzednie zadanie rozpakowywania i posprzataj poprzedni katalog tymczasowy.
    zipCancel_.store(true, std::memory_order_relaxed);
    if (zipThread_.joinable()) zipThread_.join();
    loader::cleanupStagingDir(pendingZipStaging_);
    pendingZipStaging_.clear();
    pendingZipTarget_.clear();
    pendingZipCollectionRoot_.clear();
    pendingZipArchiveName_.clear();
    pendingZipMusicFiles_ = 0;

    fs::path collectionRoot;
    if (!settings_.library.quickFoldersRoot.empty()) {
        const std::string& qr = settings_.library.quickFoldersRoot;
        collectionRoot = fs::path(std::u8string(qr.begin(), qr.end()));
    } else {
#if defined(__ANDROID__)
        std::error_code ec;
        if (fs::is_directory("/storage/emulated/0/Music", ec) || fs::is_directory("/storage/emulated/0", ec)) {
            collectionRoot = fs::path("/storage/emulated/0/Music/ChipJuke");
        } else if (!options_.romDir.empty()) {
            collectionRoot = options_.romDir / "collection";
        } else {
            collectionRoot = zipPath.parent_path();
        }
#else
        collectionRoot = zipPath.parent_path();
#endif
    }

    const std::string folderName = loader::sanitizeArchiveFolderName(zipPath);
    const fs::path targetDir = collectionRoot / fs::path(std::u8string(folderName.begin(), folderName.end()));
    const std::uint64_t jobId = ++zipJobId_;

    fs::path stagingBase = collectionRoot;
    {
        std::error_code ec;
        fs::create_directories(stagingBase, ec);
        if (ec && !options_.romDir.empty()) stagingBase = options_.romDir;
    }
    const fs::path stagingDir = stagingBase / (".chipjuke_unzip_" + std::to_string(jobId));

    const std::string archiveName = u8(zipPath.filename());
    view_.zip.extracting = true;
    view_.zip.archiveName = archiveName;
    view_.zip.readyToInstall = false;
    view_.zip.musicFiles = 0;
    view_.zip.targetDir = targetDir;

    zipCancel_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard lock(zipMutex_);
        zipDone_.reset();
    }

    zipThread_ = std::thread([this, jobId, zipPath, stagingDir, collectionRoot, targetDir, archiveName] {
        loader::ZipExtractResult r = loader::extractZipToStaging(zipPath, stagingDir, &zipCancel_);
        {
            std::lock_guard lock(zipMutex_);
            zipDone_ = ZipJobDone{jobId, archiveName, collectionRoot, targetDir, std::move(r)};
        }
        if (wake_) wake_();
    });
}

void AppController::processZip()
{
    std::optional<ZipJobDone> done;
    {
        std::lock_guard lock(zipMutex_);
        if (zipDone_) {
            done = std::move(zipDone_);
            zipDone_.reset();
        }
    }
    if (!done) return;
    if (done->id != zipJobId_) {
        loader::cleanupStagingDir(done->result.stagingDir);
        return;
    }
    view_.zip.extracting = false;
    if (done->result.cancelled) {
        loader::cleanupStagingDir(done->result.stagingDir);
        return;
    }
    if (!done->result.ok) {
        loader::cleanupStagingDir(done->result.stagingDir);
        postNotice(fmt(ui::tr(ui::Str::ZipError), done->archiveName.c_str(), done->result.error.c_str()), {}, true);
        return;
    }
    if (done->result.musicFiles == 0) {
        loader::cleanupStagingDir(done->result.stagingDir);
        postNotice(fmt(ui::tr(ui::Str::ZipNoMusic), done->archiveName.c_str()), {}, false);
        return;
    }

    pendingZipStaging_ = done->result.stagingDir;
    pendingZipTarget_ = done->targetDir;
    pendingZipCollectionRoot_ = done->collectionRoot;
    pendingZipArchiveName_ = done->archiveName;
    pendingZipMusicFiles_ = done->result.musicFiles;

    view_.zip.readyToInstall = true;
    view_.zip.archiveName = done->archiveName;
    view_.zip.musicFiles = done->result.musicFiles;
    view_.zip.targetDir = done->targetDir;
    ++view_.zip.serial;
}

void AppController::confirmZipInstall()
{
    if (!view_.zip.readyToInstall || pendingZipStaging_.empty() || pendingZipTarget_.empty()) {
        cancelZipInstall();
        return;
    }
    std::string err;
    const bool ok = loader::installStagedZip(pendingZipStaging_, pendingZipTarget_, err);
    const fs::path installedDir = pendingZipTarget_;
    const fs::path rootDir = pendingZipCollectionRoot_;
    const std::size_t count = pendingZipMusicFiles_;
    const std::string archName = pendingZipArchiveName_;

    pendingZipStaging_.clear();
    pendingZipTarget_.clear();
    pendingZipCollectionRoot_.clear();
    pendingZipArchiveName_.clear();
    pendingZipMusicFiles_ = 0;

    view_.zip.readyToInstall = false;
    view_.zip.extracting = false;

    if (!ok) {
        postNotice(fmt(ui::tr(ui::Str::ZipError), archName.c_str(), err.c_str()), {}, true);
        return;
    }

    if (settings_.library.quickFoldersRoot.empty() && !rootDir.empty()) {
        settings_.library.quickFoldersRoot = u8(rootDir);
        settings_.library.recentFolders =
            ui::pushRecentFolder(settings_.library.recentFolders, settings_.library.quickFoldersRoot);
        markSettingsDirty();
    }

    view_.zip.installedDir = installedDir;
    ++view_.zip.installedSerial;
    postNotice(fmt(ui::tr(ui::Str::ZipInstalled), u8(installedDir.filename()).c_str(),
                   static_cast<unsigned>(count)),
               {}, false);
}

void AppController::cancelZipInstall()
{
    zipCancel_.store(true, std::memory_order_relaxed);
    if (zipThread_.joinable()) zipThread_.join();
    loader::cleanupStagingDir(pendingZipStaging_);
    pendingZipStaging_.clear();
    pendingZipTarget_.clear();
    pendingZipCollectionRoot_.clear();
    pendingZipArchiveName_.clear();
    pendingZipMusicFiles_ = 0;
    view_.zip.extracting = false;
    view_.zip.readyToInstall = false;
}

} // namespace vgmplay::app
