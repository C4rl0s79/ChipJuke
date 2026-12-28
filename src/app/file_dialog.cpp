#include "file_dialog.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace vgmplay::app {
namespace {

std::atomic<bool> g_open{false};

enum class Kind { Files, Folder, FoldersRoot, Import, Export, ExportAudio };
struct Target {
    AppController* controller;
    Kind kind;
};

std::filesystem::path toPath(const char* utf8)
{
    // Sciezka UTF-8 -> std::filesystem::path (bez strony kodowej ANSI).
    return std::filesystem::path(reinterpret_cast<const char8_t*>(utf8));
}

const char* defaultLocationFor(const AppController& controller, std::string& storage)
{
    storage.clear();
    const auto& lib = controller.settings().library;
    if (!lib.recentFolders.empty()) storage = lib.recentFolders.front();
    else if (!lib.quickFoldersRoot.empty()) storage = lib.quickFoldersRoot;
    return storage.empty() ? nullptr : storage.c_str();
}

void SDLCALL onSelected(void* userdata, const char* const* files, int /*filter*/)
{
    const Target* t = static_cast<const Target*>(userdata);
    if (!files) {
        std::fprintf(stderr, "SDL dialog: %s\n", SDL_GetError());
    } else if (files[0]) {
        switch (t->kind) {
        case Kind::Files: {
            std::vector<std::filesystem::path> paths;
            for (int i = 0; files[i]; ++i) paths.push_back(toPath(files[i]));
            if (!paths.empty() && paths.front().has_parent_path())
                t->controller->recordRecentFolder(paths.front().parent_path());
            t->controller->submitPaths(std::move(paths));
            break;
        }
        case Kind::Folder: {
            std::vector<std::filesystem::path> paths;
            for (int i = 0; files[i]; ++i) paths.push_back(toPath(files[i]));
            if (!paths.empty()) t->controller->recordRecentFolder(paths.front());
            t->controller->submitPaths(std::move(paths));
            break;
        }
        case Kind::FoldersRoot: {
            const std::filesystem::path dir = toPath(files[0]);
            t->controller->recordRecentFolder(dir);
            t->controller->submitFoldersRoot(dir);
            break;
        }
        case Kind::Import: {
            const std::filesystem::path f = toPath(files[0]);
            if (f.has_parent_path()) t->controller->recordRecentFolder(f.parent_path());
            t->controller->submitImportM3u(f);
            break;
        }
        case Kind::Export: {
            const std::filesystem::path f = toPath(files[0]);
            if (f.has_parent_path()) t->controller->recordRecentFolder(f.parent_path());
            t->controller->submitExportM3u(f, true);   // systemowe okno potwierdzilo zastapienie
            break;
        }
        case Kind::ExportAudio: {
            const std::filesystem::path f = toPath(files[0]);
            if (f.has_parent_path()) t->controller->recordRecentFolder(f.parent_path());
            t->controller->submitExportAudioTarget(f);
            break;
        }
        }
    }
    g_open.store(false);
}

bool begin()
{
    bool expected = false;
    return g_open.compare_exchange_strong(expected, true);
}

} // namespace

void showOpenFileDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::Files};
    static const SDL_DialogFileFilter filters[] = {
        {"Chiptune & Tracker (*.vgm, *.vgz, *.s98, *.dro, *.gym, *.sid, *.psf, *.nsf, *.spc, *.mod, *.xm, ...)",
         "vgm;vgz;vgm.gz;s98;s98.gz;dro;dro.gz;gym;gym.gz;sid;psid;rsid;sid.gz;psid.gz;rsid.gz;"
         "psf;minipsf;psf.gz;minipsf.gz;"
         "nsf;nsfe;spc;gbs;hes;ay;kss;sap;nsf.gz;nsfe.gz;spc.gz;gbs.gz;hes.gz;ay.gz;kss.gz;sap.gz;"
         "mod;xm;s3m;it;mptm;stm;stx;mtm;med;okt;669;ult;far;mdl;ams;dbm;digi;dmf;dsm;dtm;gdm;j2b;m15;mo3;mt2;"
         "nst;oxm;plm;psm;pt36;ptm;sfx;stk;stp;umx;wow;mdz;s3z;xmz;itz;mptmz;mod.gz;xm.gz;s3m.gz;it.gz;mptm.gz"},
        {"VGM / S98 / DRO / GYM (*.vgm, *.vgz, *.s98, *.dro, *.gym, *.gz)",
         "vgm;vgz;vgm.gz;s98;s98.gz;dro;dro.gz;gym;gym.gz"},
        {"Commodore 64 SID (*.sid, *.psid, *.rsid, *.gz)",
         "sid;psid;rsid;sid.gz;psid.gz;rsid.gz"},
        {"PlayStation PSF (*.psf, *.minipsf, *.gz)",
         "psf;minipsf;psf.gz;minipsf.gz"},
        {"Game Music Emu (*.nsf, *.nsfe, *.spc, *.gbs, *.hes, *.ay, *.kss, *.sap, *.gz)",
         "nsf;nsfe;spc;gbs;hes;ay;kss;sap;nsf.gz;nsfe.gz;spc.gz;gbs.gz;hes.gz;ay.gz;kss.gz;sap.gz"},
        {"Tracker Modules (*.mod, *.xm, *.s3m, *.it, *.mptm, *.med, *.mo3, ...)",
         "mod;xm;s3m;it;mptm;stm;stx;mtm;med;okt;669;ult;far;mdl;ams;dbm;digi;dmf;dsm;dtm;gdm;j2b;m15;mo3;mt2;"
         "nst;oxm;plm;psm;pt36;ptm;sfx;stk;stp;umx;wow;mdz;s3z;xmz;itz;mptmz;mod.gz;xm.gz;s3m.gz;it.gz;mptm.gz"},
        {"All files", "*"},
    };
    static std::string defLoc;
    SDL_ShowOpenFileDialog(onSelected, &target, window, filters,
                           static_cast<int>(sizeof(filters) / sizeof(filters[0])),
                           defaultLocationFor(controller, defLoc), true);
}

void showOpenFolderDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::Folder};
    static std::string defLoc;
    SDL_ShowOpenFolderDialog(onSelected, &target, window, defaultLocationFor(controller, defLoc), false);
}

void showSelectFoldersRootDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::FoldersRoot};
    static std::string defLoc;
    defLoc = controller.settings().library.quickFoldersRoot;
    const char* loc = !defLoc.empty() ? defLoc.c_str() : defaultLocationFor(controller, defLoc);
    SDL_ShowOpenFolderDialog(onSelected, &target, window, loc, false);
}

void showImportM3uDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::Import};
    static const SDL_DialogFileFilter filters[] = {
        {"M3U / M3U8", "m3u;m3u8"},
        {"All files", "*"},
    };
    static std::string defLoc;
    SDL_ShowOpenFileDialog(onSelected, &target, window, filters,
                           static_cast<int>(sizeof(filters) / sizeof(filters[0])),
                           defaultLocationFor(controller, defLoc), false);
}

void showExportM3uDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::Export};
    static const SDL_DialogFileFilter filters[] = {
        {"M3U8 (UTF-8)", "m3u8"},
        {"M3U", "m3u"},
    };
    SDL_ShowSaveFileDialog(onSelected, &target, window, filters,
                           static_cast<int>(sizeof(filters) / sizeof(filters[0])), "playlist.m3u8");
}

void showExportWavDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::ExportAudio};
    static const SDL_DialogFileFilter filters[] = {
        {"WAV audio (*.wav)", "wav"},
    };
    static std::string suggested;
    suggested = controller.pendingExportSuggestedName();
    SDL_ShowSaveFileDialog(onSelected, &target, window, filters, 1, suggested.c_str());
}

void showExportMidiDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::ExportAudio};
    static const SDL_DialogFileFilter filters[] = {
        {"Standard MIDI (*.mid)", "mid"},
    };
    static std::string suggested;
    suggested = controller.pendingExportSuggestedName();
    SDL_ShowSaveFileDialog(onSelected, &target, window, filters, 1, suggested.c_str());
}

void showExportAudioFolderDialog(SDL_Window* window, AppController& controller)
{
    if (!begin()) return;
    static Target target;
    target = {&controller, Kind::ExportAudio};
    static std::string defLoc;
    SDL_ShowOpenFolderDialog(onSelected, &target, window, defaultLocationFor(controller, defLoc), false);
}

} // namespace vgmplay::app
