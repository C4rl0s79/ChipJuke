// vgmplay - Android entry point: SDL3 + Dear ImGui (OpenGL ES 3.0) + AppController.
#include "app_controller.h"

#include "vgmplay_ui/file_browser.h"
#include "vgmplay_ui/nav_input.h"
#include "vgmplay_ui/player_screen.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay_ui/theme.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_system.h>
#include <GLES3/gl3.h>
#include <jni.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> loadAssetFile(const char* assetPath)
{
    SDL_IOStream* io = SDL_IOFromFile(assetPath, "rb");
    if (!io) return {};
    const Sint64 sz = SDL_GetIOSize(io);
    if (sz <= 0 || sz > 32 * 1024 * 1024) {
        SDL_CloseIO(io);
        return {};
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    const std::size_t got = SDL_ReadIO(io, buf.data(), buf.size());
    SDL_CloseIO(io);
    buf.resize(got);
    return buf;
}

struct CoverArtCacheGl {
    GLuint tex = 0;
    int width = 0;
    int height = 0;
    std::filesystem::path lastDir;
    bool hasDir = false;

    void reset() noexcept
    {
        if (tex != 0) {
            glDeleteTextures(1, &tex);
            tex = 0;
        }
        width = 0;
        height = 0;
        lastDir.clear();
        hasDir = false;
    }

    static std::filesystem::path findPngInDir(const std::filesystem::path& dir)
    {
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec)) return {};
        std::vector<std::filesystem::path> pngs;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            std::string ext = entry.path().extension().string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext == ".png") {
                const auto fsz = entry.file_size(ec);
                if (!ec && fsz > 0 && fsz <= 16u * 1024u * 1024u) pngs.push_back(entry.path());
            }
        }
        if (pngs.empty()) return {};
        std::sort(pngs.begin(), pngs.end());
        std::string dirLower = dir.filename().string();
        for (char& c : dirLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const auto& p : pngs) {
            std::string stem = p.stem().string();
            for (char& c : stem) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (stem == dirLower || stem == "cover" || stem == "folder" || stem == "title" || stem == "front")
                return p;
        }
        return pngs.front();
    }

    void update(const std::shared_ptr<const vgmplay::loader::LoadedTrack>& track)
    {
        const std::filesystem::path dir =
            (track && !track->path.empty()) ? track->path.parent_path() : std::filesystem::path{};
        if (hasDir && dir == lastDir) return;
        hasDir = true;
        lastDir = dir;
        if (tex != 0) {
            glDeleteTextures(1, &tex);
            tex = 0;
        }
        width = 0;
        height = 0;
        if (dir.empty()) return;
        const std::filesystem::path png = findPngInDir(dir);
        if (png.empty()) return;

        SDL_Surface* raw = SDL_LoadPNG(png.c_str());
        if (!raw) return;
        SDL_Surface* rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(raw);
        if (!rgba) return;

        if (rgba->w > 0 && rgba->h > 0 && rgba->w <= 4096 && rgba->h <= 4096) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, rgba->pitch / 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rgba->w, rgba->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba->pixels);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
            width = rgba->w;
            height = rgba->h;
        }
        SDL_DestroySurface(rgba);
    }

    std::uintptr_t textureId() const noexcept { return static_cast<std::uintptr_t>(tex); }
};

float queryScreenDiagonalInches()
{
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return 0.0f;
    float inches = 0.0f;
    jclass cls = env->GetObjectClass(activity);
    if (cls) {
        jmethodID mid = env->GetMethodID(cls, "getScreenDiagonalInches", "()F");
        if (mid) inches = env->CallFloatMethod(activity, mid);
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    return inches;
}

} // namespace

int main(int /*argc*/, char* /*argv*/[])
{
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight Portrait PortraitUpsideDown");

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("ChipJuke: SDL_Init failed: %s", SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    SDL_Window* window = SDL_CreateWindow("ChipJuke", 1280, 720,
                                          SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_Log("ChipJuke: SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_GLContext glCtx = SDL_GL_CreateContext(window);
    if (!glCtx) {
        SDL_Log("ChipJuke: SDL_GL_CreateContext failed: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_GL_MakeCurrent(window, glCtx);
    // Wylaczamy blokujacy VSync EGL (na Xiaomi HyperOS DFPS potrafi zrzucic eglSwapBuffers do 5 Hz)
    // i utrzymujemy stale 120 FPS precyzyjnym frame-pacerem ponizej.
    SDL_GL_SetSwapInterval(0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
    io.ConfigInputTrickleEventQueue = false;

    std::vector<std::uint8_t> fontBytes = loadAssetFile("fonts/BIZUDGothic-Regular.ttf");
    vgmplay::ui::installFont(io, fontBytes.empty() ? nullptr : fontBytes.data(),
                             static_cast<int>(fontBytes.size()));

    auto computeTouchScale = [](SDL_Window* win) -> float {
        int winW = 0, winH = 0;
        SDL_GetWindowSize(win, &winW, &winH);
        const float shortSide = static_cast<float>(std::min(winW, winH));
        if (shortSide <= 100.0f) return 1.0f;
        // Telefon/tablet ogladany z bliska: celujemy w ~44 bazowe linie na wysokosc ekranu
        // niezaleznie od tego, czy SDL zwraca rozmiar w dp czy w pikselach (shortSide / 704).
        return std::clamp(shortSide / 704.0f, 0.55f, 2.0f);
    };

    float dpiScale = computeTouchScale(window);
    vgmplay::ui::applyTheme(dpiScale);

    const float diagInches = queryScreenDiagonalInches();
    const bool phoneMode = (diagInches > 0.5f && diagInches < 7.0f);
    SDL_Log("ChipJuke: screen diagonal = %.2f in (phoneMode=%d)", diagInches, phoneMode ? 1 : 0);

    ImGui_ImplSDL3_InitForOpenGL(window, glCtx);
    ImGui_ImplOpenGL3_Init("#version 300 es");

    const char* internalPath = SDL_GetAndroidInternalStoragePath();
    std::filesystem::path dataDir = internalPath ? std::filesystem::path(internalPath) : std::filesystem::path("/data/local/tmp/chipjuke");
    std::error_code ec;
    std::filesystem::create_directories(dataDir, ec);

    vgmplay::app::ControllerOptions opts;
    opts.settingsFile = dataDir / "settings.json";
    opts.romDir = dataDir;

    auto controller = std::make_unique<vgmplay::app::AppController>(opts);
    const std::uint32_t wakeEvent = SDL_RegisterEvents(1);
    controller->setWakeCallback([wakeEvent] {
        SDL_Event e{};
        e.type = wakeEvent;
        SDL_PushEvent(&e);
    });

    vgmplay::ui::NavInput nav;
    vgmplay::ui::PlayerScreen screen;
    CoverArtCacheGl coverArt;

    // Na Androidzie wszystkie okna wyboru plikow/folderow kierujemy do wbudowanej przegladarki plikow.
    controller->setOpenDialogHandler([&] {
        screen.openBrowser(vgmplay::ui::BrowserMode::AddFiles, controller->view());
    });
    controller->setDialogHandler([&](vgmplay::app::DialogRequest req) {
        using DR = vgmplay::app::DialogRequest;
        using BM = vgmplay::ui::BrowserMode;
        if (req == DR::AddFolder) screen.openBrowser(BM::AddFolder, controller->view());
        else if (req == DR::ImportM3u) screen.openBrowser(BM::ImportM3u, controller->view());
        else if (req == DR::ExportM3u) screen.openBrowser(BM::ExportM3u, controller->view());
        else if (req == DR::ExportWavFile || req == DR::ExportMidiFile ||
                 req == DR::ExportWavFolder || req == DR::ExportMidiFolder) {
            std::filesystem::path baseDir("/storage/emulated/0/Download/ChipJuke");
            std::error_code ec;
            std::filesystem::create_directories(baseDir, ec);
            if (ec) {
                if (const char* ext = SDL_GetAndroidExternalStoragePath()) {
                    baseDir = std::filesystem::path(ext) / "Exports";
                    std::filesystem::create_directories(baseDir, ec);
                }
            }
            const char* fmtDir = (req == DR::ExportWavFile || req == DR::ExportWavFolder) ? "wav" : "midi";
            std::string sub = controller->pendingExportSubdir();
            for (char& ch : sub) {
                if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
                    ch == '<' || ch == '>' || ch == '|') {
                    ch = '_';
                }
            }
            const std::filesystem::path targetDir = baseDir / fmtDir / std::filesystem::path(reinterpret_cast<const char8_t*>(sub.c_str()));
            std::filesystem::create_directories(targetDir, ec);
            if (req == DR::ExportWavFile || req == DR::ExportMidiFile) {
                controller->submitExportAudioTarget(targetDir / std::filesystem::path(reinterpret_cast<const char8_t*>(controller->pendingExportSuggestedName().c_str())));
            } else {
                controller->submitExportAudioTarget(targetDir);
            }
        }
        else if (req == DR::SelectFoldersRoot) screen.openBrowser(BM::SelectFoldersRoot, controller->view());
    });

    const bool firstRun = !std::filesystem::exists(opts.settingsFile, ec);
    if (!controller->start()) {
        SDL_Log("ChipJuke: AppController::start failed");
    }
    if (firstRun) {
        vgmplay::settings::Settings s = controller->settings();
        s.ui.layout = vgmplay::settings::UiLayout::PianoRoll;
        s.ui.masterScopeView = vgmplay::settings::MasterScopeView::RainbowEq;
        controller->applySettings(s);
    }

    const int stripChoice = static_cast<int>(controller->settings().ui.scopeBar);
    screen.setScopeStrip(stripChoice == 1 ? vgmplay::ui::ScopeStrip::Large
                         : stripChoice == 2 ? vgmplay::ui::ScopeStrip::Hidden
                                              : vgmplay::ui::ScopeStrip::Small);

    bool running = true;
    bool background = false;
    int settle = 12;
    std::uint64_t fpsStart = SDL_GetTicks();
    int fpsFrames = 0;
    float fps = 0.0f;

    // Stan gestu przewijania palcem (pionowy drag -> 1 sklejony MouseWheel na klatke; brak laga na 480 Hz dotyku).
    SDL_FingerID activeFinger = 0;
    float touchStartX = 0.0f, touchStartY = 0.0f, touchLastY = 0.0f;
    bool touchScrollActive = false;
    bool suppressNextTouchMouseUp = false;
    bool frameTouchScrolled = false;
    float frameTouchX = 0.0f, frameTouchY = 0.0f, frameTouchWheelY = 0.0f;

    auto handle = [&](SDL_Event& e) {
        // Systemowy przycisk Wstecz (Android Back): zamyka modale lub otwiera Menu.
        if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
            e.key.scancode == SDL_SCANCODE_AC_BACK) {
            if (e.type == SDL_EVENT_KEY_DOWN && !screen.modalOpen()) {
                screen.openSettings();
                settle = 12;
                return;
            }
            e.key.scancode = SDL_SCANCODE_ESCAPE;
            e.key.key = SDLK_ESCAPE;
        }

        // Gest przewijania palcem w pionie -> MouseWheel (z tlumieniem przypadkowego klikniecia).
        if (e.type == SDL_EVENT_FINGER_DOWN) {
            background = false;
            if (activeFinger == 0) {
                int winW = 1, winH = 1;
                SDL_GetWindowSize(window, &winW, &winH);
                activeFinger = e.tfinger.fingerID;
                touchStartX = e.tfinger.x * static_cast<float>(winW);
                touchStartY = e.tfinger.y * static_cast<float>(winH);
                touchLastY = touchStartY;
                touchScrollActive = false;
                suppressNextTouchMouseUp = false;
            }
        } else if (e.type == SDL_EVENT_FINGER_MOTION && e.tfinger.fingerID == activeFinger) {
            int winW = 1, winH = 1;
            SDL_GetWindowSize(window, &winW, &winH);
            const float px = e.tfinger.x * static_cast<float>(winW);
            const float py = e.tfinger.y * static_cast<float>(winH);
            const float dx = px - touchStartX;
            const float dyTotal = py - touchStartY;
            if (!touchScrollActive && std::abs(dyTotal) > 12.0f * dpiScale &&
                std::abs(dyTotal) > std::abs(dx)) {
                touchScrollActive = true;
                ImGui::GetIO().AddMouseButtonEvent(0, false);
            }
            if (touchScrollActive) {
                const float dy = py - touchLastY;
                // Sklejamy wszystkie probki FINGER_MOTION (np. 480 Hz) w jedno zdarzenie na klatke!
                frameTouchScrolled = true;
                frameTouchX = px;
                frameTouchY = py;
                frameTouchWheelY += dy / (12.0f * dpiScale);
                touchLastY = py;
                settle = 12;
                return;
            }
            touchLastY = py;
        } else if ((e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) &&
                   e.tfinger.fingerID == activeFinger) {
            const bool wasScrolling = touchScrollActive;
            activeFinger = 0;
            touchScrollActive = false;
            if (wasScrolling) {
                suppressNextTouchMouseUp = true;
                settle = 12;
                return;
            }
        } else if (suppressNextTouchMouseUp &&
                   e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.which == SDL_TOUCH_MOUSEID) {
            suppressNextTouchMouseUp = false;
            return;
        } else if (touchScrollActive &&
                   (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                    e.type == SDL_EVENT_MOUSE_MOTION) &&
                   ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
                    (e.type != SDL_EVENT_MOUSE_MOTION && e.button.which == SDL_TOUCH_MOUSEID))) {
            return;
        }

        ImGui_ImplSDL3_ProcessEvent(&e);
        const bool typing = e.type == SDL_EVENT_KEY_DOWN && ImGui::GetIO().WantTextInput;
        if (!typing) nav.handleEvent(e, SDL_GetTicks());
        if (typing) { settle = 12; return; }
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        case SDL_EVENT_TERMINATING:
            running = false;
            break;
        case SDL_EVENT_DID_ENTER_BACKGROUND:
        case SDL_EVENT_WINDOW_MINIMIZED:
            background = true;
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (background) {
                background = false;
                SDL_GL_MakeCurrent(window, glCtx);
            }
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            const float sc = computeTouchScale(window);
            if (std::abs(sc - dpiScale) > 0.05f) {
                dpiScale = sc;
                vgmplay::ui::applyTheme(dpiScale);
            }
            break;
        }
        default:
            break;
        }
        settle = 12;
    };

    while (running) {
        const std::uint64_t frameStartNs = SDL_GetTicksNS();
        const bool animating = screen.wantsAnimation(controller->view()) || nav.anyHeld() || settle > 0;
        SDL_Event e;
        frameTouchScrolled = false;
        frameTouchWheelY = 0.0f;
        if (background) {
            if (SDL_WaitEventTimeout(&e, 250)) handle(e);
        } else if (!animating) {
            if (SDL_WaitEventTimeout(&e, 200)) handle(e);
        }
        while (SDL_PollEvent(&e)) handle(e);
        if (!running) break;
        if (frameTouchScrolled && frameTouchWheelY != 0.0f) {
            ImGuiIO& curIo = ImGui::GetIO();
            curIo.AddMousePosEvent(frameTouchX, frameTouchY);
            curIo.AddMouseWheelEvent(0.0f, frameTouchWheelY);
        }

        controller->pump();
        if (background) {
            controller->setChannelScopesVisible(false);
            continue;
        }

        const std::uint64_t now = SDL_GetTicks();
        nav.update(now);

        const bool idle = !(screen.wantsAnimation(controller->view()) || nav.anyHeld() || settle > 0);
        if (settle > 0) --settle;

        coverArt.update(controller->view().track);
        controller->setCoverArt(coverArt.textureId(), coverArt.width, coverArt.height);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        screen.frame(nav, controller->view(), *controller, {fps, idle, phoneMode});
        ImGui::Render();

        int fbW = 0, fbH = 0;
        SDL_GetWindowSizeInPixels(window, &fbW, &fbH);
        glViewport(0, 0, fbW, fbH);
        const ImVec4& bg = vgmplay::ui::palette().window;
        glClearColor(bg.x, bg.y, bg.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);

        if (animating) {
            constexpr std::uint64_t kTargetFrameNs = 8333333ull; // 120 FPS
            const std::uint64_t elapsedNs = SDL_GetTicksNS() - frameStartNs;
            if (elapsedNs < kTargetFrameNs) {
                SDL_DelayNS(kTargetFrameNs - elapsedNs);
            }
        }

        ++fpsFrames;
        const std::uint64_t t = SDL_GetTicks();
        if (t - fpsStart >= 1000) {
            fps = static_cast<float>(fpsFrames) * 1000.0f / static_cast<float>(t - fpsStart);
            fpsFrames = 0;
            fpsStart = t;
        }
    }

    controller.reset();
    coverArt.reset();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DestroyContext(glCtx);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
