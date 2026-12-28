#include "io_worker.h"

#include "fs_util.hpp"
#include "vgmplay_ui/file_browser.h"
#include "vgmplay_ui/track_meta.h"

#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace vgmplay::app {
namespace fs = std::filesystem;

IoWorker::IoWorker(Paths paths, std::function<void()> wake)
    : paths_(std::move(paths)), allowNetwork_(paths_.allowNetworkPaths), wake_(std::move(wake)), thread_([this] { loop(); })
{
}

IoWorker::~IoWorker()
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
        cancel_.requestCancel();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void IoWorker::loadPlaylists()
{
    {
        std::lock_guard lock(mutex_);
        loadPlaylists_ = true;
    }
    cv_.notify_one();
}

void IoWorker::saveSettings(settings::Settings s)
{
    {
        std::lock_guard lock(mutex_);
        pendingSettings_ = std::move(s);
    }
    cv_.notify_one();
}

void IoWorker::savePlaylists(playlist::PlaylistModel m)
{
    {
        std::lock_guard lock(mutex_);
        pendingPlaylists_ = std::move(m);
    }
    cv_.notify_one();
}

void IoWorker::queueMeta(std::vector<fs::path> paths)
{
    {
        std::lock_guard lock(mutex_);
        for (auto& p : paths) {
            if (!metaQueued_.insert(ui::pathKey(p)).second) continue;
            metaQueue_.push_back(std::move(p));
        }
    }
    cv_.notify_one();
}

void IoWorker::queueMetaDownload(fs::path path)
{
    {
        std::lock_guard lock(mutex_);
        downloadQueue_.push_back(std::move(path));
    }
    cv_.notify_one();
}

void IoWorker::importM3u(fs::path file, bool separatePlaylist)
{
    {
        std::lock_guard lock(mutex_);
        importQueue_.push_back(ImportJob{std::move(file), separatePlaylist});
    }
    cv_.notify_one();
}

void IoWorker::exportM3u(fs::path file, std::string text, bool overwrite)
{
    {
        std::lock_guard lock(mutex_);
        exportQueue_.push_back(ExportJob{std::move(file), std::move(text), overwrite});
    }
    cv_.notify_one();
}

void IoWorker::queueAudioExport(AudioExportJob job)
{
    {
        std::lock_guard lock(mutex_);
        audioExportQueue_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void IoWorker::classifyPaths(std::vector<fs::path> paths, std::string tag)
{
    {
        std::lock_guard lock(mutex_);
        classifyQueue_.emplace_back(std::move(paths), std::move(tag));
    }
    cv_.notify_one();
}

IoResults IoWorker::take()
{
    std::lock_guard lock(mutex_);
    IoResults out = std::move(results_);
    results_ = IoResults{};
    wakePending_.store(false);
    return out;
}

void IoWorker::post(IoResults& add)
{
    {
        std::lock_guard lock(mutex_);
        if (add.playlists) results_.playlists = std::move(add.playlists);
        for (auto& m : add.meta) results_.meta.push_back(std::move(m));
        for (auto& i : add.imports) results_.imports.push_back(std::move(i));
        for (auto& e : add.exports) results_.exports.push_back(std::move(e));
        for (auto& ae : add.audioExports) results_.audioExports.push_back(std::move(ae));
        for (auto& c : add.classified) results_.classified.push_back(std::move(c));
        for (auto& t : add.classifiedTags) results_.classifiedTags.push_back(std::move(t));
        for (auto& f : add.saveFailures) results_.saveFailures.push_back(std::move(f));
    }
    if (!wakePending_.exchange(true) && wake_) wake_();
}

namespace {

// Czyta plik z limitem rozmiaru; tooBig = true, gdy wiekszy (wtedy nic nie jest wczytywane).
bool readLimited(const fs::path& file, std::uintmax_t limit, std::string& out, bool& tooBig, Error& err)
{
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec) { err = makeError(ErrorCode::NotFound, "cannot stat file"); return false; }
    if (size > limit) { tooBig = true; return false; }
    std::ifstream f(file, std::ios::binary);
    if (!f) { err = makeError(ErrorCode::NotFound, "cannot open file"); return false; }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (out.size() > limit) { out.clear(); tooBig = true; return false; }   // plik urosl w trakcie
    return true;
}

} // namespace

void IoWorker::loop()
{
    library::MetaCache cache;
    bool cacheLoaded = false;
    std::size_t cacheDirty = 0;

    auto flushCache = [&] {
        if (paths_.cache.empty() || cacheDirty == 0) return;
        (void)library::saveMetaCacheFile(paths_.cache, cache);
        cacheDirty = 0;
    };

    for (;;) {
        std::optional<settings::Settings> st;
        std::optional<playlist::PlaylistModel> pl;
        bool doLoad = false;
        std::optional<ImportJob> imp;
        std::optional<ExportJob> exp;
        std::optional<AudioExportJob> aexp;
        std::optional<std::pair<std::vector<fs::path>, std::string>> cls;
        std::optional<fs::path> meta;
        bool allowCloud = false;
        bool quitting = false;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] {
                return quit_ || pendingSettings_ || pendingPlaylists_ || loadPlaylists_ || !importQueue_.empty() ||
                       !exportQueue_.empty() || !audioExportQueue_.empty() || !classifyQueue_.empty() ||
                       !metaQueue_.empty() || !downloadQueue_.empty();
            });
            quitting = quit_;
            st = std::move(pendingSettings_);
            pendingSettings_.reset();
            pl = std::move(pendingPlaylists_);
            pendingPlaylists_.reset();
            if (!quitting) {
                doLoad = loadPlaylists_;
                loadPlaylists_ = false;
                if (!importQueue_.empty()) {
                    imp = std::move(importQueue_.front());
                    importQueue_.pop_front();
                } else if (!exportQueue_.empty()) {
                    exp = std::move(exportQueue_.front());
                    exportQueue_.pop_front();
                } else if (!audioExportQueue_.empty()) {
                    aexp = std::move(audioExportQueue_.front());
                    audioExportQueue_.pop_front();
                } else if (!classifyQueue_.empty()) {
                    cls = std::move(classifyQueue_.front());
                    classifyQueue_.pop_front();
                } else if (!doLoad && !st && !pl && !downloadQueue_.empty()) {
                    meta = std::move(downloadQueue_.front());
                    downloadQueue_.pop_front();
                    allowCloud = true;
                } else if (!doLoad && !st && !pl && !metaQueue_.empty()) {
                    meta = std::move(metaQueue_.front());
                    metaQueue_.pop_front();
                    metaQueued_.erase(ui::pathKey(*meta));
                }
            }
        }

        IoResults out;
        // 1) zapisy zawsze pierwsze: dane uzytkownika sa wazniejsze niz metadane
        if (st && !paths_.settings.empty()) {
            auto r = settings::saveSettings(paths_.settings, *st);
            if (!r.ok()) out.saveFailures.push_back({"settings", r.error()});
        }
        if (pl && !paths_.playlists.empty()) {
            auto r = playlist::savePlaylistsFile(paths_.playlists, *pl);
            if (!r.ok()) out.saveFailures.push_back({"playlists", r.error()});
        }
        if (quitting) {
            flushCache();
            return;
        }
        // 2) wczytanie playlist
        if (doLoad) {
            if (paths_.playlists.empty()) out.playlists.emplace(playlist::PlaylistModel{});
            else out.playlists.emplace(playlist::loadPlaylistsFile(paths_.playlists, playlist::PlaylistLoadOptions{allowNetwork_.load(std::memory_order_relaxed)}));
        }
        // 3) M3U
        if (imp) {
            ImportDone d;
            d.file = imp->file;
            d.separatePlaylist = imp->separatePlaylist;
            std::string text;
            Error err;
            if (!readLimited(imp->file, kMaxM3uBytes, text, d.tooBig, err)) {
                if (!d.tooBig) d.result.emplace(err);
            } else {
                playlist::M3uImportOptions o;
                o.baseDir = imp->file.parent_path();
                o.allowedRoot = o.baseDir;
                d.result.emplace(playlist::importM3u(text, o));
            }
            out.imports.push_back(std::move(d));
        }
        if (exp) {
            ExportDone d;
            d.file = exp->file;
            if (exp->overwrite) {
                // Systemowe okno zapisu: uzytkownik potwierdzil zastapienie, wiec atomowa zamiana (stara albo nowa tresc).
                auto r = fsutil::atomicWriteFile(exp->file, exp->text);
                if (r.ok()) d.written = exp->file;
                else d.error = r.error();
            } else {
                // Nazwa wolna jest wybierana TERAZ i plik powstaje bez nadpisywania (MoveFileExW bez REPLACE_EXISTING).
                auto r = fsutil::createFileExclusive(exp->file, exp->text);
                if (r.ok()) d.written = std::move(r.value());
                else d.error = r.error();
            }
            out.exports.push_back(std::move(d));
        }
        if (aexp) {
            AudioExportDone d;
            d.format = aexp->format;
            d.isFolder = aexp->isFolder;
            d.outPath = aexp->outPath;
            const bool net = allowNetwork_.load(std::memory_order_relaxed);
            auto runOne = [&](const loader::LoadedTrack& tr, std::uint16_t sub, const fs::path& dst) {
                if (aexp->format == ExportFormat::Wav) {
                    WavExportOptions wopts = aexp->wavOpts;
                    wopts.subtrack = sub;
                    return exportTrackToWav(tr, dst, wopts, &cancel_);
                }
                auto mr = exportTrackToMidi(tr, sub, dst, &cancel_);
                if (!mr) return Result<void>(mr.error());
                d.exportedMidiTracks += mr.value().exportedTracks;
                d.skippedMidiChannels += mr.value().skippedChannels;
                return Result<void>{};
            };

            if (!aexp->isFolder) {
                if (!ui::isPathAllowed(aexp->sourcePath, net) || (!net && ui::isNetworkRedirected(aexp->sourcePath))) {
                    d.error = makeError(ErrorCode::PathRejected, "source path rejected");
                } else {
                    const std::uint16_t reqSub = aexp->explicitSubtrack ? aexp->subtrack : loader::kDefaultSubtrack;
                    auto lr = loader::loadTrackFromFile(aexp->sourcePath, format::Limits{}, cancel_, reqSub);
                    if (!lr) {
                        d.error = lr.error();
                    } else {
                        const auto& tr = lr.value();
                        auto er = runOne(tr, tr.subtrack, aexp->outPath);
                        if (er) d.exportedFiles = 1;
                        else d.error = er.error();
                    }
                }
            } else {
                if (!ui::isPathAllowed(aexp->sourcePath, net) || (!net && ui::isNetworkRedirected(aexp->sourcePath))) {
                    d.error = makeError(ErrorCode::PathRejected, "source folder rejected");
                } else {
                    std::error_code ec;
                    fs::create_directories(aexp->outPath, ec);
                    const auto exts = format::supportedExtensions();
                    std::vector<fs::path> files;
                    for (fs::directory_iterator it(aexp->sourcePath, fs::directory_options::skip_permission_denied, ec);
                         !ec && it != fs::directory_iterator(); it.increment(ec)) {
                        if (cancel_.isCancelled()) break;
                        const fs::path p = it->path();
                        if (!it->is_regular_file(ec)) continue;
                        std::string ext = p.extension().string();
                        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                        if (std::find(exts.begin(), exts.end(), ext) != exts.end())
                            files.push_back(p);
                    }
                    std::sort(files.begin(), files.end());
                    const char* outExt = (aexp->format == ExportFormat::Wav) ? ".wav" : ".mid";
                    for (const fs::path& p : files) {
                        if (cancel_.isCancelled()) break;
                        auto lr = loader::loadTrackFromFile(p, format::Limits{}, cancel_, 0);
                        if (!lr) { ++d.skippedFiles; continue; }
                        const auto& tr = lr.value();
                        const std::uint16_t nSub = tr.subtrackCount > 0 ? tr.subtrackCount : 1u;
                        const std::string stem = p.stem().string();
                        for (std::uint16_t sub = 0; sub < nSub; ++sub) {
                            if (cancel_.isCancelled()) break;
                            std::string fname = stem;
                            if (nSub > 1) fname += "_" + std::to_string(static_cast<unsigned>(sub) + 1u);
                            fname += outExt;
                            auto er = runOne(tr, sub, aexp->outPath / fs::path(reinterpret_cast<const char8_t*>(fname.c_str())));
                            if (er) ++d.exportedFiles;
                            else ++d.skippedFiles;
                        }
                    }
                    if (d.exportedFiles == 0 && d.skippedFiles > 0 && !d.error)
                        d.error = makeError(ErrorCode::DecoderFailure, "no tracks exported from folder");
                }
            }
            out.audioExports.push_back(std::move(d));
        }
        if (cls) {
            std::vector<ClassifiedPath> done;
            done.reserve(cls->first.size());
            const bool net = allowNetwork_.load(std::memory_order_relaxed);
            for (fs::path& p : cls->first) {
                ClassifiedPath c;
                // Bez zgody na siec: ani UNC, ani dysk zmapowany (DRIVE_REMOTE), ani dowiazanie do sieci - nie pytamy serwera
                // o typ (isNetworkRedirected idzie skladnik po skladniku i nie otwiera pelnej sciezki).
                if (ui::isPathAllowed(p, net) && (net || !ui::isNetworkRedirected(p))) {
                    std::error_code ec;
                    c.isDirectory = fs::is_directory(p, ec);
                }
                c.path = std::move(p);
                done.push_back(std::move(c));
            }
            out.classified.push_back(std::move(done));
            out.classifiedTags.push_back(std::move(cls->second));
        }
        // 4) metadane (jeden plik na obieg, zeby zapisy nie czekaly)
        if (meta) {
            if (!cacheLoaded) {
                cacheLoaded = true;
                if (!paths_.cache.empty()) {
                    auto c = library::loadMetaCacheFile(paths_.cache, allowNetwork_.load(std::memory_order_relaxed));
                    if (c.ok()) cache = std::move(c.value());   // uszkodzony = pusty (nic waznego tam nie ma)
                }
            }
            const std::size_t before = cache.size();
            MetaResult m;
            m.path = *meta;
            auto r = cache.getOrRead(*meta, cancel_, allowCloud);
            if (r.ok()) m.meta = std::move(r.value());
            else m.cloud = library::isCloudPlaceholderError(r.error());
            if (cache.size() != before) ++cacheDirty;
            out.meta.push_back(std::move(m));
            bool more;
            {
                std::lock_guard lock(mutex_);
                more = !metaQueue_.empty() || !downloadQueue_.empty();
            }
            if (!more || cacheDirty >= 200) flushCache();
        }
        if (!out.empty()) post(out);
    }
}

} // namespace vgmplay::app
