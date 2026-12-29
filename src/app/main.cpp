// vgmplay - okno aplikacji: SDL3 + Dear ImGui (backend SDL3 + DX11) + AppController.
// main.cpp zajmuje sie oknem, zdarzeniami SDL i petla klatek; logika (silnik, audio, ladowanie)
// jest w AppController, a ekrany (PlayerScreen) widza tylko PlayerView i PlayerActions.
#include "app_controller.h"
#include "app_resources.h"
#include "file_dialog.h"
#include "win_updater.h"

#include "vgmplay_ui/file_browser.h"
#include "vgmplay_ui/nav_input.h"
#include "vgmplay_ui/player_screen.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay/settings.hpp"
#include "vgmplay_ui/theme.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_sdl3.h>

#include <d3d11.h>
#include <dxgi.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

struct D3D {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swapChain;
    ComPtr<ID3D11RenderTargetView> rtv;
    bool occluded = false;
};

void createRenderTarget(D3D& d)
{
    ComPtr<ID3D11Texture2D> back;
    if (SUCCEEDED(d.swapChain->GetBuffer(0, IID_PPV_ARGS(&back))))
        d.device->CreateRenderTargetView(back.Get(), nullptr, &d.rtv);
}

bool createDevice(D3D& d, HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    UINT flags = 0;
#ifndef NDEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    auto tryCreate = [&](D3D_DRIVER_TYPE type, UINT f) {
        return D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, f, levels, 2, D3D11_SDK_VERSION,
                                             &sd, &d.swapChain, &d.device, &got, &d.context);
    };
    HRESULT hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, flags);
    if (FAILED(hr) && flags) hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, 0); // brak warstwy debug
    if (FAILED(hr)) hr = tryCreate(D3D_DRIVER_TYPE_WARP, 0);
    if (FAILED(hr)) return false;
    // Bez obslugi Alt+Enter przez DXGI (okno zarzadzane przez SDL).
    ComPtr<IDXGIFactory> factory;
    if (SUCCEEDED(d.swapChain->GetParent(IID_PPV_ARGS(&factory))))
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    createRenderTarget(d);
    return true;
}

void resizeSwapChain(D3D& d, UINT w, UINT h)
{
    if (!d.swapChain || w == 0 || h == 0) return;
    d.rtv.Reset();
    d.swapChain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    createRenderTarget(d);
}

// Cache tekstury PNG (obrazek z katalogu odtwarzanej gry) dla tla Piano Roll.
// Skanuje katalog wylacznie przy zmianie folderu biezacego utworu; dekoduje przez WIC -> DX11 SRV.
struct CoverArtCache {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID3D11ShaderResourceView> srv;
    int width = 0;
    int height = 0;
    std::filesystem::path lastDir;
    bool hasDir = false;

    void reset() noexcept
    {
        srv.Reset();
        wic.Reset();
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
            const std::wstring ext = entry.path().extension().wstring();
            if (ext.size() == 4 &&
                (ext[0] == L'.') &&
                (std::towlower(ext[1]) == L'p') &&
                (std::towlower(ext[2]) == L'n') &&
                (std::towlower(ext[3]) == L'g')) {
                const auto fsz = entry.file_size(ec);
                if (!ec && fsz > 0 && fsz <= 16u * 1024u * 1024u)
                    pngs.push_back(entry.path());
            }
        }
        if (pngs.empty()) return {};
        std::sort(pngs.begin(), pngs.end());
        // Preferuj plik o nazwie odpowiadajacej katalogowi albo typowej nazwie okladki.
        const std::wstring dirLower = [&] {
            std::wstring s = dir.filename().wstring();
            for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
            return s;
        }();
        for (const auto& p : pngs) {
            std::wstring stem = p.stem().wstring();
            for (wchar_t& c : stem) c = static_cast<wchar_t>(std::towlower(c));
            if (stem == dirLower || stem == L"cover" || stem == L"folder" || stem == L"title" || stem == L"front")
                return p;
        }
        return pngs.front();
    }

    bool loadTexture(ID3D11Device* device, const std::filesystem::path& file)
    {
        if (!device || file.empty()) return false;
        if (!wic) {
            (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&wic)))) {
                return false;
            }
        }
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnLoad, &decoder))) {
            return false;
        }
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(0, &frame))) return false;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 4096 || h > 4096) return false;

        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateFormatConverter(&conv))) return false;
        if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            return false;
        }
        const UINT stride = w * 4u;
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(stride) * h);
        if (FAILED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data())))
            return false;

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA init = {};
        init.pSysMem = pixels.data();
        init.SysMemPitch = stride;

        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(device->CreateTexture2D(&td, &init, &tex))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
        srvd.Format = td.Format;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device->CreateShaderResourceView(tex.Get(), &srvd, &view))) return false;

        srv = std::move(view);
        width = static_cast<int>(w);
        height = static_cast<int>(h);
        return true;
    }

    void update(ID3D11Device* device, const std::shared_ptr<const vgmplay::loader::LoadedTrack>& track)
    {
        const std::filesystem::path dir = (track && !track->path.empty()) ? track->path.parent_path() : std::filesystem::path{};
        if (hasDir && dir == lastDir) return;
        hasDir = true;
        lastDir = dir;
        srv.Reset();
        width = 0;
        height = 0;
        if (dir.empty()) return;
        const std::filesystem::path png = findPngInDir(dir);
        if (!png.empty()) (void)loadTexture(device, png);
    }

    std::uintptr_t textureId() const noexcept { return reinterpret_cast<std::uintptr_t>(srv.Get()); }
};

// Font osadzony jako zasob RCDATA (jeden przenosny plik exe).
const void* loadFontResource(int& size)
{
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_FONT_UI), reinterpret_cast<LPCWSTR>(RT_RCDATA));
    if (!r) return nullptr;
    HGLOBAL g = LoadResource(nullptr, r);
    if (!g) return nullptr;
    size = static_cast<int>(SizeofResource(nullptr, r));
    return LockResource(g);
}

struct CommandLine {
    std::vector<std::filesystem::path> files;   // pliki/foldery z wiersza polecen
    bool pl = false;
    bool nullAudio = false;
    bool allowNetwork = false;
    bool noAutoplay = false;
    bool diag = false;
    bool fakeChannelScopes = false;
    bool fakePattern = false;
    std::optional<vgmplay::ui::BrowserMode> browser;   // DIAGNOSTYKA: --browser=files|folder|import|export otwiera przegladarke plikow przy starcie
    int scopeStrip = -1;             // -1 = z ustawien (ui.scopeBar), 0 = maly, 1 = duzy, 2 = ukryty
    std::optional<unsigned> rowTicks;
    std::optional<std::filesystem::path> settingsDir;   // --settings-dir=<katalog>: settings.json, playlists.json, cache
};

// Argumenty z GetCommandLineW (UTF-16): nazwy plikow spoza strony kodowej ANSI dzialaja poprawnie.
CommandLine parseCommandLine()
{
    CommandLine cl;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return cl;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--pl") cl.pl = true;
        else if (a == L"--null-audio") cl.nullAudio = true;       // bez dzwieku (testy/CI)
        else if (a == L"--allow-network-paths") cl.allowNetwork = true;   // UNC w playlistach (domyslnie odrzucane)
        else if (a == L"--no-autoplay") cl.noAutoplay = true;     // po zaladowaniu: Stopped
        else if (a == L"--diag") cl.diag = true;                  // start z diagnostyka (jak F12)
        else if (a == L"--fake-channel-scopes") cl.fakeChannelScopes = true; // DIAGNOSTYKA: syntetyczne przebiegi kanalow
        else if (a == L"--fake-pattern") cl.fakePattern = true;   // DIAGNOSTYKA: sztuczne nuty zamiast chipstate
        else if (a == L"--browser" || a == L"--browser=files") cl.browser = vgmplay::ui::BrowserMode::AddFiles;
        else if (a == L"--browser=folder") cl.browser = vgmplay::ui::BrowserMode::AddFolder;
        else if (a == L"--browser=import") cl.browser = vgmplay::ui::BrowserMode::ImportM3u;
        else if (a == L"--browser=export") cl.browser = vgmplay::ui::BrowserMode::ExportM3u;
        else if (a == L"--scopes-large") cl.scopeStrip = 1;       // start z duzym paskiem oscyloskopow
        else if (a == L"--scopes-hidden") cl.scopeStrip = 2;      // start bez paska oscyloskopow
        else if (a.rfind(L"--row-ticks=", 0) == 0) cl.rowTicks = static_cast<unsigned>(std::max(1, _wtoi(a.c_str() + 12)));
        else if (a.rfind(L"--settings-dir=", 0) == 0) cl.settingsDir = std::filesystem::path(a.substr(15));
        else if (a.rfind(L"--", 0) != 0) cl.files.emplace_back(a);
    }
    LocalFree(argv);
    return cl;
}

// %APPDATA% z SHGetKnownFolderPath (nie ze zmiennej srodowiskowej). Sciezki UNC i \\?\ odrzucamy.
bool roamingAppData(std::filesystem::path& out)
{
    PWSTR w = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &w);
    bool ok = false;
    if (SUCCEEDED(hr) && w) {
        const std::wstring s = w;
        ok = !s.empty() && s.rfind(L"\\\\", 0) != 0;   // zaczyna sie od \\ (UNC / \\?\) -> odrzuc
        if (ok) out = s;
    }
    if (w) CoTaskMemFree(w);
    return ok;
}

std::filesystem::path exeDirectory()
{
    const char* base = SDL_GetBasePath();   // UTF-8, z koncowym separatorem
    return base ? std::filesystem::path(reinterpret_cast<const char8_t*>(base)) : std::filesystem::path();
}

} // namespace

int main()
{
    const CommandLine cl = parseCommandLine();
    if (cl.pl) vgmplay::ui::setLang(vgmplay::ui::Lang::Pl);

    // Pad nie ma sterowac aplikacja, gdy okno nie ma fokusu (decyzja projektowa).
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    const float scale = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0f ? s : 1.0f;
    }();
    SDL_Window* window = SDL_CreateWindow("ChipJuke", static_cast<int>(1280 * scale),
                                          static_cast<int>(720 * scale),
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(window, static_cast<int>(800 * scale), static_cast<int>(480 * scale));

    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                         SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    D3D d3d;
    if (!hwnd || !createDevice(d3d, hwnd)) {
        std::fprintf(stderr, "Nie udalo sie utworzyc urzadzenia D3D11\n");
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // bez zapisu ukladu okien (ustawienia: E3)

    const float dpi = SDL_GetWindowDisplayScale(window);
    int fontSize = 0;
    const void* fontData = loadFontResource(fontSize);
    vgmplay::ui::installFont(io, fontData, fontSize);
    vgmplay::ui::applyTheme(dpi > 0.0f ? dpi : 1.0f);

    ImGui_ImplSDL3_InitForOther(window);
    ImGui_ImplDX11_Init(d3d.device.Get(), d3d.context.Get());

    // Zdarzenie budzace petle UI (np. koniec ladowania na watku workera).
    const Uint32 wakeEvent = SDL_RegisterEvents(1);

    vgmplay::app::ControllerOptions options;
    if (cl.settingsDir) {
        options.settingsFile = *cl.settingsDir / L"settings.json";
    } else {
        std::filesystem::path appData;
        const bool appDataOk = roamingAppData(appData);
        const auto loc = vgmplay::settings::resolveSettingsLocation(exeDirectory(), appDataOk ? appData : std::filesystem::path());
        // Dawny katalog "vgmplay" w %APPDATA% przenosimy tylko, gdy ustawienia faktycznie pojda do %APPDATA% (exe w katalogu bez
        // zapisu); w trybie przenosnym nie ruszamy cudzego katalogu.
        if (!loc.portable && appDataOk && loc.file.native().rfind(appData.native(), 0) == 0)
            (void)vgmplay::settings::migrateLegacyAppDataDir(appData);
        if (loc.portable || appDataOk) options.settingsFile = loc.file;
        else options.noAppDataNotice = true;   // brak zapisywalnego katalogu: bez trwalosci
    }
    options.nullAudio = cl.nullAudio;
    options.romDir = exeDirectory();
    options.allowNetworkPaths = cl.allowNetwork;
    options.autoplay = !cl.noAutoplay;
    options.fakeChannelScopes = cl.fakeChannelScopes;
    options.fakePattern = cl.fakePattern;
    auto controller = std::make_unique<vgmplay::app::AppController>(options);
    controller->setWakeCallback([wakeEvent] {
        SDL_Event e{};
        e.type = wakeEvent;
        SDL_PushEvent(&e);
    });
    controller->setOpenDialogHandler(
        [&] { vgmplay::app::showOpenFileDialog(window, *controller); });
    controller->setDialogHandler([&](vgmplay::app::DialogRequest r) {
        using vgmplay::app::DialogRequest;
        switch (r) {
        case DialogRequest::AddFiles: vgmplay::app::showOpenFileDialog(window, *controller); break;
        case DialogRequest::AddFolder: vgmplay::app::showOpenFolderDialog(window, *controller); break;
        case DialogRequest::SelectFoldersRoot: vgmplay::app::showSelectFoldersRootDialog(window, *controller); break;
        case DialogRequest::ImportM3u: vgmplay::app::showImportM3uDialog(window, *controller); break;
        case DialogRequest::ExportM3u: vgmplay::app::showExportM3uDialog(window, *controller); break;
        case DialogRequest::ExportWavFile: vgmplay::app::showExportWavDialog(window, *controller); break;
        case DialogRequest::ExportMidiFile: vgmplay::app::showExportMidiDialog(window, *controller); break;
        case DialogRequest::ExportWavFolder:
        case DialogRequest::ExportMidiFolder:
            vgmplay::app::showExportAudioFolderDialog(window, *controller);
            break;
        }
    });
    controller->start();
    if (!controller->view().audioError.empty())
        std::fprintf(stderr, "audio: %s\n", controller->view().audioError.c_str());
    {   // opcje wiersza polecen nadpisuja wczytane ustawienia
        vgmplay::settings::Settings st = controller->settings();
        bool changed = false;
        if (cl.pl) { st.ui.language = vgmplay::i18n::Language::Pl; changed = true; }
        if (cl.rowTicks) { st.ui.rowTicks = *cl.rowTicks; changed = true; }
        if (changed) controller->applySettings(st);
    }
    {
        // Bez zgody na siec nie dotykamy sciezek UNC / urzadzen (ani is_directory, ani otwarcie): odrzucone z komunikatem.
        std::vector<std::filesystem::path> startup;
        for (const auto& f : cl.files) {
            if (vgmplay::ui::isPathAllowed(f, cl.allowNetwork)) startup.push_back(f);
            else std::fprintf(stderr, "Pominieto sciezke sieciowa (wymaga --allow-network-paths): %s\n", f.string().c_str());
        }
        // Katalog od pliku odroznia worker (submitPaths), nie watek UI: jeden obslugiwany plik = odtwarzanie od razu.
        if (startup.size() == 1 && vgmplay::format::isSupportedExtension(startup[0]))
            controller->openStartupFile(startup[0]);   // jeden plik: dodany do playlisty i odtwarzany
        else if (!startup.empty())
            controller->submitPaths(std::move(startup));   // foldery/wiele plikow: do aktywnej playlisty
    }

    vgmplay::ui::NavInput nav;
    vgmplay::ui::PlayerScreen screen;
    CoverArtCache coverArt;
    screen.setDiagnosticsVisible(cl.diag);
    std::optional<vgmplay::ui::BrowserMode> pendingBrowser = cl.browser;   // DIAGNOSTYKA: po pierwszym pump() (view.settings)
    const int stripChoice = cl.scopeStrip >= 0 ? cl.scopeStrip : static_cast<int>(controller->settings().ui.scopeBar);
    screen.setScopeStrip(stripChoice == 1 ? vgmplay::ui::ScopeStrip::Large
                         : stripChoice == 2 ? vgmplay::ui::ScopeStrip::Hidden
                                              : vgmplay::ui::ScopeStrip::Small);

    bool running = true;
    bool minimized = false;
    int settle = 12; // po zdarzeniu rysujemy jeszcze kilka klatek (hover, stany ImGui, odpowiedz silnika)
    std::uint64_t fpsStart = SDL_GetTicks();
    int fpsFrames = 0;
    float fps = 0.0f;

    std::vector<std::filesystem::path> dropBatch;   // pliki upuszczone w jednym geście
    bool dropOpen = false;
    auto flushDrop = [&] {
        if (!dropBatch.empty()) controller->submitPaths(std::move(dropBatch));
        dropBatch.clear();
    };

    auto handle = [&](SDL_Event& e) {
        ImGui_ImplSDL3_ProcessEvent(&e);
        // Pole tekstowe (nazwa playlisty) przejmuje klawisze: bez skrotow i nawigacji.
        const bool typing = e.type == SDL_EVENT_KEY_DOWN && ImGui::GetIO().WantTextInput;
        if (!typing) nav.handleEvent(e, SDL_GetTicks());
        if (typing) { settle = 12; return; }
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: running = false; break;
        case SDL_EVENT_WINDOW_MINIMIZED: minimized = true; break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN: minimized = false; break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            resizeSwapChain(d3d, static_cast<UINT>(w), static_cast<UINT>(h));
            break;
        }
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            vgmplay::ui::applyTheme(SDL_GetWindowDisplayScale(window));
            break;
        case SDL_EVENT_DROP_BEGIN: dropOpen = true; break;
        case SDL_EVENT_DROP_FILE:
            if (e.drop.data) {
                // UTF-8 -> sciezka (bez strony kodowej ANSI).
                dropBatch.emplace_back(reinterpret_cast<const char8_t*>(e.drop.data));
            }
            break;
        case SDL_EVENT_DROP_COMPLETE:
            dropOpen = false;
            flushDrop();
            break;
        case SDL_EVENT_KEY_DOWN:
            if ((e.key.mod & SDL_KMOD_CTRL) && !e.key.repeat) {
                const bool shift = (e.key.mod & SDL_KMOD_SHIFT) != 0;
                if (e.key.scancode == SDL_SCANCODE_O) {
                    if (shift) controller->requestAddFolder();
                    else controller->requestOpenFile();
                } else if (e.key.scancode == SDL_SCANCODE_I) controller->requestImportM3u();
                else if (e.key.scancode == SDL_SCANCODE_E) controller->requestExportM3u();
            }
            break;
        default: break;
        }
        settle = 12;
    };

    while (running) {
        const bool animating = screen.wantsAnimation(controller->view()) || nav.anyHeld() || settle > 0;
        SDL_Event e;
        if (minimized) {
            if (SDL_WaitEventTimeout(&e, 250)) handle(e);
        } else if (!animating) {
            // Tryb bezczynnosci: spimy do zdarzenia lub 500 ms (ok. 2 kl/s).
            if (SDL_WaitEventTimeout(&e, 500)) handle(e);
        }
        while (SDL_PollEvent(&e)) handle(e);
        if (!dropOpen) flushDrop();   // SDL bez DROP_COMPLETE (pojedynczy plik na starszych backendach)
        if (!running) break;

        controller->pump(); // takze w minimalizacji: zdarzenia silnika i wyniki ladowania
        if (vgmplay::app::windowsUpdateWantsQuit()) {
            running = false;
            break;
        }
        if (minimized) {
            controller->setChannelScopesVisible(false); // ukryte okno: silnik nie liczy strumieni kanalow
            continue;
        }

        const std::uint64_t now = SDL_GetTicks();
        nav.update(now);

        const bool idle = !(screen.wantsAnimation(controller->view()) || nav.anyHeld() || settle > 0);
        if (settle > 0) --settle;

        if (d3d.occluded) {
            if (d3d.swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
                SDL_Delay(100);
                continue;
            }
            d3d.occluded = false;
        }

        if (pendingBrowser && controller->view().settings) {
            screen.openBrowser(*pendingBrowser, controller->view());
            pendingBrowser.reset();
        }
        coverArt.update(d3d.device.Get(), controller->view().track);
        controller->setCoverArt(coverArt.textureId(), coverArt.width, coverArt.height);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        screen.frame(nav, controller->view(), *controller, {fps, idle});
        ImGui::Render();

        const ImVec4& bg = vgmplay::ui::palette().window;
        const float clear[4] = {bg.x, bg.y, bg.z, 1.0f};
        ID3D11RenderTargetView* rtv = d3d.rtv.Get();
        d3d.context->OMSetRenderTargets(1, &rtv, nullptr);
        d3d.context->ClearRenderTargetView(rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT hr = d3d.swapChain->Present(1, 0); // vsync
        d3d.occluded = (hr == DXGI_STATUS_OCCLUDED);

        ++fpsFrames;
        const std::uint64_t t = SDL_GetTicks();
        if (t - fpsStart >= 1000) {
            fps = static_cast<float>(fpsFrames) * 1000.0f / static_cast<float>(t - fpsStart);
            fpsFrames = 0;
            fpsStart = t;
        }
    }

    controller.reset(); // zatrzymuje watki silnika i workera oraz urzadzenie audio
    coverArt.reset();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    d3d = D3D{};
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
