#include "vgmplay_ui/player_screen.h"

#include "vgmplay_ui/channel_mix.h"
#include "vgmplay_ui/channel_widgets.h"
#include "vgmplay_ui/format.h"
#include "vgmplay_ui/layout_config.h"
#include "vgmplay_ui/scroll_layout.h"
#include "vgmplay_ui/scope_buffer.h"
#include "screen_util.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay_ui/theme.h"

#include <imgui.h>

#include <algorithm>
#include <optional>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace vgmplay::ui {
namespace detail {

// Panel w stalym prostokacie. Zwraca true, gdy mozna rysowac.
bool beginPanel(const char* id, float x, float y, float w, float h)
{
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
    return ImGui::Begin(id, nullptr, flags);
}

// Pasek tytulu + obramowanie; zwraca wysokosc paska.
float drawFrame(ImDrawList* dl, const char* title, bool focused)
{
    const Palette& p = palette();
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const float lh = ImGui::GetTextLineHeight();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float bar = lh + 4.0f * dpi;
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + bar),
                      col32(focused ? p.focusHeader : p.panelHeader));
    dl->AddText(ImVec2(pos.x + 6.0f * dpi, pos.y + 2.0f * dpi),
                col32(focused ? p.text : p.textDim), title);
    const float th = focused ? 2.0f * dpi : 1.0f;
    dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                col32(focused ? p.focusBorder : p.border), 0.0f, 0, th);
    return bar;
}

bool clickedInside()
{
    return ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
           ImGui::IsWindowHovered(ImGuiHoveredFlags_None);
}

void drawFocusRing(ImDrawList* dl, ImVec2 a, ImVec2 b, float dpi)
{
    const Palette& p = palette();
    dl->AddRect(ImVec2(a.x - dpi, a.y - dpi), ImVec2(b.x + dpi, b.y + dpi), col32(p.accent), 0.0f, 0, 2.0f * dpi);
    dl->AddRect(a, b, col32(p.focusBorder), 0.0f, 0, dpi);
}

// Tekst przyciety do prostokata [x0, x1).
void clippedText(ImDrawList* dl, float x0, float x1, float y, ImU32 color, const char* text)
{
    if (x1 <= x0) return;
    const float lh = ImGui::GetTextLineHeight();
    dl->PushClipRect(ImVec2(x0, y), ImVec2(x1, y + lh + 2.0f), true);
    dl->AddText(ImVec2(x0, y), color, text);
    dl->PopClipRect();
}



bool ButtonFlow::button(const std::string& label, bool enabled, bool active, const char* tip, bool ring)
{
    const Palette& p = palette();
    const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
    const float bw = ts.x + 12.0f * dpi;
    if (cx > x0 && cx + bw > right) newline();
    const ImVec2 a(cx, cy), b(cx + bw, cy + h);
    const bool hover = enabled && ImGui::IsMouseHoveringRect(a, b);
    dl->AddRectFilled(a, b, col32(active ? withAlpha(p.accent, 0.25f) : p.panelHeader));
    dl->AddRect(a, b, col32(hover ? p.focusBorder : p.border));
    dl->PushClipRect(a, b, true);
    dl->AddText(ImVec2(a.x + 6.0f * dpi, cy + (h - ts.y) * 0.5f),
                col32(!enabled ? withAlpha(p.textDim, 0.5f) : (active ? p.accent : (hover ? p.accent : p.text))),
                label.c_str());
    dl->PopClipRect();
    if (ring) drawFocusRing(dl, a, b, dpi);
    if (hover && tip) ImGui::SetTooltip("%s", tip);
    cx = b.x + 4.0f * dpi;
    return hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}

void ButtonFlow::text(const std::string& label, float maxW, ImU32 color)
{
    const float w = std::min(ImGui::CalcTextSize(label.c_str()).x, maxW);
    if (cx > x0 && cx + w > right) newline();
    clippedText(dl, cx, cx + w, cy + (h - ImGui::GetTextLineHeight()) * 0.5f, color, label.c_str());
    cx += w + 6.0f * dpi;
}

} // namespace detail
using namespace detail;

namespace {

using engine::TransportState;

constexpr int kTransportButtons = 6; // prev, play, pause, stop, next, open
constexpr float kSidePanelScale = 0.7f;   // [E4] szerokosc paneli Playlista/Info wzgledem E3
constexpr double kSeekStepSeconds = 5.0;
constexpr float kVolumeStep = 0.05f;
constexpr std::size_t kScopeFrames = 1024;
constexpr std::size_t kChannelScopeFrames = 768;   // okno przebiegu kanalu (klatki silnika)
constexpr double kVuWindowSeconds = 0.03;          // okno szczytu dla VU

std::string fileNameUtf8(const std::filesystem::path& p)
{
    const auto u8 = p.filename().u8string();
    return std::string(u8.begin(), u8.end());
}

format::Gd3Language gd3Lang(bool jp) { return jp ? format::Gd3Language::Jp : format::Gd3Language::En; }

std::string trackTitle(const PlayerView& v, bool jp)
{
    if (!v.track) return tr(Str::NoFileTitle);
    if (v.track->gd3.present) {
        const std::string& t = v.track->gd3.track(gd3Lang(jp));
        if (!t.empty()) return sanitizeForDisplay(t);
    }
    return sanitizeForDisplay(fileNameUtf8(v.track->path));
}

int channelCount(const PlayerView& v)
{
    return v.info ? static_cast<int>(v.info->layout.channels.size()) : 0;
}

struct ButtonState {
    bool enabled = false;
    bool active = false;
};

struct ScopedFontScale {
    bool pushed = false;
    explicit ScopedFontScale(bool active, float scale = CompactLayoutConfig::FONT_SCALE)
    {
        if (active) {
            // Dear ImGui >= 1.92: PushFont przyjmuje rozmiar bazowy (przed pomnozeniem przez FontScaleDpi),
            // wiec uzywamy FontSizeBase zamiast GetFontSize() (inaczej DPI skalowaloby sie podwojnie).
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
            pushed = true;
        }
    }
    void pop()
    {
        if (pushed) {
            ImGui::PopFont();
            pushed = false;
        }
    }
    ~ScopedFontScale() { pop(); }
};

bool isCompactLayout(const PlayerView& view) noexcept
{
    return view.settings && view.settings->ui.layout == settings::UiLayout::Compact;
}

bool isPianoRollLayout(const PlayerView& view) noexcept
{
    return view.settings && view.settings->ui.layout == settings::UiLayout::PianoRoll;
}

ImVec4 rainbowEqColor(float t) noexcept
{
    // Teczowy gradient LED: fiolet -> magenta -> roz/czerwien -> pomarancz -> zolty -> jasna zielen.
    struct Stop { float pos; float r, g, b; };
    static constexpr Stop kStops[] = {
        {0.00f, 0.48f, 0.29f, 1.00f}, // #7B4BFF
        {0.22f, 0.84f, 0.23f, 0.98f}, // #D63AF9
        {0.45f, 1.00f, 0.23f, 0.42f}, // #FF3B6B
        {0.65f, 1.00f, 0.55f, 0.17f}, // #FF8C2B
        {0.82f, 1.00f, 0.88f, 0.21f}, // #FFE135
        {1.00f, 0.44f, 0.88f, 0.29f}, // #70E04B
    };
    const float u = std::clamp(t, 0.0f, 1.0f);
    for (std::size_t i = 1; i < sizeof(kStops) / sizeof(kStops[0]); ++i) {
        if (u <= kStops[i].pos) {
            const float span = std::max(0.0001f, kStops[i].pos - kStops[i - 1].pos);
            const float f = (u - kStops[i - 1].pos) / span;
            return ImVec4(kStops[i - 1].r + (kStops[i].r - kStops[i - 1].r) * f,
                          kStops[i - 1].g + (kStops[i].g - kStops[i - 1].g) * f,
                          kStops[i - 1].b + (kStops[i].b - kStops[i - 1].b) * f, 1.0f);
        }
    }
    return ImVec4(0.44f, 0.88f, 0.29f, 1.0f);
}

float effectivePanelFontScale(float overrideScale, bool compact, float compactDefault = CompactLayoutConfig::FONT_SCALE) noexcept
{
    if (overrideScale > 0.0f) return overrideScale;
    return compact ? compactDefault : 1.0f;
}

constexpr int kFftSize = 512;

void fftRadix2(float* re, float* im, int n)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    constexpr float kTwoPi = 6.28318530717958647692f;
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = -kTwoPi / static_cast<float>(len);
        const float wLenRe = std::cos(ang);
        const float wLenIm = std::sin(ang);
        const int half = len >> 1;
        for (int i = 0; i < n; i += len) {
            float wRe = 1.0f, wIm = 0.0f;
            for (int j = 0; j < half; ++j) {
                const float uRe = re[i + j], uIm = im[i + j];
                const float vRe = re[i + j + half] * wRe - im[i + j + half] * wIm;
                const float vIm = re[i + j + half] * wIm + im[i + j + half] * wRe;
                re[i + j] = uRe + vRe;
                im[i + j] = uIm + vIm;
                re[i + j + half] = uRe - vRe;
                im[i + j + half] = uIm - vIm;
                const float nextRe = wRe * wLenRe - wIm * wLenIm;
                wIm = wRe * wLenIm + wIm * wLenRe;
                wRe = nextRe;
            }
        }
    }
}

void updateSpectrumBands(bool active, const std::vector<float>& scopeL, const std::vector<float>& scopeR,
                         std::uint32_t sampleRate, float dt, int bands,
                         float* level, float* peak, float* peakAge)
{
    float targets[64] = {};
    if (active && scopeL.size() >= kFftSize && scopeR.size() >= kFftSize) {
        float re[kFftSize], im[kFftSize];
        constexpr float kTwoPi = 6.28318530717958647692f;
        for (int i = 0; i < kFftSize; ++i) {
            const float win = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));
            re[i] = 0.5f * (scopeL[static_cast<std::size_t>(i)] + scopeR[static_cast<std::size_t>(i)]) * win;
            im[i] = 0.0f;
        }
        fftRadix2(re, im, kFftSize);
        const float sr = sampleRate > 0 ? static_cast<float>(sampleRate) : 44100.0f;
        const float fMin = 45.0f;
        const float fMax = std::min(18000.0f, sr * 0.48f);
        const float ratio = fMax / fMin;
        const float norm = 2.0f / static_cast<float>(kFftSize);
        for (int b = 0; b < bands; ++b) {
            const float f0 = fMin * std::pow(ratio, static_cast<float>(b) / static_cast<float>(bands));
            const float f1 = fMin * std::pow(ratio, static_cast<float>(b + 1) / static_cast<float>(bands));
            int k0 = std::clamp(static_cast<int>(std::floor(f0 * kFftSize / sr)), 1, kFftSize / 2 - 1);
            int k1 = std::clamp(static_cast<int>(std::ceil(f1 * kFftSize / sr)), k0, kFftSize / 2 - 1);
            float mag = 0.0f;
            for (int k = k0; k <= k1; ++k) {
                const float m = std::sqrt(re[k] * re[k] + im[k] * im[k]) * norm;
                if (m > mag) mag = m;
            }
            const float db = mag > 1e-6f ? (20.0f * std::log10(mag)) : -60.0f;
            targets[b] = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
        }
    }
    for (int b = 0; b < bands; ++b) {
        if (targets[b] >= level[b]) level[b] = targets[b];
        else level[b] = std::max(targets[b], level[b] - dt * 1.9f);
        if (level[b] >= peak[b]) {
            peak[b] = level[b];
            peakAge[b] = 0.0f;
        } else {
            peakAge[b] += dt;
            if (peakAge[b] > 0.35f) peak[b] = std::max(level[b], peak[b] - dt * 0.8f);
        }
    }
}

void drawVectorscope(ImDrawList* dl, ImVec2 a, ImVec2 b, bool have,
                     const std::vector<float>& scopeL, const std::vector<float>& scopeR, float dpi)
{
    const Palette& p = palette();
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 8.0f || h < 8.0f) return;
    const float cx = a.x + w * 0.5f;
    const float cy = a.y + h * 0.5f;
    const float r = std::min(w, h) * 0.46f;

    dl->AddRectFilled(a, b, col32(p.scopeCell));
    dl->AddRect(a, b, col32(p.scopeGrid));
    dl->AddLine(ImVec2(cx - r, cy), ImVec2(cx + r, cy), col32(p.scopeGrid));
    dl->AddLine(ImVec2(cx, cy - r), ImVec2(cx, cy + r), col32(p.scopeGrid));
    dl->AddLine(ImVec2(cx - r * 0.707f, cy - r * 0.707f), ImVec2(cx + r * 0.707f, cy + r * 0.707f),
                col32(withAlpha(p.scopeGrid, 0.6f)));
    dl->AddLine(ImVec2(cx + r * 0.707f, cy - r * 0.707f), ImVec2(cx - r * 0.707f, cy + r * 0.707f),
                col32(withAlpha(p.scopeGrid, 0.6f)));

    if (!have || scopeL.size() < 32 || scopeR.size() < 32) return;
    const std::size_t n = std::min(scopeL.size(), scopeR.size());

    // Auto-gain i wykrywanie sygnalu mono (np. OPL2/PSG/NES), zeby wykres byl zywy rowniez dla cichych/mono utworow.
    float peak = 0.0f;
    double midE = 0.0, sideE = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const float l = scopeL[i], rs = scopeR[i];
        const float m = (l + rs) * 0.70710678f;
        const float s = (rs - l) * 0.70710678f;
        peak = std::max(peak, std::max(std::fabs(m), std::fabs(s)));
        midE += static_cast<double>(m) * m;
        sideE += static_cast<double>(s) * s;
    }
    if (peak < 1e-4f) return;
    const float gain = std::clamp(0.86f / std::max(peak, 0.04f), 1.0f, 9.0f);
    // Dla mono (brak roznicy L-R) mieszamy opozniona kopie sygnalu na osi X (portret fazowy Lissajous).
    const float stereoRatio = static_cast<float>(std::sqrt(sideE / std::max(midE, 1e-12)));
    const float monoBlend = std::clamp(1.0f - stereoRatio / 0.12f, 0.0f, 1.0f);

    static std::vector<ImVec2> vpts;
    constexpr std::size_t kDelay = 20;
    const std::size_t usable = n - kDelay;
    const std::size_t step = usable >= 512 ? 2u : 1u;
    const std::size_t cnt = usable / step;
    vpts.resize(cnt);
    dl->PushClipRect(ImVec2(a.x + 1.0f, a.y + 1.0f), ImVec2(b.x - 1.0f, b.y - 1.0f), true);
    for (std::size_t i = 0; i < cnt; ++i) {
        const std::size_t idx = kDelay + i * step;
        const float l = scopeL[idx];
        const float rs = scopeR[idx];
        const float mid = (l + rs) * 0.70710678f;
        const float side = (rs - l) * 0.70710678f;
        const float delayedMid = (scopeL[idx - kDelay] + scopeR[idx - kDelay]) * 0.70710678f;
        const float sx = std::clamp((side * (1.0f - monoBlend) + delayedMid * monoBlend) * gain, -1.0f, 1.0f);
        const float sy = std::clamp(mid * gain, -1.0f, 1.0f);
        vpts[i] = ImVec2(cx + sx * r, cy - sy * r);
    }
    dl->AddPolyline(vpts.data(), static_cast<int>(cnt), col32(withAlpha(p.scopeLine, 0.28f)), ImDrawFlags_None, 3.0f * dpi);
    dl->AddPolyline(vpts.data(), static_cast<int>(cnt), col32(p.scopeLine), ImDrawFlags_None, 1.3f * dpi);
    dl->PopClipRect();
}

} // namespace

bool PlayerScreen::wantsAnimation(const PlayerView& v) const
{
    const bool scrollAnim = std::fabs(plScrollSmooth_ - plScrollTarget_) > 0.005f ||
                            std::fabs(quickScrollSmooth_ - quickScrollTarget_) > 0.005f ||
                            std::fabs(folderTrackScrollSmooth_ - folderTrackScrollTarget_) > 0.005f;
    return v.transport.state == TransportState::Playing || v.transport.state == TransportState::Loading ||
           v.loading || v.scan.active || v.zip.extracting || v.playlistsLoading || dragging_ || seekDrag_ || volumeDrag_ || seekHold_ > 0 ||
           pianoHoldChan_ >= 0 || vu_.active() ||
           scrollAnim || folderTracksLoading_ || (browser_.isOpen() && browser_.loading());
}

void PlayerScreen::applyTransport(const NavEvent& ev, const PlayerView& view, PlayerActions& actions)
{
    FocusGrid& g = tGrid_;   // wiersz 0: przyciski, 1: pasek pozycji, 2: glosnosc
    switch (ev.action) {
    case Action::Up: g.moveRow(-1); break;
    case Action::Down: g.moveRow(1); break;
    case Action::Left:
    case Action::Right: {
        const int d = ev.action == Action::Left ? -1 : 1;
        if (g.row == 0) g.moveCol(d);
        else if (g.row == 1) { actions.seekBySeconds(d * kSeekStepSeconds); seekHold_ = kSeekHoldFrames; }
        else actions.setVolume(std::clamp(view.volume + static_cast<float>(d) * kVolumeStep, 0.0f, 1.0f));
        break;
    }
    case Action::Confirm:
        if (ev.repeat) break;
        if (g.row == 0) activate_ = true;
        else if (g.row == 1) actions.togglePlay();
        break;
    case Action::Menu:
        if (!ev.repeat) openSettings();
        break;
    default: break;
    }
}

void PlayerScreen::applyToolbar(const NavEvent& ev, const PlayerView&, PlayerActions&)
{
    switch (ev.action) {
    case Action::Left: kGrid_.moveCol(-1); break;
    case Action::Right: kGrid_.moveCol(1); break;
    case Action::Down: kGrid_.moveRow(1); break;
    case Action::Confirm:
        if (!ev.repeat) activate_ = true;
        break;
    default: break;
    }
}

void PlayerScreen::apply(const NavEvent& ev, Panel focus, const PlayerView& view, PlayerActions& actions)
{
    if (modalOpen()) { applyModal(ev, view, actions); return; }
    switch (ev.action) {
    case Action::PlayPause: if (!ev.repeat) actions.togglePlay(); return;
    case Action::Stop: if (!ev.repeat) actions.stop(); return;
    case Action::SeekBack: actions.seekBySeconds(-kSeekStepSeconds); seekHold_ = kSeekHoldFrames; return;
    case Action::SeekForward: actions.seekBySeconds(kSeekStepSeconds); seekHold_ = kSeekHoldFrames; return;
    case Action::VolumeUp: actions.setVolume(std::clamp(view.volume + kVolumeStep, 0.0f, 1.0f)); return;
    case Action::VolumeDown: actions.setVolume(std::clamp(view.volume - kVolumeStep, 0.0f, 1.0f)); return;
    case Action::ToggleLang: toggleLanguage(view, actions); return;
    case Action::ToggleGd3Lang: toggleGd3(view, actions); return;
    case Action::PrevTrack: if (!ev.repeat) actions.playPrevious(); return;
    case Action::NextTrack: if (!ev.repeat) actions.playNext(); return;
    case Action::Shuffle: if (!ev.repeat) actions.shufflePlaylist(); return;
    case Action::ToggleSettings: if (!ev.repeat) openSettings(); return;
    case Action::NewPlaylist:
    case Action::RenamePlaylist:
    case Action::DeletePlaylist:
        if (ev.repeat || !view.playlists || view.playlists->playlistCount() == 0) return;
        {
            const std::size_t cnt = view.playlists->playlistCount();
            const std::size_t ai = view.playlists->activeIndex();
            if (ev.action == Action::NewPlaylist) {
                char nm[96];
                std::snprintf(nm, sizeof nm, "%s %zu", tr(Str::DefaultListName), cnt + 1);
                openDialog(DlgKind::NewList, 0, nm);
            } else if (ev.action == Action::RenamePlaylist) {
                openDialog(DlgKind::RenameList, ai, view.playlists->playlist(ai).name);
            } else if (cnt > 1) {
                openDialog(DlgKind::DeleteList, ai);
            }
        }
        return;
    case Action::ToggleLoop:
        if (!ev.repeat) {
            using playlist::RepeatMode;
            actions.setRepeat(view.repeat == RepeatMode::Off ? RepeatMode::All
                              : view.repeat == RepeatMode::All ? RepeatMode::One : RepeatMode::Off);
        }
        return;
    case Action::ToggleDiag: if (!ev.repeat) diag_ = !diag_; return;
    case Action::ToggleTrackerView: if (!ev.repeat) cycleStrip(view, actions); return;
    case Action::PatternFaster: actions.setPatternRowTicks(stepRowTicks(view.patternRowTicks, 1)); return;
    case Action::PatternSlower: actions.setPatternRowTicks(stepRowTicks(view.patternRowTicks, -1)); return;
    case Action::Back:
        if (view.error || !view.audioError.empty()) { actions.dismissError(); return; }
        if (ev.repeat) return;
        if (view.notice) { actions.dismissNotice(); return; }
        if (focus == Panel::Transport) actions.stop();
        return;
    default: break;
    }

    const int channels = channelCount(view);
    switch (focus) {
    case Panel::Transport:
        applyTransport(ev, view, actions);
        break;
    case Panel::Playlist:
        applyPlaylist(ev, view, actions);
        break;
    case Panel::Info:
        if (ev.action == Action::Up) infoScrollPx_ -= infoStep_;   // obcina rysowanie (clampScroll)
        else if (ev.action == Action::Down) infoScrollPx_ += infoStep_;
        else if (ev.action == Action::PageUp) infoScrollPx_ -= std::max(infoStep_, infoViewH_ - infoStep_);
        else if (ev.action == Action::PageDown) infoScrollPx_ += std::max(infoStep_, infoViewH_ - infoStep_);
        else if (ev.action == Action::Confirm && !ev.repeat) toggleGd3(view, actions);
        break;
    case Panel::Tracker:
        if (kGrid_.row == 0) { applyToolbar(ev, view, actions); break; }
        // Wzorzec przewija sie razem z pozycja slyszana (seek: panel Odtwarzanie); Gora wraca do paska narzedzi,
        // kursor kanalu: Lewo/Prawo.
        if (ev.action == Action::Up) { if (!ev.repeat) kGrid_.moveRow(-1); }
        else if (ev.action == Action::Left) chan_ = std::max(0, chan_ - 1);
        else if (ev.action == Action::Right) chan_ = std::min(std::max(0, channels - 1), chan_ + 1);
        else if (ev.action == Action::Confirm || ev.action == Action::ToggleMute) { if (!ev.repeat) actions.toggleChannelMute(chan_); }
        else if (ev.action == Action::ToggleSolo) { if (!ev.repeat) actions.toggleChannelSolo(chan_); }
        else if (ev.action == Action::UnmuteAll) actions.unmuteAllChannels();
        else if (ev.action == Action::ClearSolo) actions.clearSolo();
        else if (ev.action == Action::ResetMix || ev.action == Action::Menu) {
            if (!ev.repeat) { actions.unmuteAllChannels(); actions.clearSolo(); }
        }
        else if (ev.action == Action::MuteChannel || ev.action == Action::SoloChannel) {
            if (ev.arg >= 0 && ev.arg < channels) {
                chan_ = ev.arg;
                if (ev.action == Action::MuteChannel) actions.toggleChannelMute(ev.arg);
                else actions.toggleChannelSolo(ev.arg);
            }
        }
        break;
    default: break;
    }
}

void PlayerScreen::cycleStrip(const PlayerView& view, PlayerActions& actions)
{
    if (isPianoRollLayout(view)) {
        strip_ = (strip_ == ScopeStrip::Hidden) ? ScopeStrip::Large : ScopeStrip::Hidden;
    } else {
        cycleStrip();
    }
    if (!view.settings) return;
    settings::Settings s = *view.settings;
    s.ui.scopeBar = static_cast<settings::ScopeBar>(strip_);
    actions.applySettings(s);   // zapamietanie wysokosci paska
}

void PlayerScreen::frame(NavInput& nav, const PlayerView& view, PlayerActions& actions,
                         const FrameInfo& info)
{
    nav_ = &nav;
    if (view.settings) {
        setLang(view.settings->ui.language == i18n::Language::Pl ? Lang::Pl : Lang::En);
        const settings::InputSettings& in = view.settings->input;
        if (!bindSynced_ || in.bindings != lastBind_ || in.repeatDelayMs != lastRepeatDelay_ || in.repeatRateMs != lastRepeatRate_) {
            bindSynced_ = true;
            lastBind_ = in.bindings;
            lastRepeatDelay_ = in.repeatDelayMs;
            lastRepeatRate_ = in.repeatRateMs;
            effBind_ = input::effectiveBindings(lastBind_);
            nav.setBindings(lastBind_);
            nav.setRepeat(in.repeatDelayMs, in.repeatRateMs);
        }
    }
    pollCapture(nav, view, actions);
    browser_.tick();
    pollFolderTracks();
    for (const NavEvent& ev : nav.events()) {
        const bool modalBefore = modalOpen();
        apply(ev, nav.focus(), view, actions);
        if (modalBefore != modalOpen()) break;   // nacisniecia z kolejki nie naleza do nowego okna (purgePresses)
    }
    nav.events().clear();
    if (needDeviceRefresh_ && settingsOpen_) { actions.refreshAudioDevices(); needDeviceRefresh_ = false; }
    if (seekHold_ > 0) --seekHold_;

    const ImGuiIO& io = ImGui::GetIO();
    if (!modalOpen() && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        plFilterOpen_ = true;
        plFilterFocus_ = true;
        nav.setFocus(Panel::Playlist);
    }
    updateMeters(view, std::clamp(io.DeltaTime, 0.0f, 0.1f));
    const bool pianoRoll = isPianoRollLayout(view);
    if (pianoRoll && nav.focus() == Panel::Info) nav.setFocus(Panel::Tracker);
    actions.setChannelScopesVisible(view.hasTrack() && strip_ != ScopeStrip::Hidden); // pasek oscyloskopow i VU kanalow
    const float W = io.DisplaySize.x;
    const float H = io.DisplaySize.y;
    const float lh = ImGui::GetTextLineHeight();
    const float gap = std::max(2.0f, lh * 0.3f);

    const bool compact = isCompactLayout(view);
    const float transportH = lh * 3.4f;
    const float statusH = lh * 1.5f;
    const float bodyY = transportH + 2 * gap;
    // [E4] pasek podpowiedzi tylko przy wlaczonym ustawieniu (domyslnie wylaczone), takze przy uzyciu pada.
    const bool hints = view.settings && view.settings->ui.showButtonHints;
    const float hintH = hints ? lh * 1.7f : 0.0f;
    const float hintSpace = hints ? hintH + gap : 0.0f;
    const float bodyH = H - bodyY - statusH - 2 * gap - hintSpace;
    // [E4] panele Playlista i Info ~70% dawnej szerokosci (wiecej miejsca dla wzorca), z rozsadnym minimum.
    const float leftW = std::clamp(W * 0.32f * kSidePanelScale, lh * 11.0f, lh * 21.0f);
    phoneMode_ = info.phoneMode;
    portraitMode_ = H > W * 1.05f;
    const float plFontOverride = panelFontPlaylist(view);
    const CompactWindowGeometry cg = pianoRoll ? computePianoRollGeometry(W, H, lh, gap, statusH, hintSpace, phoneMode_)
                                               : (compact ? computeCompactGeometry(W, H, lh, gap, statusH, hintSpace, plFontOverride, phoneMode_)
                                                          : CompactWindowGeometry{});
    sideW_ = compact ? cg.info.w : leftW;
    const float rightX = leftW + 2 * gap;
    const float rightW = W - rightX - gap;
    const float playlistH = std::clamp(bodyH * 0.5f, lh * 9.0f, bodyH * 0.65f);
    const float infoH = bodyH - playlistH - gap;
    const float scopeH = std::clamp(bodyH * 0.25f, lh * 5.0f, lh * 12.0f);
    const float trackerH = bodyH - scopeH - gap;

    // Okno modalne: panele nie dostaja myszy (pozycja poza ekranem, brak klikniec), dialog ja odzyskuje.
    if (view.zip.installedSerial != lastZipInstalledSerial_) {
        lastZipInstalledSerial_ = view.zip.installedSerial;
        // Nie przenosimy uzytkownika z biezacego katalogu (np. Download), zeby mogl wygodnie
        // zainstalowac wiele archiwow ZIP pod rzad. Odswiezamy tylko widok, jesli akurat patrzy na katalog kolekcji.
        if (!view.zip.installedDir.empty() && quickDir_ == view.zip.installedDir.parent_path()) {
            loadQuickFolders(quickDir_, view);
        }
    }
    if (view.zip.readyToInstall && view.zip.serial != lastZipSerial_) {
        lastZipSerial_ = view.zip.serial;
        openDialog(DlgKind::ZipInstall);
    }
    if (view.notice && view.notice->serial != seenNotice_) {
        seenNotice_ = view.notice->serial;
        if (!view.notice->details.empty() || view.notice->needsAck) openDialog(DlgKind::Report);
    }
    const bool modal = modalOpen();
    ImGuiIO& mio = ImGui::GetIO();
    const ImVec2 savedPos = mio.MousePos;
    bool savedClicked[3] = {}, savedDown[3] = {}, savedReleased[3] = {}, savedDouble[3] = {};
    const float savedWheel = mio.MouseWheel;
    if (modal) {
        for (int i = 0; i < 3; ++i) {
            savedClicked[i] = mio.MouseClicked[i]; savedDown[i] = mio.MouseDown[i];
            savedReleased[i] = mio.MouseReleased[i]; savedDouble[i] = mio.MouseDoubleClicked[i];
            mio.MouseClicked[i] = mio.MouseDown[i] = mio.MouseReleased[i] = mio.MouseDoubleClicked[i] = false;
        }
        mio.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
        mio.MouseWheel = 0.0f;
    }
    if (pianoRoll) {
        drawTransport(nav, view, actions, cg.transport.x, cg.transport.y, cg.transport.w, cg.transport.h);
        drawPlaylist(nav, view, actions, cg.playlist.x, cg.playlist.y, cg.playlist.w, cg.playlist.h);
        drawPianoRoll(nav, view, actions, cg.tracker.x, cg.tracker.y, cg.tracker.w, cg.tracker.h);
        if (cg.scope.h > 1.0f) drawScope(view, actions, cg.scope.x, cg.scope.y, cg.scope.w, cg.scope.h);
        drawStatus(view, actions, cg.status.x, cg.status.y, cg.status.w, cg.status.h);
        if (diag_) drawDiagnostics(view, info, cg.tracker.x + cg.tracker.w - std::min(cg.tracker.w, lh * 30.0f),
                                   cg.tracker.y, std::min(cg.tracker.w, lh * 30.0f));
    } else if (compact) {
        drawTransport(nav, view, actions, cg.transport.x, cg.transport.y, cg.transport.w, cg.transport.h);
        drawPlaylist(nav, view, actions, cg.playlist.x, cg.playlist.y, cg.playlist.w, cg.playlist.h);
        drawTracker(nav, view, actions, cg.tracker.x, cg.tracker.y, cg.tracker.w, cg.tracker.h);
        if (cg.info.h > 1.0f) drawInfo(nav, view, actions, cg.info.x, cg.info.y, cg.info.w, cg.info.h);
        if (cg.scope.h > 1.0f) drawScope(view, actions, cg.scope.x, cg.scope.y, cg.scope.w, cg.scope.h);
        drawStatus(view, actions, cg.status.x, cg.status.y, cg.status.w, cg.status.h);
        if (diag_) drawDiagnostics(view, info, cg.tracker.x + cg.tracker.w - std::min(cg.tracker.w, lh * 30.0f),
                                   cg.tracker.y, std::min(cg.tracker.w, lh * 30.0f));
    } else {
        drawTransport(nav, view, actions, gap, gap, W - 2 * gap, transportH);
        drawPlaylist(nav, view, actions, gap, bodyY, leftW, playlistH);
        drawInfo(nav, view, actions, gap, bodyY + playlistH + gap, leftW, infoH);
        drawTracker(nav, view, actions, rightX, bodyY, rightW, trackerH);
        drawScope(view, actions, rightX, bodyY + trackerH + gap, rightW, scopeH);
        drawStatus(view, actions, gap, H - statusH - gap - hintSpace, W - 2 * gap, statusH);
        if (diag_) drawDiagnostics(view, info, rightX + rightW - std::min(rightW, lh * 30.0f), bodyY,
                                   std::min(rightW, lh * 30.0f));
    }
    if (modal) {
        for (int i = 0; i < 3; ++i) {
            mio.MouseClicked[i] = savedClicked[i]; mio.MouseDown[i] = savedDown[i];
            mio.MouseReleased[i] = savedReleased[i]; mio.MouseDoubleClicked[i] = savedDouble[i];
        }
        mio.MousePos = savedPos;
        mio.MouseWheel = savedWheel;
    }
    drawModal(nav, view, actions, W, H);
    if (hints) drawHints(nav, view, gap, H - hintH - gap, W - 2 * gap, hintH);
    activate_ = false;
    nav.setOverlay(bindingsOpen_ ? std::optional<input::ScreenId>(input::ScreenId::Bindings)
                   : settingsOpen_ && dlg_.kind != DlgKind::NetworkConfirm ? std::optional<input::ScreenId>(input::ScreenId::Settings)
                   : dlg_.kind != DlgKind::None ? std::optional<input::ScreenId>(input::ScreenId::Dialog)
                   : browser_.isOpen() ? std::optional<input::ScreenId>(input::ScreenId::FileBrowser)
                                       : std::nullopt);
}

void PlayerScreen::updateMeters(const PlayerView& view, float dt)
{
    const int nch = channelCount(view);
    vu_.resize(static_cast<std::size_t>(nch));
    vuTargets_.assign(static_cast<std::size_t>(nch), 0.0f);
    float master[2] = {0.0f, 0.0f};
    const engine::TransportSnapshot& t = view.transport;
    if (t.state == TransportState::Playing) { // pauza/stop: wskazniki opadaja do zera
        const std::size_t win = std::max<std::size_t>(
            256, static_cast<std::size_t>(kVuWindowSeconds * static_cast<double>(view.sampleRate)));
        const ChannelScopeBuffer* cs = view.channelScopes;
        if (cs && cs->epoch() == t.epoch && view.info) {
            for (int g = 0; g < nch; ++g) {
                const ChannelRef& r = view.info->layout.channels[static_cast<std::size_t>(g)];
                float pk = 0.0f;
                if (cs->peak(r.deviceIdx, r.channelIdx, t.audibleFrame, win, pk))
                    vuTargets_[static_cast<std::size_t>(g)] = vuLevelFromPeak(pk, kChannelVuTopDb);
            }
        }
        const ScopeBuffer* sb = view.scope;
        float l = 0.0f, r = 0.0f;
        if (sb && sb->epoch() == t.epoch && sb->peak(t.audibleFrame, win, l, r)) {
            master[0] = vuLevelFromPeak(l);
            master[1] = vuLevelFromPeak(r);
        }
    }
    vu_.update(vuTargets_, master, dt);
}

void PlayerScreen::drawTransport(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x,
                                 float y, float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##transport", x, y, w, h)) { ImGui::End(); return; }
    const bool compact = isCompactLayout(view) || isPianoRollLayout(view);
    const float trScale = effectivePanelFontScale(panelFontTransport(view),
                                                  false, 1.0f);
    ScopedFontScale fontGuard(std::fabs(trScale - 1.0f) > 0.005f, trScale);
    if (clickedInside()) nav.setFocus(Panel::Transport);
    tGrid_.begin();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool focused = nav.focus() == Panel::Transport;
    const float bar = drawFrame(dl, tr(Str::PanelTransport), focused);
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImGuiIO& io = ImGui::GetIO();

    float classicHintRight = wp.x + w - 8.0f * dpi;
    if (!compact && view.settings) {
        // Szybki przelacznik ukladu/motywu w pasku tytulu (tryb Classic): Klasyczny | Kompakt | Piano Roll.
        struct LayoutItem { settings::UiLayout layout; Str label; };
        constexpr LayoutItem kLayouts[] = {
            {settings::UiLayout::Classic, Str::LayoutShortClassic},
            {settings::UiLayout::Compact, Str::LayoutShortCompact},
            {settings::UiLayout::PianoRoll, Str::LayoutShortPianoRoll},
        };
        constexpr int kLayoutCount = static_cast<int>(sizeof(kLayouts) / sizeof(kLayouts[0]));
        const float padL = 5.0f * dpi;
        const float btnGap = 3.0f * dpi;
        const float menuW = ImGui::CalcTextSize(tr(Str::BtnMenu)).x + 2.0f * padL;
        float totalW = menuW + btnGap;
        float widths[kLayoutCount] = {};
        for (int i = 0; i < kLayoutCount; ++i) {
            widths[i] = ImGui::CalcTextSize(tr(kLayouts[i].label)).x + 2.0f * padL;
            totalW += widths[i] + (i > 0 ? btnGap : 0.0f);
        }
        const float titleW = ImGui::CalcTextSize(tr(Str::PanelTransport)).x + 14.0f * dpi;
        if (titleW + totalW < w) {
            float lx = wp.x + w - totalW - 4.0f * dpi;
            classicHintRight = lx - 10.0f * dpi;
            for (int i = 0; i < kLayoutCount; ++i) {
                const ImVec2 la(lx, wp.y + dpi), lb(lx + widths[i], wp.y + bar - dpi);
                const bool active = view.settings->ui.layout == kLayouts[i].layout;
                const bool hover = ImGui::IsMouseHoveringRect(la, lb);
                dl->AddRectFilled(la, lb, col32(active ? withAlpha(p.accent, 0.25f) : (hover ? p.gridBeat : p.panel)));
                dl->AddRect(la, lb, col32(active ? p.accent : (hover ? p.focusBorder : p.border)));
                dl->AddText(ImVec2(la.x + padL, wp.y + 2.0f * dpi),
                            col32(active ? p.accent : (hover ? p.text : p.textDim)), tr(kLayouts[i].label));
                if (hover) {
                    ImGui::SetTooltip("%s", tr(Str::SetLayout));
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !active) {
                        settings::Settings s = *view.settings;
                        s.ui.layout = kLayouts[i].layout;
                        if (s.ui.layout == settings::UiLayout::PianoRoll)
                            s.ui.masterScopeView = settings::MasterScopeView::RainbowEq;
                        actions.applySettings(s);
                    }
                }
                lx += widths[i] + btnGap;
            }
            // Przycisk Menu (Ustawienia) zawsze dostepny w pasku tytulu (kluczowe na ekranie dotykowym bez F10).
            const ImVec2 ma(lx, wp.y + dpi), mb(lx + menuW, wp.y + bar - dpi);
            const bool mhov = ImGui::IsMouseHoveringRect(ma, mb);
            dl->AddRectFilled(ma, mb, col32(settingsOpen_ ? withAlpha(p.accent, 0.25f) : (mhov ? p.gridBeat : p.panel)));
            dl->AddRect(ma, mb, col32(settingsOpen_ ? p.accent : (mhov ? p.focusBorder : p.border)));
            dl->AddText(ImVec2(ma.x + padL, wp.y + 2.0f * dpi),
                        col32(settingsOpen_ || mhov ? p.accent : p.text), tr(Str::BtnMenu));
            if (mhov) {
                ImGui::SetTooltip("%s", tr(Str::SetTitle));
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) openSettings();
            }
        }
    }
    if (focused) {
        const char* hint = tr(Str::HintTransport);
        const float hw = ImGui::CalcTextSize(hint).x;
        const float titleW = ImGui::CalcTextSize(tr(Str::PanelTransport)).x + 16.0f * dpi;
        if (wp.x + titleW + hw < classicHintRight)
            dl->AddText(ImVec2(classicHintRight - hw, wp.y + 2.0f * dpi), col32(p.textDim), hint);
    }

    const TransportState st = view.transport.state;
    const bool has = view.hasTrack();
    ButtonState btn[kTransportButtons];
    const bool hasList = view.playlists && view.playlists->playlistCount() > 0 &&
                         !view.playlists->playlist(view.playlists->activeIndex()).entries.empty();
    btn[0] = {hasList || has, false};                                           // prev
    btn[1] = {has && (st == TransportState::Stopped || st == TransportState::Paused ||
                      st == TransportState::Ended),
              st == TransportState::Playing};
    btn[2] = {st == TransportState::Playing, st == TransportState::Paused};
    btn[3] = {has && (st == TransportState::Playing || st == TransportState::Paused ||
                      st == TransportState::Ended),
              false};
    btn[4] = {hasList, false};                                                  // next
    btn[5] = {true, false};                                                     // open
    const char* labels[kTransportButtons] = {tr(Str::BtnPrev), tr(Str::BtnPlay), tr(Str::BtnPause),
                                             tr(Str::BtnStop),  tr(Str::BtnNext), tr(Str::BtnOpen)};

    const float seekBarH = compact ? 8.0f * dpi : 3.0f * dpi;
    const float seekReserve = compact ? 18.0f * dpi : 12.0f * dpi;
    const float py = wp.y + h - (compact ? 12.0f * dpi : 6.0f * dpi);
    const float areaY0 = wp.y + bar + 4.0f * dpi;
    const float areaY1 = py - 5.0f * dpi;
    const float areaH = std::max(1.0f, areaY1 - areaY0);
    const float bs = compact
                         ? std::clamp(areaH * 0.21f, lh * 1.45f, lh * 2.15f)
                         : std::min(h - bar - seekReserve - 6.0f * dpi, lh * 1.7f);
    const float leftX0 = wp.x + 8.0f * dpi;
    const float btnsTotalW = 6.0f * bs + 5.0f * 6.0f * dpi + 8.0f * dpi;
    const float btnsRight = leftX0 + btnsTotalW; // prawa krawedz przycisku eject

    const std::string title = view.loading ? sanitizeForDisplay(view.loadingName) : trackTitle(view, jp(view));
    ImFont* font = ImGui::GetFont();
    const float titleFontSize = ImGui::GetFontSize() * 1.18f;
    float titleH = 0.0f;
    if (compact) {
        const float maxTitleH = std::min(titleFontSize * 2.25f, areaH * 0.28f);
        const float measured = font->CalcTextSizeA(titleFontSize, FLT_MAX, std::max(lh * 6.0f, btnsTotalW), title.c_str()).y;
        titleH = std::clamp(measured, titleFontSize, maxTitleH);
    }
    const float by = compact
                         ? (areaY0 + titleH + 4.0f * dpi)
                         : (wp.y + bar + std::max(2.0f * dpi, (h - bar - seekReserve - bs) * 0.5f));
    float bx = leftX0;
    for (int i = 0; i < kTransportButtons; ++i) {
        const ImVec2 a(bx, by), b(bx + bs, by + bs);
        const bool hover = ImGui::IsMouseHoveringRect(a, b);
        const bool enabled = btn[i].enabled;
        const bool active = btn[i].active;
        dl->AddRectFilled(a, b, col32(active ? withAlpha(p.accent, 0.25f) : p.panelHeader));
        dl->AddRect(a, b, col32(hover && enabled ? p.focusBorder : p.border), 0.0f, 0,
                    hover && enabled ? 2.0f * dpi : 1.0f);
        tGrid_.reg(0, i);
        const bool ring = ringAt(tGrid_, focused, 0, i);
        const bool act = activatedAt(tGrid_, focused, 0, i) && enabled;
        if (ring) drawFocusRing(dl, a, b, dpi);
        const ImU32 ic = col32(!enabled ? withAlpha(p.textDim, 0.45f) : (active ? p.accent : p.text));
        const float m = bs * 0.28f;
        const float cx = bx + bs * 0.5f, cy = by + bs * 0.5f, r = bs * 0.5f - m;
        switch (i) {
        case 0:
            dl->AddRectFilled(ImVec2(cx - r, cy - r), ImVec2(cx - r + r * 0.35f, cy + r), ic);
            dl->AddTriangleFilled(ImVec2(cx + r, cy - r), ImVec2(cx + r, cy + r), ImVec2(cx - r * 0.5f, cy), ic);
            break;
        case 1:
            dl->AddTriangleFilled(ImVec2(cx - r * 0.7f, cy - r), ImVec2(cx - r * 0.7f, cy + r), ImVec2(cx + r, cy), ic);
            break;
        case 2:
            dl->AddRectFilled(ImVec2(cx - r, cy - r), ImVec2(cx - r * 0.25f, cy + r), ic);
            dl->AddRectFilled(ImVec2(cx + r * 0.25f, cy - r), ImVec2(cx + r, cy + r), ic);
            break;
        case 3:
            dl->AddRectFilled(ImVec2(cx - r, cy - r), ImVec2(cx + r, cy + r), ic);
            break;
        case 4:
            dl->AddRectFilled(ImVec2(cx + r - r * 0.35f, cy - r), ImVec2(cx + r, cy + r), ic);
            dl->AddTriangleFilled(ImVec2(cx - r, cy - r), ImVec2(cx - r, cy + r), ImVec2(cx + r * 0.5f, cy), ic);
            break;
        default: // "wysun": trojkat w gore nad kreska
            dl->AddTriangleFilled(ImVec2(cx - r, cy + r * 0.1f), ImVec2(cx + r, cy + r * 0.1f), ImVec2(cx, cy - r), ic);
            dl->AddRectFilled(ImVec2(cx - r, cy + r * 0.45f), ImVec2(cx + r, cy + r), ic);
            break;
        }
        if (hover) ImGui::SetTooltip("%s", labels[i]);
        {
            const bool mouseHit = hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            if (enabled && (mouseHit || act)) {
                nav.setFocus(Panel::Transport);
                switch (i) {
                case 0: actions.playPrevious(); break;
                case 4: actions.playNext(); break;
                case 1: actions.play(); break;
                case 2: actions.pause(); break;
                case 3: actions.stop(); break;
                case 5: openPicker(BrowserMode::AddFiles, view, actions, !mouseHit && nav.lastInputWasPad()); break;
                default: break;
                }
            }
        }
        bx += bs + 6.0f * dpi + (i == 4 ? 8.0f * dpi : 0.0f);
    }

    // Glosnosc: w ukladzie Classic poziomy suwak po prawej; w Compact pionowy fader jest w panelu Wzorzec.
    const float volW = lh * 6.0f;
    const float volLabelW = lh * 4.2f;
    const float volX1 = wp.x + w - 10.0f * dpi;
    const float volX0 = volX1 - volW;
    if (!compact) {
        const float vcy = by + bs * 0.5f;
        char vb[32];
        std::snprintf(vb, sizeof vb, "%s %d%%", tr(Str::Volume), static_cast<int>(view.volume * 100.0f + 0.5f));
        const float lw = ImGui::CalcTextSize(vb).x;
        dl->AddText(ImVec2(volX0 - lw - 8.0f * dpi, vcy - lh * 0.5f), col32(p.textDim), vb);
        const ImVec2 a(volX0, vcy - 3.0f * dpi), b(volX1, vcy + 3.0f * dpi);
        const ImVec2 ha(volX0, vcy - 8.0f * dpi), hb(volX1, vcy + 8.0f * dpi);
        if (!volumeDrag_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(ha, hb))
            volumeDrag_ = true;
        if (volumeDrag_) {
            actions.setVolume(std::clamp((io.MousePos.x - volX0) / volW, 0.0f, 1.0f));
            if (!io.MouseDown[0]) volumeDrag_ = false;
        }
        dl->AddRectFilled(a, b, col32(p.border));
        dl->AddRectFilled(a, ImVec2(volX0 + volW * std::clamp(view.volume, 0.0f, 1.0f), b.y), col32(p.accent));
        tGrid_.reg(2, 0);
        if (ringAt(tGrid_, focused, 2, 0)) drawFocusRing(dl, ha, hb, dpi);
    } else {
        tGrid_.reg(2, 0); // zachowanie nawigacji klawiatura (glosnosc) w panelu Transport
    }

    // Czas utworu.
    const SeekBar sb = [&] {
        const TrackInfo* ti = view.info.get();
        return makeSeekBar(view.transport.audibleFrame, view.transport.totalFrames,
                           ti ? ti->introFrames : 0, ti ? ti->loopFrames : 0,
                           ti ? ti->introFrames + ti->loopFrames : 0);
    }();
    const std::uint64_t shownPos =
        seekDrag_ ? fractionToFrame(seekFraction_, sb.length) : sb.position;
    char tb[64];
    if (view.loading) std::snprintf(tb, sizeof tb, "%s...", tr(Str::Loading));
    else if (sb.length == 0) std::snprintf(tb, sizeof tb, "0:00 / 0:00");
    else
        std::snprintf(tb, sizeof tb, "%s / %s", formatTime(framesToSeconds(shownPos, view.sampleRate)).c_str(),
                      sb.infinite ? "inf" : formatTime(framesToSeconds(sb.length, view.sampleRate)).c_str());

    if (compact) {
        // Lewa kolumna: zawijany tytul -> przyciski -> czas + info o utworze -> szybkie przyciski (F10/Petla/EN/F12).
        const float leftColW = std::max(lh * 6.0f, btnsRight - leftX0);
        dl->PushClipRect(ImVec2(leftX0, areaY0), ImVec2(btnsRight, areaY0 + titleH + 2.0f), true);
        dl->AddText(font, titleFontSize, ImVec2(leftX0, areaY0),
                    col32(has ? p.accent : p.textDim), title.c_str(), nullptr, leftColW);
        dl->PopClipRect();

        const float smallFont = ImGui::GetFontSize() * 0.84f;
        const float smallLh = lh * 0.88f;
        const float qBtnH = std::clamp(lh * 1.28f, lh + 2.0f * dpi, lh * 1.6f);
        const float qBtnY = areaY1 - qBtnH;
        const float qRowGap = 3.0f * dpi;
        const float layoutRowY = qBtnY - qBtnH - qRowGap;

        const float belowBtnsY = by + bs + 3.0f * dpi;
        const bool showLayoutRow = view.settings && (layoutRowY >= belowBtnsY + smallLh + 2.0f * dpi);
        const float metaBottomY = showLayoutRow ? layoutRowY : qBtnY;
        if (belowBtnsY + smallLh <= metaBottomY) {
            // Czas + skrot metadanych pod przyciskami transportu.
            std::string meta1, meta2;
            if (view.hasTrack()) {
                const loader::LoadedTrack& t = *view.track;
                const format::Gd3Language gl = gd3Lang(jp(view));
                if (t.gd3.present) {
                    meta1 = sanitizeForDisplay(t.gd3.game(gl));
                    const std::string sys = sanitizeForDisplay(t.gd3.system(gl));
                    const std::string aut = sanitizeForDisplay(t.gd3.author(gl));
                    if (!sys.empty() && !aut.empty()) meta2 = sys + " | " + aut;
                    else meta2 = !sys.empty() ? sys : aut;
                }
                if (meta2.empty() && view.info && !view.info->layout.devices.empty()) {
                    for (std::size_t di = 0; di < view.info->layout.devices.size(); ++di) {
                        if (di > 0) meta2 += " + ";
                        meta2 += view.info->layout.devices[di].name;
                    }
                }
            }
            const float timeW = ImGui::CalcTextSize(tb).x;
            clippedText(dl, leftX0, btnsRight, belowBtnsY, col32(p.text), tb);
            if (!meta1.empty() && leftX0 + timeW + 8.0f * dpi < btnsRight - lh * 3.0f) {
                const float mx = leftX0 + timeW + 8.0f * dpi;
                dl->PushClipRect(ImVec2(mx, belowBtnsY), ImVec2(btnsRight, std::min(metaBottomY - 2.0f * dpi, belowBtnsY + lh + 2.0f)), true);
                dl->AddText(font, smallFont, ImVec2(mx, belowBtnsY + (lh - smallFont) * 0.5f), col32(p.textDim), meta1.c_str());
                dl->PopClipRect();
            }
            const float line2Y = belowBtnsY + lh + 2.0f * dpi;
            if (!meta2.empty() && line2Y + smallLh <= metaBottomY - 1.0f * dpi) {
                dl->PushClipRect(ImVec2(leftX0, line2Y), ImVec2(btnsRight, metaBottomY - 1.0f * dpi), true);
                dl->AddText(font, smallFont, ImVec2(leftX0, line2Y), col32(p.textDim), meta2.c_str());
                dl->PopClipRect();
            }
        }

        // Szybki przelacznik ukladu/motywu nad paskiem HPF/LPF: [Klasyczny] [Kompakt] [Piano Roll]
        if (showLayoutRow) {
            struct LayoutItem { settings::UiLayout layout; Str label; };
            constexpr LayoutItem kLayouts[] = {
                {settings::UiLayout::Classic, Str::LayoutShortClassic},
                {settings::UiLayout::Compact, Str::LayoutShortCompact},
                {settings::UiLayout::PianoRoll, Str::LayoutShortPianoRoll},
            };
            const float qGap = 3.0f * dpi;
            const float lw = std::max(1.0f, (leftColW - 2.0f * qGap) / 3.0f);
            for (int li = 0; li < 3; ++li) {
                const float lx0 = leftX0 + static_cast<float>(li) * (lw + qGap);
                const float lx1 = (li == 2) ? btnsRight : (lx0 + lw);
                const ImVec2 qa(lx0, layoutRowY), qb(lx1, layoutRowY + qBtnH);
                const bool active = view.settings->ui.layout == kLayouts[li].layout;
                const bool hov = ImGui::IsMouseHoveringRect(qa, qb);
                dl->AddRectFilled(qa, qb, col32(active ? withAlpha(p.accent, 0.24f)
                                                       : (hov ? p.gridBeat : p.panelHeader)));
                dl->AddRect(qa, qb, col32(hov ? p.focusBorder : (active ? p.accent : p.border)));
                const char* lbl = tr(kLayouts[li].label);
                const ImVec2 ts = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, lbl);
                const float startX = qa.x + std::max(3.0f * dpi, (qb.x - qa.x - ts.x) * 0.5f);
                dl->PushClipRect(qa, qb, true);
                dl->AddText(font, smallFont, ImVec2(startX, qa.y + (qb.y - qa.y - ts.y) * 0.5f),
                            col32(active || hov ? p.accent : p.text), lbl);
                dl->PopClipRect();
                if (hov) {
                    ImGui::SetTooltip("%s", tr(Str::SetLayout));
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !active) {
                        settings::Settings s = *view.settings;
                        s.ui.layout = kLayouts[li].layout;
                        if (s.ui.layout == settings::UiLayout::PianoRoll)
                            s.ui.masterScopeView = settings::MasterScopeView::RainbowEq;
                        actions.applySettings(s);
                    }
                }
            }
        }

        // Szybkie przyciski na dole lewej kolumny: [● HPF] [●● LPF] [F10] [Petla] [EN/JP] [F12]
        if (qBtnY >= by + bs + 2.0f * dpi) {
            // Styl przyciskow vintage hi-fi (szczotkowana faza + diody LED stanu).
            auto hifiBtn = [&](float x0, float x1, const std::string& lbl, int ledCount, int ledState,
                               const char* tip) {
                // ledState: 0 = off, 1 = green (ON / LO), 2 = amber (HIGH)
                const ImVec2 qa(x0, qBtnY), qb(x1, areaY1);
                const bool hov = ImGui::IsMouseHoveringRect(qa, qb);
                const bool active = ledState > 0;
                const ImVec4 activeCol = (ledState == 2) ? p.vuMid : p.vuLow;
                dl->AddRectFilled(qa, qb, col32(active ? withAlpha(activeCol, 0.20f)
                                                       : (hov ? p.gridBeat : p.panelHeader)));
                // Vintage 3D faza: jasna gorna krawedz, ciemna dolna.
                dl->AddLine(ImVec2(qa.x + dpi, qa.y + dpi), ImVec2(qb.x - dpi, qa.y + dpi),
                            col32(withAlpha(p.text, active ? 0.25f : 0.14f)));
                dl->AddLine(ImVec2(qa.x + dpi, qb.y - dpi), ImVec2(qb.x - dpi, qb.y - dpi),
                            IM_COL32(0, 0, 0, 120));
                dl->AddRect(qa, qb, col32(hov ? p.focusBorder : (active ? activeCol : p.border)),
                            0.0f, 0, active ? 1.5f * dpi : 1.0f);

                const ImVec2 ts = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, lbl.c_str());
                const float ledR = std::max(2.3f, 2.7f * dpi);
                const float ledGap = 2.5f * dpi;
                const float ledsW = ledCount > 0 ? (static_cast<float>(ledCount) * (ledR * 2.0f) +
                                                    static_cast<float>(ledCount - 1) * ledGap + 4.0f * dpi)
                                                 : 0.0f;
                const float contentW = ledsW + ts.x;
                const float startX = qa.x + std::max(3.0f * dpi, (qb.x - qa.x - contentW) * 0.5f);
                const float midY = (qa.y + qb.y) * 0.5f;
                dl->PushClipRect(qa, qb, true);
                for (int li = 0; li < ledCount; ++li) {
                    const float lx = startX + ledR + static_cast<float>(li) * (ledR * 2.0f + ledGap);
                    const ImVec2 lc(lx, midY);
                    const bool lit = (ledCount == 1) ? (ledState > 0) : (ledState == li + 1);
                    const ImVec4 lcol = (li == 1) ? p.vuMid : p.vuLow;
                    if (lit) dl->AddCircleFilled(lc, ledR + 2.0f * dpi, col32(withAlpha(lcol, 0.32f)));
                    dl->AddCircleFilled(lc, ledR, col32(lit ? lcol : p.vuOff));
                    dl->AddCircle(lc, ledR, col32(lit ? p.text : p.border));
                }
                dl->AddText(font, smallFont,
                            ImVec2(startX + ledsW, qa.y + (qb.y - qa.y - ts.y) * 0.5f),
                            col32(active ? activeCol : (hov ? p.accent : p.text)), lbl.c_str());
                dl->PopClipRect();
                if (hov && tip) ImGui::SetTooltip("%s", tip);
                return hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            };
            auto quickBtn = [&](float x0, float x1, const std::string& lbl, bool active, const char* tip) {
                const ImVec2 qa(x0, qBtnY), qb(x1, areaY1);
                const bool hov = ImGui::IsMouseHoveringRect(qa, qb);
                dl->AddRectFilled(qa, qb, col32(active ? withAlpha(p.accent, 0.24f)
                                                       : (hov ? p.gridBeat : p.panelHeader)));
                dl->AddRect(qa, qb, col32(hov ? p.focusBorder : (active ? p.accent : p.border)));
                const ImVec2 ts = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, lbl.c_str());
                const float startX = qa.x + std::max(3.0f * dpi, (qb.x - qa.x - ts.x) * 0.5f);
                dl->PushClipRect(qa, qb, true);
                dl->AddText(font, smallFont,
                            ImVec2(startX, qa.y + (qb.y - qa.y - ts.y) * 0.5f),
                            col32(active || hov ? p.accent : p.text), lbl.c_str());
                dl->PopClipRect();
                if (hov && tip) ImGui::SetTooltip("%s", tip);
                return hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            };

            const float qGap = 3.0f * dpi;
            const float hpfW = std::clamp(leftColW * 0.19f, lh * 2.8f, leftColW * 0.23f);
            const float lpfW = std::clamp(leftColW * 0.27f, lh * 3.8f, leftColW * 0.32f);

            const bool hpfOn = view.settings && view.settings->playback.hpfFilter;
            if (hifiBtn(leftX0, leftX0 + hpfW, "HPF", 1, hpfOn ? 1 : 0, tr(Str::SetHpfFilter))) {
                if (view.settings) {
                    settings::Settings s = *view.settings;
                    s.playback.hpfFilter = !s.playback.hpfFilter;
                    actions.applySettings(s);
                }
            }
            const float lpfX0 = leftX0 + hpfW + qGap;
            const LpfMode lpfMode = view.settings ? view.settings->playback.lpfMode : LpfMode::Off;
            const char* lpfLbl = lpfMode == LpfMode::High ? "LPF HI" : (lpfMode == LpfMode::Lo ? "LPF LO" : "LPF");
            const int lpfLedState = lpfMode == LpfMode::High ? 2 : (lpfMode == LpfMode::Lo ? 1 : 0);
            if (hifiBtn(lpfX0, lpfX0 + lpfW, lpfLbl, 2, lpfLedState, tr(Str::SetWarmFilter))) {
                if (view.settings) {
                    settings::Settings s = *view.settings;
                    s.playback.lpfMode = static_cast<LpfMode>((static_cast<int>(s.playback.lpfMode) + 1) % 3);
                    actions.applySettings(s);
                }
            }

            const float bx0 = lpfX0 + lpfW + qGap;
            const std::uint32_t loops = view.settings ? view.settings->playback.loopCount : 2u;
            char loopLbl[24];
            if (loops == 0) std::snprintf(loopLbl, sizeof loopLbl, "inf");
            else std::snprintf(loopLbl, sizeof loopLbl, "%ux", loops);
            const bool touchUi = (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_IsTouchScreen) != 0;
            const float remW = std::max(4.0f, btnsRight - bx0 - 3.0f * qGap);
            const float menuW = touchUi ? remW * 0.34f : remW * 0.25f;
            const float otherW = (remW - menuW) / 3.0f;
            if (quickBtn(bx0, bx0 + menuW, touchUi ? tr(Str::BtnMenu) : "F10", settingsOpen_, tr(Str::SetTitle))) {
                openSettings();
            }
            const float bx1 = bx0 + menuW + qGap;
            if (quickBtn(bx1, bx1 + otherW, loopLbl, loops == 0, tr(Str::SetLoops))) {
                if (view.settings) {
                    settings::Settings s = *view.settings;
                    s.playback.loopCount = (s.playback.loopCount == 1u) ? 2u : (s.playback.loopCount == 2u ? 0u : 1u);
                    actions.applySettings(s);
                }
            }
            const float bx2 = bx1 + otherW + qGap;
            if (quickBtn(bx2, bx2 + otherW, jp(view) ? "JP" : "EN", jp(view), tr(Str::Gd3Toggle))) {
                toggleGd3(view, actions);
            }
            const float bx3 = bx2 + otherW + qGap;
            if (quickBtn(bx3, btnsRight, "F12", diag_, tr(Str::Diagnostics))) {
                diag_ = !diag_;
            }
        }

        // Prawa czesc panelu Transportu:
        // - na telefonie (< 7"): jedno duze okienko przelaczane kliknieciem: Wektoroskop -> Widmo -> EQ LED.
        // - na tablecie / desktopie: obok siebie kwadratowy wektoroskop i analizator widma.
        const float midX0 = btnsRight + 10.0f * dpi;
        const float panelRight = wp.x + w - 8.0f * dpi;
        const float remainW = panelRight - midX0;

        const ScopeBuffer* scb = view.scope;
        bool haveScope = false;
        if (scb && scb->epoch() == view.transport.epoch && view.transport.state != TransportState::Idle &&
            view.transport.state != TransportState::Failed)
            haveScope = scb->extract(view.transport.audibleFrame, kScopeFrames, scopeL_, scopeR_);

        auto drawMiniSpectrumBox = [&](const ImVec2& sa, const ImVec2& sbRect) {
            const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
            updateSpectrumBands(haveScope && st == TransportState::Playing, scopeL_, scopeR_,
                                view.sampleRate, dt, kMiniSpecBands, miniSpecLevel_, miniSpecPeak_, miniSpecPeakAge_);

            dl->AddRectFilled(sa, sbRect, col32(p.scopeCell));
            dl->AddRect(sa, sbRect, col32(p.scopeGrid));
            const float padS = 4.0f * dpi;
            const float axisH = smallLh + 1.0f * dpi;
            const float plotW = std::max(4.0f, (sbRect.x - sa.x) - 2.0f * padS);
            const float plotH = std::max(6.0f, (sbRect.y - sa.y) - 2.0f * padS - axisH);
            const float plotTop = sa.y + padS;
            const float plotB = plotTop + plotH;
            for (int gi = 1; gi < 4; ++gi) {
                const float gy = plotTop + plotH * static_cast<float>(gi) * 0.25f;
                dl->AddLine(ImVec2(sa.x + padS, gy), ImVec2(sbRect.x - padS, gy), col32(withAlpha(p.scopeGrid, 0.6f)));
            }
            const float gapX = std::max(1.0f, 1.5f * dpi);
            const float bw = (plotW - gapX * static_cast<float>(kMiniSpecBands - 1)) / static_cast<float>(kMiniSpecBands);
            for (int b = 0; b < kMiniSpecBands; ++b) {
                const float xBar = sa.x + padS + static_cast<float>(b) * (bw + gapX);
                const float bh = miniSpecLevel_[b] * plotH;
                if (bh > 0.5f) {
                    const ImVec4 c = miniSpecLevel_[b] > 0.82f ? p.vuHigh : (miniSpecLevel_[b] > 0.55f ? p.vuMid : p.vuLow);
                    dl->AddRectFilled(ImVec2(xBar, plotB - bh), ImVec2(xBar + bw, plotB), col32(c));
                }
                if (miniSpecPeak_[b] > 0.01f) {
                    const float pky = plotB - miniSpecPeak_[b] * plotH;
                    dl->AddRectFilled(ImVec2(xBar, pky - 1.8f * dpi), ImVec2(xBar + bw, pky), col32(p.accent));
                }
            }
            const float sr = view.sampleRate > 0 ? static_cast<float>(view.sampleRate) : 44100.0f;
            const float fMin = 45.0f, fMax = std::min(18000.0f, sr * 0.48f);
            struct FreqLbl { float hz; const char* txt; };
            constexpr FreqLbl kLbls[] = {{100.0f, "100"}, {1000.0f, "1k"}, {10000.0f, "10k"}};
            for (const FreqLbl& fl : kLbls) {
                if (fl.hz < fMin || fl.hz > fMax) continue;
                const float u = std::log(fl.hz / fMin) / std::log(fMax / fMin);
                const float tw = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, fl.txt).x;
                const float lx = std::clamp(sa.x + padS + plotW * u - tw * 0.5f, sa.x + padS, sbRect.x - padS - tw);
                dl->AddText(font, smallFont, ImVec2(lx, plotB + dpi), col32(p.textDim), fl.txt);
            }
        };

        if (phoneMode_) {
            if (remainW >= lh * 3.0f && areaH >= lh * 3.0f) {
                const ImVec2 va(midX0, areaY0), vb(panelRight, areaY1);
                const bool vhov = ImGui::IsMouseHoveringRect(va, vb);
                if (vhov && (isTouchScreen() ? touchTapReleased(dpi) : ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
                    phoneVisMode_ = (phoneVisMode_ + 1) % 3;
                }
                if (phoneVisMode_ == 0) {
                    dl->AddRectFilled(va, vb, col32(p.scopeCell));
                    dl->AddRect(va, vb, col32(vhov ? p.focusBorder : p.scopeGrid));
                    const float vecSize = std::min(areaH - 2.0f * dpi, remainW - 2.0f * dpi);
                    const float vx = midX0 + (remainW - vecSize) * 0.5f;
                    const float vy = areaY0 + (areaH - vecSize) * 0.5f;
                    drawVectorscope(dl, ImVec2(vx, vy), ImVec2(vx + vecSize, vy + vecSize), haveScope, scopeL_, scopeR_, dpi);
                } else if (phoneVisMode_ == 1) {
                    drawMiniSpectrumBox(va, vb);
                } else {
                    // Teczowy EQ LED w gornym panelu Transportu (24 pasma).
                    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
                    updateSpectrumBands(haveScope && st == TransportState::Playing, scopeL_, scopeR_,
                                        view.sampleRate, dt, kMiniSpecBands, miniSpecLevel_, miniSpecPeak_, miniSpecPeakAge_);
                    dl->AddRectFilled(va, vb, col32(p.scopeCell));
                    dl->AddRect(va, vb, col32(vhov ? p.focusBorder : p.scopeGrid));
                    const float padE = 4.0f * dpi;
                    const float plotW = std::max(4.0f, (vb.x - va.x) - 2.0f * padE);
                    const float plotH = std::max(6.0f, (vb.y - va.y) - 2.0f * padE);
                    const float plotB = va.y + padE + plotH;
                    const float gapX = std::max(1.5f, 2.0f * dpi);
                    const float gapY = std::max(1.5f, 2.0f * dpi);
                    const int segCount = std::clamp(static_cast<int>(plotH / (6.5f * dpi)), 6, 12);
                    const float segH = std::max(2.0f, (plotH - gapY * static_cast<float>(segCount - 1)) / static_cast<float>(segCount));
                    const float bw = std::max(2.0f, (plotW - gapX * static_cast<float>(kMiniSpecBands - 1)) / static_cast<float>(kMiniSpecBands));
                    const float round = std::min(segH * 0.4f, bw * 0.35f);
                    for (int b = 0; b < kMiniSpecBands; ++b) {
                        const float xBar = va.x + padE + static_cast<float>(b) * (bw + gapX);
                        const float t = static_cast<float>(b) / static_cast<float>(std::max(1, kMiniSpecBands - 1));
                        const ImVec4 bandCol = rainbowEqColor(t);
                        const int lit = static_cast<int>(std::ceil(miniSpecLevel_[b] * static_cast<float>(segCount) - 0.05f));
                        const int peakSeg = (miniSpecPeak_[b] > 0.03f)
                                                ? std::clamp(static_cast<int>(std::ceil(miniSpecPeak_[b] * static_cast<float>(segCount))) - 1,
                                                             0, segCount - 1)
                                                : -1;
                        for (int s = 0; s < segCount; ++s) {
                            const float sy1 = plotB - static_cast<float>(s) * (segH + gapY);
                            const float sy0 = sy1 - segH;
                            if (s < lit) {
                                const float topBoost = 0.08f * (static_cast<float>(s) / static_cast<float>(std::max(1, segCount - 1)));
                                const ImVec4 c(std::min(1.0f, bandCol.x + topBoost),
                                               std::min(1.0f, bandCol.y + topBoost),
                                               std::min(1.0f, bandCol.z + topBoost), 0.96f);
                                dl->AddRectFilled(ImVec2(xBar, sy0), ImVec2(xBar + bw, sy1), col32(c), round);
                            } else if (s == peakSeg) {
                                dl->AddRectFilled(ImVec2(xBar, sy0), ImVec2(xBar + bw, sy1), col32(withAlpha(bandCol, 0.72f)), round);
                            } else {
                                dl->AddRectFilled(ImVec2(xBar, sy0), ImVec2(xBar + bw, sy1), col32(withAlpha(p.vuOff, 0.55f)), round);
                            }
                        }
                    }
                }
                const char* modeLbl = phoneVisMode_ == 0 ? tr(Str::ScopeModeOsc)
                                    : phoneVisMode_ == 1 ? tr(Str::ScopeModeSpectrum)
                                                         : tr(Str::ScopeModeRainbowEq);
                const ImVec2 ms = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, modeLbl);
                const ImVec2 ba(vb.x - ms.x - 8.0f * dpi, va.y + 2.0f * dpi);
                const ImVec2 bb(vb.x - 2.0f * dpi, va.y + ms.y + 4.0f * dpi);
                dl->AddRectFilled(ba, bb, col32(withAlpha(p.panel, 0.78f)), 2.0f * dpi);
                dl->AddText(font, smallFont, ImVec2(ba.x + 3.0f * dpi, ba.y + dpi), col32(p.accent), modeLbl);
            }
        } else {
            float rightX0 = midX0;
            if (areaH >= lh * 3.0f && remainW >= lh * 3.0f) {
                const float vecSize = std::min(areaH, remainW);
                const float vy = areaY0 + (areaH - vecSize) * 0.5f;
                drawVectorscope(dl, ImVec2(midX0, vy), ImVec2(midX0 + vecSize, vy + vecSize), haveScope, scopeL_, scopeR_, dpi);
                rightX0 = midX0 + vecSize + 10.0f * dpi;
            }
            const float rightW = panelRight - rightX0;
            if (rightW >= lh * 6.0f && areaH >= lh * 3.0f) {
                drawMiniSpectrumBox(ImVec2(rightX0, areaY0), ImVec2(panelRight, areaY1));
            }
        }
    } else {
        const float tx = bx + 8.0f * dpi;
        const float ty = by + (bs - lh) * 0.5f;
        dl->AddText(ImVec2(tx, ty), col32(p.text), tb);
        const float titleX = tx + ImGui::CalcTextSize("00:00 / 00:00").x + lh;
        clippedText(dl, titleX, volX0 - volLabelW - 8.0f * dpi, ty, col32(has ? p.accent : p.textDim), title.c_str());
    }

    // Pasek pozycji (mysz: klik/przeciaganie; klawiatura: Lewo/Prawo przy fokusie panelu).
    const float px = wp.x + 8.0f * dpi;
    const float pw = w - 16.0f * dpi;
    const ImVec2 ha(px, py - 6.0f * dpi), hb(px + pw, py + seekBarH + 6.0f * dpi);
    if (!seekDrag_ && sb.length > 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        ImGui::IsMouseHoveringRect(ha, hb)) {
        seekDrag_ = true;
        nav.setFocus(Panel::Transport);
    }
    if (seekDrag_) {
        seekFraction_ = std::clamp(static_cast<double>((io.MousePos.x - px) / pw), 0.0, 1.0);
        if (!io.MouseDown[0]) {
            actions.seekToFrame(fractionToFrame(seekFraction_, sb.length));
            seekDrag_ = false;
            seekHold_ = kSeekHoldFrames;
        }
    }
    const double frac = seekDrag_ ? seekFraction_
                                  : (sb.length ? static_cast<double>(sb.position) / static_cast<double>(sb.length) : 0.0);
    tGrid_.reg(1, 0);
    if (ringAt(tGrid_, focused, 1, 0)) drawFocusRing(dl, ImVec2(px - 2.0f * dpi, py - 4.0f * dpi), ImVec2(px + pw + 2.0f * dpi, py + seekBarH + 4.0f * dpi), dpi);
    dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + seekBarH), col32(p.border));
    dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw * static_cast<float>(frac), py + seekBarH), col32(p.accent));
    if (sb.length > 0) {
        const float kx = px + pw * static_cast<float>(frac);
        const float kw = compact ? 3.5f * dpi : 2.0f * dpi;
        const float kh = compact ? 3.0f * dpi : 2.0f * dpi;
        dl->AddRectFilled(ImVec2(kx - kw, py - kh), ImVec2(kx + kw, py + seekBarH + kh), col32(p.text));
    }

    tGrid_.end();
    fontGuard.pop();
    ImGui::End();
}

void PlayerScreen::drawInfo(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##info", x, y, w, h)) { ImGui::End(); return; }
    const float infoScale = effectivePanelFontScale(panelFontInfo(view),
                                                    isCompactLayout(view));
    ScopedFontScale fontGuard(std::fabs(infoScale - 1.0f) > 0.005f, infoScale);
    if (clickedInside()) nav.setFocus(Panel::Info);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool focused = nav.focus() == Panel::Info;
    const float bar = drawFrame(dl, tr(Str::PanelInfo), focused);
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();

    // Przelacznik jezyka tagow EN/JP (klik lub F3), przy prawej krawedzi paska.
    {
        const char* lbl = jp(view) ? "EN [JP]" : "[EN] JP";
        const ImVec2 ts = ImGui::CalcTextSize(lbl);
        const ImVec2 a(wp.x + w - ts.x - 12.0f * dpi, wp.y + 1.0f), b(wp.x + w - 2.0f * dpi, wp.y + bar);
        const bool hover = ImGui::IsMouseHoveringRect(a, b);
        if (hover) {
            ImGui::SetTooltip("%s", tr(Str::Gd3Toggle));
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) toggleGd3(view, actions);
        }
        dl->AddText(ImVec2(wp.x + w - ts.x - 6.0f * dpi, wp.y + 2.0f * dpi),
                    col32(hover ? p.accent : p.text), lbl);
        if (focused && !modalOpen()) drawFocusRing(dl, ImVec2(a.x - 2.0f * dpi, a.y + dpi), ImVec2(b.x, b.y - dpi), dpi);
    }

    struct Row { std::string label, value; bool notice = false; bool wide = false; };
    std::vector<Row> rows;
    if (view.hasTrack()) {
        const loader::LoadedTrack& t = *view.track;
        const format::Gd3Language gl = gd3Lang(jp(view));
        auto add = [&](Str label, const std::string& value, bool notice = false) {
            if (!value.empty()) rows.push_back({tr(label), sanitizeForDisplay(value), notice});
        };
        rows.push_back({tr(Str::GdTitle), trackTitle(view, jp(view)), false});
        if (t.gd3.present) {
            add(Str::GdGame, t.gd3.game(gl));
            add(Str::GdSystem, t.gd3.system(gl));
            add(Str::GdAuthor, t.gd3.author(gl));
            add(Str::GdDate, t.gd3.releaseDate);
        }
        char vb[64];
        if (t.isGme() || t.isModule() || t.isSid() || t.isPsf()) {
            const std::string fmtName = ((t.isModule() || t.isSid() || t.isPsf()) && t.gme && !t.gme->formatLabel.empty())
                                            ? t.gme->formatLabel
                                            : std::string(format::trackFormatName(t.formatKind));
            if (t.subtrackCount > 1) {
                std::snprintf(vb, sizeof vb, "%s [%u/%u]%s",
                              fmtName.c_str(),
                              static_cast<unsigned>(t.subtrack) + 1u,
                              static_cast<unsigned>(t.subtrackCount),
                              t.wasGzip ? " (gzip)" : "");
            } else {
                std::snprintf(vb, sizeof vb, "%s%s",
                              fmtName.c_str(),
                              t.wasGzip ? " (gzip)" : "");
            }
        } else if (t.formatKind == format::TrackFormat::S98) {
            std::snprintf(vb, sizeof vb, "S98 v%u%s", (t.header.versionBcd >> 8) & 0xFFu,
                          t.wasGzip ? " (gzip)" : "");
        } else if (t.formatKind == format::TrackFormat::Dro) {
            std::snprintf(vb, sizeof vb, "DRO v%u.%u%s", (t.header.versionBcd >> 8) & 0xFFu,
                          t.header.versionBcd & 0xFFu, t.wasGzip ? " (gzip)" : "");
        } else if (t.formatKind == format::TrackFormat::Gym) {
            std::snprintf(vb, sizeof vb, "GYM%s", t.wasGzip ? " (gzip)" : "");
        } else {
            std::snprintf(vb, sizeof vb, "VGM %X.%02X%s", (t.header.versionBcd >> 8) & 0xFFu,
                          t.header.versionBcd & 0xFFu, t.wasGzip ? " (gzip)" : "");
        }
        add(Str::InfoFormat, vb);
        const std::uint32_t sr = view.sampleRate;
        add(Str::InfoLength, formatTime(framesToSeconds(view.info->totalFrames, sr)));
        if (t.stream.loopDisabled) {
            rows.push_back({tr(Str::InfoLoop), tr(Str::LoopDisabled), true});
        } else if (view.info->loopFrames > 0) {
            char lb[96];
            std::snprintf(lb, sizeof lb, "%s + %s", formatTime(framesToSeconds(view.info->introFrames, sr)).c_str(),
                          formatTime(framesToSeconds(view.info->loopFrames, sr)).c_str());
            add(Str::InfoLoop, lb);
        } else {
            add(Str::InfoLoop, tr(Str::LoopNone));
        }
        bool firstChip = true;
        if (t.isGme() || t.isModule() || t.isSid() || t.isPsf()) {
            for (const DeviceDesc& d : view.info->layout.devices) {
                rows.push_back({firstChip ? tr(Str::InfoChips) : "",
                                d.name + " (" + std::to_string(d.channelCount) + " ch)", false});
                firstChip = false;
            }
        } else {
            for (const format::ChipEntry& c : t.header.chips) {
                std::string v(chipTypeName(c.type));
                if (c.instance > 0) v += " #2";
                v += "  " + formatClock(c.clockHz);
                rows.push_back({firstChip ? tr(Str::InfoChips) : "", v, false});
                firstChip = false;
            }
        }
        if (t.gd3.present) {
            add(Str::GdRipper, t.gd3.converter);
            add(Str::GdNotes, t.gd3.notes);
        }
    } else {
        rows.push_back({"", tr(Str::NoFileHint), false, true});
    }

    // [E4] Wiersze sa zawijane do szerokosci panelu (tytuly, autorzy, notatki GD3, dlugie sciezki), wiec maja rozne
    // wysokosci; przewijanie jest w pikselach (krok = jeden wiersz tekstu), wspolna funkcja clampScroll.
    // W ukladzie Compact (gdy panel Info jest szeroki) wyswietlamy 2 lub 3 kolumny tekstu obok siebie.
    const bool compact = isCompactLayout(view);
    const int numCols = (compact && w >= lh * 34.0f && rows.size() > 2) ? 3
                        : (compact && w >= lh * 22.0f && rows.size() > 1) ? 2 : 1;
    const float lineH = lh + 3.0f * dpi;
    infoStep_ = lineH;
    const float padX = 6.0f * dpi;
    const float bodyTop = wp.y + bar + 4.0f * dpi;
    const float bodyBottom = wp.y + h - 2.0f * dpi;
    const float viewH = std::max(1.0f, bodyBottom - bodyTop);
    const float sbW = 4.0f * dpi;
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();

    if (numCols > 1) {
        const float colGap = 8.0f * dpi;
        const float usableW = std::max(lh * 8.0f, w - 2.0f * padX - sbW - 4.0f * dpi);
        const float colW = (usableW - colGap * static_cast<float>(numCols - 1)) / static_cast<float>(numCols);
        const float labelW = std::min(lh * 5.6f, colW * 0.36f);
        std::size_t splits[4] = {};
        const std::size_t baseCnt = rows.size() / static_cast<std::size_t>(numCols);
        const std::size_t remCnt = rows.size() % static_cast<std::size_t>(numCols);
        for (int c = 0; c < numCols; ++c)
            splits[c + 1] = splits[c] + baseCnt + (static_cast<std::size_t>(c) < remCnt ? 1u : 0u);
        auto wrapWidthOf = [&](const Row& r) { return std::max(lh, colW - (r.wide ? 0.0f : labelW)); };

        std::vector<float> heights(rows.size());
        float colH[3] = {0.0f, 0.0f, 0.0f};
        for (int c = 0; c < numCols; ++c) {
            for (std::size_t i = splits[c]; i < splits[c + 1]; ++i) {
                const Row& r = rows[i];
                const float vh = r.value.empty() ? 0.0f : ImGui::CalcTextSize(r.value.c_str(), nullptr, false, wrapWidthOf(r)).y;
                heights[i] = std::max(lh, vh) + 2.0f * dpi;
                colH[c] += heights[i];
            }
        }
        const float content = std::max({colH[0], colH[1], colH[2]});
        infoViewH_ = viewH;
        infoContentH_ = content;
        if (ImGui::IsWindowHovered()) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) infoScrollPx_ -= wheel * 2.0f * lineH;
        }
        infoScrollPx_ = std::round(clampScroll(infoScrollPx_, content, viewH));

        dl->PushClipRect(ImVec2(wp.x + 1.0f, bodyTop), ImVec2(wp.x + w - 1.0f, bodyBottom), true);
        auto drawColumn = [&](std::size_t from, std::size_t to, float cx) {
            float ry = bodyTop - infoScrollPx_;
            for (std::size_t i = from; i < to; ++i) {
                const Row& r = rows[i];
                if (ry + heights[i] >= bodyTop && ry <= bodyBottom) {
                    clippedText(dl, cx, cx + labelW - 2.0f * dpi, ry, col32(p.textDim), r.label.c_str());
                    if (!r.value.empty())
                        dl->AddText(font, fontSize, ImVec2(cx + (r.wide ? 0.0f : labelW), ry),
                                    col32(r.notice ? p.notice : p.text), r.value.c_str(), nullptr, wrapWidthOf(r));
                }
                ry += heights[i];
                if (ry > bodyBottom) break;
            }
        };
        for (int c = 0; c < numCols; ++c) {
            const float cx = wp.x + padX + static_cast<float>(c) * (colW + colGap);
            if (c > 0) {
                const float sepX = cx - colGap * 0.5f;
                dl->AddLine(ImVec2(sepX, bodyTop), ImVec2(sepX, bodyBottom), col32(p.border));
            }
            drawColumn(splits[c], splits[c + 1], cx);
        }
        dl->PopClipRect();
        if (content > viewH) {
            const Thumb t = scrollThumb(infoScrollPx_, content, viewH, viewH, 8.0f * dpi);
            dl->AddRectFilled(ImVec2(wp.x + w - sbW - dpi, bodyTop + t.pos), ImVec2(wp.x + w - dpi, bodyTop + t.pos + t.len), col32(p.border));
        }
    } else {
        const float labelW = lh * 6.5f;
        auto wrapWidthOf = [&](const Row& r) { return std::max(lh, w - padX - (r.wide ? 0.0f : labelW) - sbW - 4.0f * dpi); };
        std::vector<float> heights(rows.size());
        float content = 0.0f;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            const float vh = r.value.empty() ? 0.0f : ImGui::CalcTextSize(r.value.c_str(), nullptr, false, wrapWidthOf(r)).y;
            heights[i] = std::max(lh, vh) + 3.0f * dpi;
            content += heights[i];
        }
        infoViewH_ = viewH;
        infoContentH_ = content;
        if (ImGui::IsWindowHovered()) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) infoScrollPx_ -= wheel * 2.0f * lineH;
        }
        infoScrollPx_ = std::round(clampScroll(infoScrollPx_, content, viewH));

        dl->PushClipRect(ImVec2(wp.x + 1.0f, bodyTop), ImVec2(wp.x + w - 1.0f, bodyBottom), true);
        float ry = bodyTop - infoScrollPx_;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            if (ry + heights[i] >= bodyTop && ry <= bodyBottom) {
                dl->AddText(ImVec2(wp.x + padX, ry), col32(p.textDim), r.label.c_str());
                if (!r.value.empty())
                    dl->AddText(font, fontSize, ImVec2(wp.x + padX + (r.wide ? 0.0f : labelW), ry),
                                col32(r.notice ? p.notice : p.text), r.value.c_str(), nullptr, wrapWidthOf(r));
            }
            ry += heights[i];
            if (ry > bodyBottom) break;
        }
        dl->PopClipRect();
        if (content > viewH) { // wskaznik przewijania
            const Thumb t = scrollThumb(infoScrollPx_, content, viewH, viewH, 8.0f * dpi);
            dl->AddRectFilled(ImVec2(wp.x + w - sbW - dpi, bodyTop + t.pos), ImVec2(wp.x + w - dpi, bodyTop + t.pos + t.len), col32(p.border));
        }
    }
    fontGuard.pop();
    ImGui::End();
}

void PlayerScreen::drawTracker(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x, float y,
                               float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##tracker", x, y, w, h)) { ImGui::End(); return; }
    const bool compact = isCompactLayout(view);
    const float trkScale = effectivePanelFontScale(panelFontTracker(view), compact);
    ScopedFontScale fontGuard(std::fabs(trkScale - 1.0f) > 0.005f, trkScale);
    if (clickedInside()) nav.setFocus(Panel::Tracker);
    kGrid_.begin();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool focused = nav.focus() == Panel::Tracker;
    const ImGuiIO& io = ImGui::GetIO();

    const int nch = channelCount(view);
    const chipstate::Pattern* pat = view.pattern.get();
    const bool hasLoop = view.info && view.info->loopFrames > 0;
    PatternTiming timing;
    std::uint64_t cur = 0;
    float rowFrac = 0.0f;
    currentRow_ = -1;
    if (pat) {
        timing = timingOf(*pat, hasLoop);
        cur = rowAtFrame(view.transport.audibleFrame, view.sampleRate, timing);
        rowFrac = rowFractionAtFrame(view.transport.audibleFrame, view.sampleRate, timing);
        currentRow_ = static_cast<long long>(cur);
    }

    char title[128];
    int len = std::snprintf(title, sizeof title, "%s  %d ch", tr(Str::PanelTracker), nch);
    if (visCols_ > 0 && visCols_ < nch && len > 0 && len < static_cast<int>(sizeof title)) // przewijanie poziome (z poprzedniej klatki)
        len += std::snprintf(title + len, sizeof title - static_cast<std::size_t>(len), " (%d-%d)", firstChan_ + 1,
                             firstChan_ + visCols_);
    if (pat && len > 0 && len < static_cast<int>(sizeof title))
        std::snprintf(title + len, sizeof title - static_cast<std::size_t>(len), "  %llX/%llX",
                      static_cast<unsigned long long>(cur),
                      static_cast<unsigned long long>(pat->rowCount ? pat->rowCount - 1 : 0));
    trackerW_ = w;
    const float titleBar = drawFrame(dl, title, focused);
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const float cw = ImGui::CalcTextSize("0").x;
    const ImVec2 wp = ImGui::GetWindowPos();
    if (focused) { // podpowiedz klawiszy w pasku tytulu (jak w panelu Transport)
        const char* hint = tr(Str::HintChannels);
        const float hw = ImGui::CalcTextSize(hint).x;
        const float titleW = ImGui::CalcTextSize(title).x;
        if (hw + titleW + lh * 4.0f < w)
            dl->AddText(ImVec2(wp.x + w - hw - 8.0f * dpi, wp.y + 2.0f * dpi), col32(p.text), hint);
    }
    const float toolH = lh + 6.0f * dpi;
    drawChannelToolbar(nav, view, actions, wp.x, wp.y + titleBar + dpi, w, toolH, focused);
    const float bar = titleBar + toolH + dpi;

    if (nch == 0) {
        clippedText(dl, wp.x + 8.0f * dpi, wp.x + w - 4.0f * dpi, wp.y + bar + 6.0f * dpi, col32(p.textDim),
                    tr(Str::NoChannels));
        visCols_ = 0;
        kGrid_.reg(1, 0);
        kGrid_.end();
        fontGuard.pop();
        ImGui::End();
        return;
    }
    const TrackInfo& ti = *view.info;
    chan_ = std::clamp(chan_, 0, nch - 1);
    columnMap_ = mapPatternColumns(ti.layout, pat);

    // ---- geometria: [urzadzenia][pasek oscyloskopow][naglowki][wzorzec], kolumny wspolne ----
    // [E4] Kolumny sa 2x szersze niz w E3; gdy ich suma nie miesci sie w panelu, wszystkie (oscyloskopy, naglowki
    // M/S, wzorzec) przewijaja sie poziomo razem (colScroll_, piksele), a numery wierszy zostaja z lewej.
    const bool showFx = view.patternHasEffects;
    const bool touchTracker = isTouchScreen();
    const float rowH = lh + 2.0f * dpi;
    const float headH = touchTracker ? std::max(lh * 1.95f, 28.0f * dpi) : (lh + 4.0f * dpi);
    const float devH = lh + 2.0f * dpi;
    const int cellChars = showFx ? kCellCharsFx : kCellCharsNoFx;
    int digits = 2;
    if (pat && pat->rowCount > 1)
        for (std::uint64_t v = (pat->rowCount - 1) >> 8; v != 0; v >>= 4) ++digits; // 2 cyfry do 0xFF
    if (digits < 2) digits = 2;
    float numW = std::floor(cw * (static_cast<float>(digits) + 1.5f));
    if (compact) numW = std::max(numW, std::floor(cw * 4.6f));
    const float left = wp.x + 4.0f * dpi;
    const float viewL = left + numW;
    const float rightEdge = wp.x + w - 4.0f * dpi;
    const float viewW = std::max(1.0f, rightEdge - viewL);
    const float baseColW = compact ? compactChannelColumnWidth(cw, cellChars) : channelColumnWidth(cw, cellChars);
    // W ukladzie Compact automatycznie rozszerzamy kolumny (i pary oscyloskopow nad nimi),
    // aby przy mniejszej liczbie kanalow wzorzec zawsze wypelnial cala szerokosc okna.
    const float colW = (compact && nch > 0 && static_cast<float>(nch) * baseColW < viewW)
                           ? std::floor(viewW / static_cast<float>(nch))
                           : baseColW;
    colWidthPx_ = colW;
    const float content = contentWidth(nch, colW);
    const bool scrollable = content > viewW + 0.5f;
    const float sbH = scrollable ? 9.0f * dpi : 0.0f;
    const float gap = std::max(2.0f, 2.0f * dpi);

    const float stripWanted = strip_ == ScopeStrip::Hidden
                                  ? 0.0f
                                  : (compact ? lh * (strip_ == ScopeStrip::Large ? 11.0f : 6.4f)
                                             : lh * (strip_ == ScopeStrip::Large ? 8.4f : 4.2f));
    const float stripH = std::min(stripWanted, (h - bar) * (compact ? 0.42f : 0.4f));
    float yy = wp.y + bar + 2.0f * dpi;
    const float devTop = yy;
    yy += devH;
    const float stripTop = yy;
    yy += stripH > 0.0f ? stripH + 2.0f * dpi : 0.0f;
    const float headTop = yy;
    yy += headH;
    const float gridTop = yy + dpi;
    const float gridBottom = wp.y + h - dpi - sbH;
    const int visRows = std::max(1, static_cast<int>((gridBottom - gridTop) / rowH));
    const int cursorIdx = visRows / 2;

    // Pionowy fader glosnosci w wolnej kolumnie po lewej stronie oscyloskopow (Compact).
    bool volFaderHovered = false;
    if (compact) {
        const float fx0 = left;
        const float fx1 = viewL - 4.0f * dpi;
        const float fy0 = devTop;
        const float fy1 = headTop + headH;
        if (fx1 - fx0 >= 14.0f * dpi && fy1 - fy0 >= lh * 4.0f) {
            const float fcx = (fx0 + fx1) * 0.5f;
            const float trackY0 = fy0 + lh + 4.0f * dpi;
            const float trackY1 = fy1 - lh - 3.0f * dpi;
            const float trackH = std::max(12.0f, trackY1 - trackY0);
            const ImVec2 hitA(fx0, fy0), hitB(fx1, fy1);
            volFaderHovered = !modalOpen() && ImGui::IsMouseHoveringRect(hitA, hitB);
            if (!volumeDrag_ && volFaderHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                volumeDrag_ = true;
                nav.setFocus(Panel::Transport);
            }
            if (volumeDrag_) {
                const float frac = std::clamp(1.0f - (io.MousePos.y - trackY0) / trackH, 0.0f, 1.0f);
                actions.setVolume(frac);
                if (!io.MouseDown[0]) volumeDrag_ = false;
            }
            if (volFaderHovered && io.MouseWheel != 0.0f) {
                const float nv = std::clamp(view.volume + (io.MouseWheel > 0.0f ? kVolumeStep : -kVolumeStep), 0.0f, 1.0f);
                actions.setVolume(nv);
            }
            // Wartosc procentowa u gory
            char pct[12];
            std::snprintf(pct, sizeof pct, "%d%%", static_cast<int>(view.volume * 100.0f + 0.5f));
            const float pctW = ImGui::CalcTextSize(pct).x;
            dl->AddText(ImVec2(fcx - pctW * 0.5f, fy0 + dpi),
                        col32(volumeDrag_ || volFaderHovered ? p.accent : p.textDim), pct);
            // Tor fadera + podzialki
            const float trW = 4.0f * dpi;
            const ImVec2 ta(fcx - trW * 0.5f, trackY0), tb(fcx + trW * 0.5f, trackY1);
            dl->AddRectFilled(ta, tb, col32(p.border));
            for (int t = 1; t <= 3; ++t) {
                const float ty = trackY0 + trackH * static_cast<float>(t) * 0.25f;
                dl->AddLine(ImVec2(fcx - 7.0f * dpi, ty), ImVec2(fcx - 4.0f * dpi, ty), col32(p.scopeGrid));
                dl->AddLine(ImVec2(fcx + 4.0f * dpi, ty), ImVec2(fcx + 7.0f * dpi, ty), col32(p.scopeGrid));
            }
            const float volClamped = std::clamp(view.volume, 0.0f, 1.0f);
            const float fillY = trackY1 - trackH * volClamped;
            dl->AddRectFilled(ImVec2(ta.x, fillY), tb, col32(p.accent));
            // Uchwyt suwaka
            const float capW = std::min((fx1 - fx0) * 0.72f, 14.0f * dpi);
            const float capH = 5.0f * dpi;
            const ImVec2 ca(fcx - capW * 0.5f, fillY - capH * 0.5f);
            const ImVec2 cb(fcx + capW * 0.5f, fillY + capH * 0.5f);
            dl->AddRectFilled(ca, cb, col32(volumeDrag_ || volFaderHovered ? p.accent : p.text));
            dl->AddRect(ca, cb, col32(p.panel));
            // Etykieta na dole
            const char* vLbl = tr(Str::Volume);
            const float vLblW = ImGui::CalcTextSize(vLbl).x;
            dl->AddText(ImVec2(fcx - vLblW * 0.5f, trackY1 + 2.0f * dpi), col32(p.textDim), vLbl);
            if (volFaderHovered) ImGui::SetTooltip("%s %s", vLbl, pct);
        }
    }

    // Kolko: z Shift przesuwa widok, bez Shift kursor kanalu (widok podaza za kursorem).
    if (ImGui::IsWindowHovered() && !volFaderHovered) {
        const float wheel = io.MouseWheel;
        if (wheel != 0.0f) {
            if (io.KeyShift) colScroll_ = wheelScroll(colScroll_, wheel, colW * 0.5f, content, viewW);
            else chan_ = std::clamp(chan_ + (wheel < 0 ? 1 : -1), 0, nch - 1);
        }
        if (io.MouseWheelH != 0.0f) colScroll_ = wheelScroll(colScroll_, io.MouseWheelH, colW * 0.5f, content, viewW);
    }
    // Pasek przewijania (u dolu panelu): klik w tor skacze, przeciaganie uchwytu.
    const float sbY0 = wp.y + h - sbH, sbY1 = wp.y + h - dpi;
    if (scrollable) {
        const Thumb th = scrollThumb(colScroll_, content, viewW, viewW, 16.0f * dpi);
        // Start przeciagania tylko gdy okno trackera jest pod kursorem i nie ma modalu (inaczej klik w okno/okno dialogowe
        // nad trackerem przejmowalby pasek).
        if (!colDrag_ && !modalOpen() && ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::IsMouseHoveringRect(ImVec2(viewL, sbY0), ImVec2(rightEdge, sbY1))) {
            colDrag_ = true;
            const float mx = io.MousePos.x - viewL;
            colDragGrab_ = (mx >= th.pos && mx <= th.pos + th.len) ? mx - th.pos : th.len * 0.5f;
            nav.setFocus(Panel::Tracker);
        }
        if (colDrag_) {
            if (!io.MouseDown[0]) colDrag_ = false;
            else colScroll_ = offsetFromThumb(io.MousePos.x - viewL - colDragGrab_, content, viewW, viewW, th.len);
        }
    } else {
        colDrag_ = false;
    }
    // Fokus (kursor kanalu) ZAWSZE na widocznej kolumnie: ruch kursora (pad/klawiatura/kolko) lub zmiana szerokosci
    // okna przewija widok do kolumny; reczne przewiniecie (Shift+kolko, pasek) przesuwa kursor na widoczna kolumne.
    colScroll_ = clampScroll(colScroll_, content, viewW);
    if (chan_ != lastRevealChan_ || std::fabs(viewW - lastViewW_) > 0.5f) {
        colScroll_ = revealColumn(colScroll_, chan_, nch, colW, viewW);
    } else {
        const ColumnRange fr = fullyVisibleColumns(colScroll_, nch, colW, viewW);
        if (fr.count() > 0) chan_ = std::clamp(chan_, fr.first, fr.last);
    }
    colScroll_ = std::round(clampScroll(colScroll_, content, viewW));
    lastRevealChan_ = chan_;
    lastViewW_ = viewW;
    chanFullyVisible_ = columnFullyVisible(chan_, colScroll_, colW, viewW);
    const ColumnRange vis = columnsInView(colScroll_, nch, colW, viewW);
    firstChan_ = vis.first;
    visCols_ = vis.count();
    auto colX = [&](int ch) { return viewL + static_cast<float>(ch) * colW - colScroll_; };

    // Auto-wzmocnienie przebiegow: stan zerowany przy nowym utworze.
    if (gainTrack_ != view.track.get() || autoGain_.size() != static_cast<std::size_t>(nch)) {
        autoGain_.assign(static_cast<std::size_t>(nch), ScopeAutoGain{});
        gainTrack_ = view.track.get();
    }
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    const ChannelScopeBuffer* cs = view.channelScopes;
    const bool epochOk = cs && cs->epoch() == view.transport.epoch &&
                         view.transport.state != TransportState::Idle &&
                         view.transport.state != TransportState::Failed;

    // ---- kolumny: urzadzenie, oscyloskop + VU, naglowek z nazwa i M/S ----
    dl->PushClipRect(ImVec2(viewL, devTop), ImVec2(rightEdge + dpi, gridBottom + dpi), true);
    auto drawSingleChannelScope = [&](int ch, float sx0, float sy0, float sx1, float sy1, bool showBadge) {
        const ChannelRef& ref = ti.layout.channels[static_cast<std::size_t>(ch)];
        const bool selected = ch == chan_;
        const bool audible = !view.mix || view.mix->audible(ch);
        const ImVec4 chVec = p.channel[ch % kChannelCount];
        dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx1, sy1), col32(p.scopeCell));
        dl->AddRect(ImVec2(sx0, sy0), ImVec2(sx1, sy1),
                    col32(selected ? (focused && kGrid_.row == 1 ? p.focusBorder : p.textDim) : p.border), 0.0f, 0,
                    selected ? 2.0f * dpi : 1.0f);
        const float boxW = sx1 - sx0;
        const float vuW = std::clamp(boxW * 0.05f, 4.0f * dpi, 8.0f * dpi);
        const ImVec2 wa(sx0 + 2.0f * dpi, sy0 + 2.0f * dpi), wb(sx1 - vuW - 4.0f * dpi, sy1 - 2.0f * dpi);
        const ImVec2 va(sx1 - vuW - 2.0f * dpi, sy0 + 2.0f * dpi), vb(sx1 - 2.0f * dpi, sy1 - 2.0f * dpi);
        const bool live = epochOk && cs->live(ref.deviceIdx, ref.channelIdx);
        const bool have = live && cs->extract(ref.deviceIdx, ref.channelIdx, view.transport.audibleFrame,
                                              kChannelScopeFrames, wave_);
        if (have) {
            float winPeak = 0.0f;
            for (const float v : wave_) winPeak = std::max(winPeak, std::fabs(v));
            const float gain = autoGain_[static_cast<std::size_t>(ch)].update(winPeak, dt);
            drawWave(dl, wa, wb, wave_, gain, audible ? chVec : withAlpha(chVec, 0.30f), wavePts_);
        } else {
            drawWave(dl, wa, wb, {}, 1.0f, chVec, wavePts_);
            if (!live) drawCenteredTag(dl, wa, wb, tr(Str::ScopeNa), withAlpha(p.textDim, 0.8f), false);
        }
        if (showBadge) {
            char badge[16];
            std::snprintf(badge, sizeof badge, "%d", ch + 1);
            clippedText(dl, wa.x + 2.0f * dpi, wb.x, sy0 + dpi,
                        col32(audible ? withAlpha(chVec, 0.85f) : withAlpha(p.textDim, 0.6f)), badge);
        }
        if (!audible) drawCenteredTag(dl, wa, wb, tr(Str::MuteTag), p.muteOn, true);
        if (vb.y - va.y > 6.0f && static_cast<std::size_t>(ch) < vu_.size())
            drawVuBar(dl, va, vb, vu_.channel(static_cast<std::size_t>(ch)), !audible);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::IsMouseHoveringRect(ImVec2(std::max(sx0, viewL), sy0), ImVec2(std::min(sx1, rightEdge), sy1))) {
            chan_ = ch;
            nav.setFocus(Panel::Tracker);
        }
    };

    // W ukladzie Compact: 2 rzedy oscyloskopow (rzad 1: kanaly nieparzyste 1,3,5..., rzad 2: parzyste 2,4,6...),
    // kazdy o szerokosci pary kolumn (2 * colW) dokladnie w osi nad swoimi dwiema kolumnami nut.
    if (compact && stripH > 0.0f) {
        const float rowGap = std::max(2.0f, 2.0f * dpi);
        const float eachH = std::max(4.0f, (stripH - rowGap) * 0.5f);
        const float row1Y0 = stripTop;
        const float row1Y1 = stripTop + eachH;
        const float row2Y0 = row1Y1 + rowGap;
        const float row2Y1 = stripTop + stripH;
        const int firstPair = vis.first / CompactLayoutConfig::CHANNELS_PER_SCOPE;
        const int lastPair = vis.last / CompactLayoutConfig::CHANNELS_PER_SCOPE;
        for (int pair = firstPair; pair <= lastPair; ++pair) {
            const int chOdd = pair * 2;      // 1, 3, 5... (0-based: 0, 2, 4...)
            const int chEven = pair * 2 + 1; // 2, 4, 6... (0-based: 1, 3, 5...)
            const float px0 = colX(chOdd);
            const bool hasSecond = chEven < nch;
            const float px1 = px0 + (hasSecond ? 2.0f * colW : colW) - gap;
            drawSingleChannelScope(chOdd, px0, row1Y0, px1, row1Y1, true);
            if (hasSecond) {
                drawSingleChannelScope(chEven, px0, row2Y0, px1, row2Y1, true);
            } else {
                // Nieparzysta liczba kanalow: puste przyciemnione miejsce w rzedzie 2 pod ostatnim kanalem.
                dl->AddRectFilled(ImVec2(px0, row2Y0), ImVec2(px1, row2Y1), col32(withAlpha(p.scopeCell, 0.5f)));
                dl->AddRect(ImVec2(px0, row2Y0), ImVec2(px1, row2Y1), col32(withAlpha(p.border, 0.5f)));
            }
        }
    }

    for (int ch = vis.first; ch <= vis.last; ++ch) {
        const ChannelRef& ref = ti.layout.channels[static_cast<std::size_t>(ch)];
        const DeviceDesc* dev = ref.deviceIdx < ti.layout.devices.size() ? &ti.layout.devices[ref.deviceIdx] : nullptr;
        const float cx = colX(ch);
        const float x1 = cx + colW - gap;
        const bool selected = ch == chan_;
        const bool audible = !view.mix || view.mix->audible(ch);
        const ImVec4 chVec = p.channel[ch % kChannelCount];

        // Nazwa ukladu nad pierwsza widoczna kolumna ukladu (przycieta do jego widocznych kolumn).
        const bool newDev = ch == vis.first || ti.layout.channels[static_cast<std::size_t>(ch - 1)].deviceIdx != ref.deviceIdx;
        if (newDev && dev) {
            int run = 1;
            while (ch + run <= vis.last &&
                   ti.layout.channels[static_cast<std::size_t>(ch + run)].deviceIdx == ref.deviceIdx)
                ++run;
            const std::string dn = dev->name.empty() ? std::string(chipTypeName(dev->type)) : dev->name;
            clippedText(dl, std::max(cx, viewL) + cw * 0.5f, std::min(cx + static_cast<float>(run) * colW - gap, rightEdge),
                        devTop + dpi, col32(p.textDim), dn.c_str());
        }

        // Oscyloskop kanalu (rzad na gorze) z VU przy prawej krawedzi ramki - tylko w ukladzie Classic.
        if (!compact && stripH > 0.0f) {
            drawSingleChannelScope(ch, cx, stripTop, x1, stripTop + stripH, false);
        }

        // Naglowek kolumny wzorca: nazwa kanalu (kolor kanalu) + M / S (przewijaja sie razem z kolumna).
        char hd[40];
        if (dev && ref.channelIdx < dev->channelNames.size())
            std::snprintf(hd, sizeof hd, "%s", dev->channelNames[ref.channelIdx].c_str());
        else std::snprintf(hd, sizeof hd, "CH%d", ch + 1);
        dl->AddRectFilled(ImVec2(cx, headTop), ImVec2(x1, headTop + headH),
                          col32(withAlpha(chVec, selected ? 0.35f : 0.15f)));
        const float bsGap = touchTracker ? 4.0f * dpi : 2.0f * dpi;
        const float bs = headH - (touchTracker ? 3.0f * dpi : 4.0f * dpi);
        const ImVec2 sPos(x1 - bs - bsGap, headTop + (headH - bs) * 0.5f);
        const ImVec2 mPos(sPos.x - bs - bsGap, sPos.y);
        const bool isMuted = view.mix && view.mix->muted(ch);
        const bool isSolo = view.mix && view.mix->solo(ch);
        bool boxClick = false;
        if (mPos.x >= viewL && sPos.x + bs <= rightEdge) {   // przyciete M/S (czesciowo poza widokiem) nie reaguja
            if (drawToggleBox(dl, mPos, bs, "M", isMuted, p.muteOn, tr(Str::TipMute))) { actions.toggleChannelMute(ch); boxClick = true; }
            if (drawToggleBox(dl, sPos, bs, "S", isSolo, p.soloOn, tr(Str::TipSolo))) { actions.toggleChannelSolo(ch); boxClick = true; }
        }
        clippedText(dl, std::max(cx, viewL) + cw * 0.5f, std::min(mPos.x - 2.0f * dpi, rightEdge),
                    headTop + (headH - lh) * 0.5f,
                    col32(audible ? chVec : withAlpha(chVec, 0.45f)), hd);

        // Klik w kolumne (poza M/S i poza obszarem 2-rzedowych oscyloskopow w Compact): wybor kanalu.
        const float hitTop = (!compact && stripH > 0.0f) ? stripTop : headTop;
        if (!boxClick && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::IsMouseHoveringRect(ImVec2(std::max(cx, viewL), hitTop),
                                       ImVec2(std::min(x1, rightEdge), gridBottom))) {
            chan_ = ch;
            nav.setFocus(Panel::Tracker);
        }
    }
    dl->PopClipRect();

    // ---- wzorzec: kursor odtwarzania stoi nieruchomo w srodku, a wiersze przesuwaja sie plynnie (60 kl/s) ----
    dl->PushClipRect(ImVec2(wp.x, gridTop), ImVec2(wp.x + w, gridBottom + dpi), true);
    const bool hasCover = (view.coverTexture != 0 && view.coverWidth > 0 && view.coverHeight > 0);
    if (hasCover) {
        const ImVec2 bgA(left, gridTop);
        const ImVec2 bgB(rightEdge, gridBottom);
        const float bw = std::max(1.0f, bgB.x - bgA.x);
        const float bh = std::max(1.0f, bgB.y - bgA.y);
        const float imgAspect = static_cast<float>(view.coverWidth) / static_cast<float>(view.coverHeight);
        const float boxAspect = bw / bh;
        ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
        if (imgAspect > boxAspect) {
            const float visU = boxAspect / imgAspect;
            uv0.x = 0.5f * (1.0f - visU);
            uv1.x = 1.0f - uv0.x;
        } else {
            const float visV = imgAspect / boxAspect;
            uv0.y = 0.5f * (1.0f - visV);
            uv1.y = 1.0f - uv0.y;
        }
        dl->AddImage(static_cast<ImTextureID>(view.coverTexture), bgA, bgB, uv0, uv1, IM_COL32(255, 255, 255, 84));
        dl->AddRectFilled(bgA, bgB, col32(withAlpha(p.panel, 0.40f)));
    }
    const float cursorY = gridTop + static_cast<float>(cursorIdx) * rowH;
    const float subRowPx = pat ? rowFrac * rowH : 0.0f;
    if (!pat) {
        clippedText(dl, left + cw, rightEdge, cursorY, col32(p.textDim),
                    tr(view.patternBuilding || view.loading ? Str::PatternBuilding : Str::PatternNone));
    }
    static const char* const kDots = "\xC2\xB7\xC2\xB7\xC2\xB7";
    const ImU32 dimEmpty = col32(withAlpha(p.textDim, 0.40f));
    const ImU32 barBgCol = col32(hasCover ? withAlpha(p.gridBar, 0.55f) : p.gridBar);
    const ImU32 beatBgCol = col32(hasCover ? withAlpha(p.gridBeat, 0.42f) : p.gridBeat);
    for (int i = 0; pat && i <= visRows; ++i) {
        const float ry = gridTop + static_cast<float>(i) * rowH - subRowPx;
        if (ry + rowH < gridTop || ry > gridBottom + dpi) continue;
        const std::optional<std::uint64_t> dr = displayRow(static_cast<std::int64_t>(cur) + (i - cursorIdx), timing);
        const ImVec2 a(left, ry), b(rightEdge, ry + rowH);
        if (dr) {
            if (*dr % 16 == 0) dl->AddRectFilled(a, b, barBgCol);
            else if (*dr % 4 == 0) dl->AddRectFilled(a, b, beatBgCol);
        }
    }
    if (pat) {
        dl->AddRectFilled(ImVec2(left, cursorY), ImVec2(rightEdge, cursorY + rowH), col32(p.cursorRow));
        if (chan_ >= vis.first && chan_ <= vis.last) {
            const float selX = colX(chan_);
            dl->PushClipRect(ImVec2(viewL, cursorY), ImVec2(rightEdge + dpi, cursorY + rowH), true);
            dl->AddRectFilled(ImVec2(selX, cursorY), ImVec2(selX + colW - gap, cursorY + rowH),
                              col32(focused ? p.cursorCell : withAlpha(p.cursorCell, 0.45f)));
            dl->PopClipRect();
        }
    }
    for (int i = 0; pat && i <= visRows; ++i) {
        const float ry = gridTop + static_cast<float>(i) * rowH - subRowPx;
        if (ry + rowH < gridTop || ry > gridBottom + dpi) continue;
        const bool isCursor = i == cursorIdx;
        const std::optional<std::uint64_t> dr = displayRow(static_cast<std::int64_t>(cur) + (i - cursorIdx), timing);
        if (!dr) continue;

        char rn[24];
        std::snprintf(rn, sizeof rn, "%0*llX", digits, static_cast<unsigned long long>(*dr));
        dl->AddText(ImVec2(left + cw * 0.5f, ry + dpi), col32(isCursor || *dr % 4 == 0 ? p.text : p.textDim), rn);

        dl->PushClipRect(ImVec2(viewL, std::max(ry, gridTop)), ImVec2(rightEdge + dpi, std::min(ry + rowH, gridBottom + dpi)), true);   // komorki przewijaja sie pod numerami
        for (int ch = vis.first; ch <= vis.last; ++ch) {
            const float cx = colX(ch);
            const float tx = cx + std::max(cw * 0.75f, (colW - gap - static_cast<float>(cellChars) * cw) * 0.5f);
            const bool sel = isCursor && ch == chan_;
            const bool audible = !view.mix || view.mix->audible(ch);
            const ImVec4 chVec = p.channel[ch % kChannelCount];
            const int col = columnMap_[static_cast<std::size_t>(ch)];
            const std::size_t idx = col >= 0 ? static_cast<std::size_t>(*dr) * pat->channels.size() +
                                                   static_cast<std::size_t>(col)
                                             : 0;
            if (col < 0 || idx >= pat->cells.size()) { // kanal bez dekodera (lub brak w danych): n/a
                dl->AddText(ImVec2(tx, ry + dpi), sel ? col32(p.cursorText) : dimEmpty, kDots);
                if (isCursor)
                    dl->AddText(ImVec2(tx + cw * 4.0f, ry + dpi), sel ? col32(p.cursorText) : col32(p.textDim),
                                tr(Str::ScopeNa));
                continue;
            }
            const chipstate::Cell& cell = pat->cells[idx];
            if (!cellHasEvent(cell)) {
                const ImU32 ec = sel ? col32(p.cursorText) : dimEmpty;
                dl->AddText(ImVec2(tx, ry + dpi), ec, showFx ? "--- .. .. ..." : "--- .. ..");
                continue;
            }
            const CellText t = formatCell(cell);
            const float a_ = audible ? 1.0f : 0.4f;
            const ImU32 noteC = sel ? col32(p.cursorText)
                                    : (cell.note == chipstate::kNoteNone ? dimEmpty : col32(withAlpha(chVec, a_)));
            auto field = [&](float off, const char* s, bool present, const ImVec4& color) {
                dl->AddText(ImVec2(tx + cw * off, ry + dpi),
                            sel ? col32(p.cursorText) : (present ? col32(withAlpha(color, a_)) : dimEmpty), s);
            };
            dl->AddText(ImVec2(tx, ry + dpi), noteC, t.note);
            field(4.0f, t.inst, cell.instrument != chipstate::kValueNone, p.text);
            field(7.0f, t.vol, cell.volume != chipstate::kValueNone, p.textDim);
            if (showFx) field(10.0f, t.fx, cell.effect != 0 || cell.effectParam != 0, p.accent);
        }
        dl->PopClipRect();
    }
    // Pionowe separatory kolumn (w osi z ramkami oscyloskopow).
    for (int c = vis.first; c <= vis.last + 1 && c <= nch; ++c) {
        const float sx = colX(c) - gap * 0.5f;
        if (sx < viewL - 1.0f || sx > rightEdge + 1.0f) continue;
        dl->AddLine(ImVec2(sx, gridTop), ImVec2(sx, gridBottom + dpi), col32(p.border));
    }
    dl->PopClipRect();

    // Pasek przewijania poziomego (wspolny dla oscyloskopow i wzorca).
    if (scrollable) {
        const Thumb th = scrollThumb(colScroll_, content, viewW, viewW, 16.0f * dpi);
        const bool hoverBar = colDrag_ || ImGui::IsMouseHoveringRect(ImVec2(viewL, sbY0), ImVec2(rightEdge, sbY1));
        dl->AddRectFilled(ImVec2(viewL, sbY0), ImVec2(rightEdge, sbY1), col32(withAlpha(p.border, 0.5f)));
        dl->AddRectFilled(ImVec2(viewL + th.pos, sbY0), ImVec2(viewL + th.pos + th.len, sbY1),
                          col32(hoverBar ? p.accent : p.textDim));
    }
    kGrid_.reg(1, 0);
    kGrid_.end();
    fontGuard.pop();
    ImGui::End();
}

void PlayerScreen::drawChannelToolbar(NavInput& nav, const PlayerView& view, PlayerActions& actions, float x,
                                      float y, float w, float h, bool focused)
{
    const Palette& p = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const float ty = y + (h - lh) * 0.5f;
    const bool hasCh = view.mix && view.mix->channelCount() > 0;

    // Przycisk-ramka (kolumna `col` w wierszu 0 mapy fokusu). Zwraca: -1 = nie miesci sie (nic nie rysuje),
    // 0 = rysowany, 1 = klikniety myszka lub potwierdzony padem/klawiatura.
    auto button = [&](float& cx, float right, const std::string& label, bool enabled, const char* tip, int col) {
        const char* text = label.c_str();
        const ImVec2 ts = ImGui::CalcTextSize(text);
        const ImVec2 a(cx, y + dpi), b(cx + ts.x + 12.0f * dpi, y + h - dpi);
        if (b.x > right) return -1;
        const bool hover = enabled && ImGui::IsMouseHoveringRect(a, b);
        kGrid_.reg(0, col);
        const bool ring = ringAt(kGrid_, focused, 0, col);
        dl->AddRectFilled(a, b, col32(p.panelHeader));
        dl->AddRect(a, b, col32(hover ? p.focusBorder : p.border));
        dl->AddText(ImVec2(a.x + 6.0f * dpi, ty),
                    col32(!enabled ? withAlpha(p.textDim, 0.5f) : (hover ? p.accent : p.text)), text);
        if (ring) drawFocusRing(dl, a, b, dpi);
        if (hover && tip) ImGui::SetTooltip("%s", tip);
        cx = b.x + 6.0f * dpi;
        const bool act = enabled && activatedAt(kGrid_, focused, 0, col);
        return (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) || act ? 1 : 0;
    };

    // Prawa strona: dlugosc wiersza wzorca  [-] Row 1/60 s [+]  (krotszy wiersz = szybciej).
    const std::string rowLabel = std::string(tr(Str::RowSpeed)) + " " + rowTicksLabel(view.patternRowTicks);
    const float rw = ImGui::CalcTextSize(rowLabel.c_str()).x;
    const float btnW = ImGui::CalcTextSize("+").x + 12.0f * dpi;
    const float rowGroupW = btnW * 2.0f + rw + 18.0f * dpi;
    float right = x + w - 6.0f * dpi;
    float rx = right - rowGroupW;
    if (rx > x + lh * 8.0f) {
        const bool slowerOk = view.patternRowTicks < kRowTickPresets[kRowTickPresetCount - 1];
        const bool fasterOk = view.patternRowTicks > kRowTickPresets[0];
        if (button(rx, right, "-", slowerOk, tr(Str::RowSpeedTip), 4) == 1) {
            actions.setPatternRowTicks(stepRowTicks(view.patternRowTicks, -1));
            nav.setFocus(Panel::Tracker);
        }
        dl->AddText(ImVec2(rx + 2.0f * dpi, ty), col32(p.text), rowLabel.c_str());
        rx += rw + 10.0f * dpi;
        if (button(rx, right + 1.0f, "+", fasterOk, tr(Str::RowSpeedTip), 5) == 1) {
            actions.setPatternRowTicks(stepRowTicks(view.patternRowTicks, 1));
            nav.setFocus(Panel::Tracker);
        }
        right = x + w - 6.0f * dpi - rowGroupW - 8.0f * dpi;
    }

    float cx = x + 6.0f * dpi;
    // Wysokosc paska oscyloskopow (klik lub F4): maly -> duzy -> ukryty (w Piano Roll: wl. / wyl.).
    {
        const Str st = isPianoRollLayout(view)
                           ? (strip_ == ScopeStrip::Hidden ? Str::SetFilterOff : Str::SetFilterOn)
                           : (strip_ == ScopeStrip::Small ? Str::StripSmall
                              : strip_ == ScopeStrip::Large ? Str::StripLarge : Str::StripHidden);
        const std::string lbl = std::string(tr(Str::ViewScopes)) + ": " + tr(st);
        if (button(cx, right, lbl, true, tr(Str::ViewToggle), 0) == 1) {
            cycleStrip(view, actions);
            nav.setFocus(Panel::Tracker);
        }
    }

    // Ogolne wylaczniki.
    struct Btn { Str label; bool enabled; int id; };
    const Btn btns[] = {
        {Str::BtnUnmuteAll, hasCh && view.mix->anyMuted(), 0},
        {Str::BtnClearSolo, hasCh && view.mix->anySolo(), 1},
        {Str::BtnMuteAll, hasCh, 2},
    };
    for (const Btn& bt : btns) {
        const int r = button(cx, right, tr(bt.label), bt.enabled, nullptr, 1 + bt.id);
        if (r < 0) break;
        if (r == 1) {
            nav.setFocus(Panel::Tracker);
            if (bt.id == 0) actions.unmuteAllChannels();
            else if (bt.id == 1) actions.clearSolo();
            else actions.muteAllChannels();
        }
    }
}

namespace {

void drawHorizVuBar(ImDrawList* dl, ImVec2 a, ImVec2 b, const VuMeter& m, float dpi)
{
    const Palette& p = palette();
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 4.0f || h < 2.0f) return;
    const float segPitch = std::max(3.0f, 5.0f * dpi);
    const int segs = std::clamp(static_cast<int>(w / segPitch), 8, 64);
    const float gap = std::max(1.0f, dpi);
    const float sw = (w - gap * static_cast<float>(segs - 1)) / static_cast<float>(segs);
    const int lit = VuMeter::litSegments(m.level, segs);
    const int pk = VuMeter::litSegments(m.peak, segs);
    auto segColor = [&](int idx) -> ImU32 {
        const float frac = static_cast<float>(idx + 1) / static_cast<float>(segs);
        if (frac > 0.85f) return col32(p.vuHigh);
        if (frac > 0.65f) return col32(p.vuMid);
        return col32(p.vuLow);
    };
    for (int i = 0; i < segs; ++i) {
        const float sx = a.x + static_cast<float>(i) * (sw + gap);
        const bool on = i < lit || (pk > 0 && i == pk - 1);
        dl->AddRectFilled(ImVec2(sx, a.y), ImVec2(sx + sw, b.y), on ? segColor(i) : col32(p.vuOff));
    }
}

} // namespace

void PlayerScreen::drawScope(const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h)
{
    if (view.settings)
        masterScopeMode_ = static_cast<MasterScopeMode>(view.settings->ui.masterScopeView);
    const Palette& p = palette();
    if (!beginPanel("##scope", x, y, w, h)) { ImGui::End(); return; }
    const bool compactScope = isCompactLayout(view) || isPianoRollLayout(view);
    const float scopeFontScale = effectivePanelFontScale(panelFontTracker(view), compactScope);
    ScopedFontScale fontGuard(std::fabs(scopeFontScale - 1.0f) > 0.005f, scopeFontScale);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float bar = drawFrame(dl, tr(Str::PanelScope), false);
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);

    // Przelacznik trybu dolnego oscyloskopu w pasku tytulu (prawa strona): Oscyloskop | VU | Widmo | EQ LED | Sygnal.
    {
        struct ModeBtn { MasterScopeMode mode; Str str; };
        constexpr ModeBtn kModes[] = {
            {MasterScopeMode::Oscilloscope, Str::ScopeModeOsc},
            {MasterScopeMode::VuMeter, Str::ScopeModeVu},
            {MasterScopeMode::Spectrum, Str::ScopeModeSpectrum},
            {MasterScopeMode::RainbowEq, Str::ScopeModeRainbowEq},
            {MasterScopeMode::SignalAnalyzer, Str::ScopeModeSignal},
        };
        constexpr int kModeCount = static_cast<int>(sizeof(kModes) / sizeof(kModes[0]));
        const float pad = 5.0f * dpi;
        const float btnGap = 3.0f * dpi;
        float totalW = 0.0f;
        float widths[kModeCount] = {};
        for (int i = 0; i < kModeCount; ++i) {
            widths[i] = ImGui::CalcTextSize(tr(kModes[i].str)).x + 2.0f * pad;
            totalW += widths[i] + (i > 0 ? btnGap : 0.0f);
        }
        const float titleW = ImGui::CalcTextSize(tr(Str::PanelScope)).x + 14.0f * dpi;
        if (titleW + totalW < w) {
            float bx = wp.x + w - totalW - 4.0f * dpi;
            for (int i = 0; i < kModeCount; ++i) {
                const ImVec2 a(bx, wp.y + dpi), b(bx + widths[i], wp.y + bar - dpi);
                const bool active = masterScopeMode_ == kModes[i].mode;
                const bool hover = ImGui::IsMouseHoveringRect(a, b);
                dl->AddRectFilled(a, b, col32(active ? withAlpha(p.accent, 0.25f) : (hover ? p.gridBeat : p.panel)));
                dl->AddRect(a, b, col32(active ? p.accent : (hover ? p.focusBorder : p.border)));
                dl->AddText(ImVec2(a.x + pad, wp.y + 2.0f * dpi),
                            col32(active ? p.accent : (hover ? p.text : p.textDim)), tr(kModes[i].str));
                if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    masterScopeMode_ = kModes[i].mode;
                    if (view.settings) {
                        settings::Settings s = *view.settings;
                        s.ui.masterScopeView = static_cast<settings::MasterScopeView>(masterScopeMode_);
                        actions.applySettings(s);
                    }
                }
                bx += widths[i] + btnGap;
            }
        }
    }

    // Dane: okno zaczynajace sie od pozycji slyszanej (nie renderowanej) i triggera na zerze.
    // Bloki z innej epoki niz transport (po seeku/stopie) nie sa rysowane.
    const ScopeBuffer* sb = view.scope;
    bool have = false;
    if (sb && sb->epoch() == view.transport.epoch && view.transport.state != TransportState::Idle &&
        view.transport.state != TransportState::Failed)
        have = sb->extract(view.transport.audibleFrame, kScopeFrames, scopeL_, scopeR_);

    const float ax = wp.x + 4.0f * dpi, ay = wp.y + bar + 4.0f * dpi;
    const float fullW = w - 8.0f * dpi, ah = h - bar - 8.0f * dpi;
    if (fullW < 12.0f || ah < 8.0f) { fontGuard.pop(); ImGui::End(); return; }

    if (masterScopeMode_ == MasterScopeMode::Oscilloscope) {
        const float vuBarW = 9.0f * dpi;
        const float vuRegion = 2.0f * vuBarW + 14.0f * dpi; // dwa slupki master L/R po prawej
        const float aw = fullW - vuRegion;
        if (aw < 8.0f) { fontGuard.pop(); ImGui::End(); return; }
        const float cy = ay + ah * 0.5f;

        for (int i = 1; i < 8; ++i) {
            const float gx = ax + aw * i / 8.0f;
            dl->AddLine(ImVec2(gx, ay), ImVec2(gx, ay + ah), col32(p.scopeGrid));
        }
        for (int i = 0; i <= 4; ++i) {
            const float gy = ay + ah * i / 4.0f;
            dl->AddLine(ImVec2(ax, gy), ImVec2(ax + aw, gy), col32(p.scopeGrid));
        }

        static std::vector<ImVec2> pts;
        const int n = std::clamp(static_cast<int>(aw / (2.0f * dpi)), 64, 1024);
        pts.resize(static_cast<std::size_t>(n));
        dl->PushClipRect(ImVec2(ax, ay), ImVec2(ax + aw, ay + ah), true);
        for (int pass = 0; pass < 2; ++pass) {
            const std::vector<float>& src = pass == 0 ? scopeR_ : scopeL_; // L na wierzchu
            for (int i = 0; i < n; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(n - 1);
                float v = 0.0f;
                if (have) v = std::clamp(src[static_cast<std::size_t>(u * static_cast<float>(kScopeFrames - 1))], -1.0f, 1.0f);
                pts[static_cast<std::size_t>(i)] = ImVec2(ax + aw * u, cy - v * ah * 0.5f * 0.95f);
            }
            dl->AddPolyline(pts.data(), n, col32(pass == 0 ? p.scopeLineR : p.scopeLine), ImDrawFlags_None, 1.5f * dpi);
        }
        dl->PopClipRect();

        // Master VU (L/R), jak ProTracker: pionowe segmenty + litery pod slupkami.
        {
            const float vx = ax + aw + 8.0f * dpi;
            const float vy1 = ay + ah - lh;
            const ImVec2 la(vx, ay), lb(vx + vuBarW, vy1), ra(vx + vuBarW + 4.0f * dpi, ay), rb(vx + 2.0f * vuBarW + 4.0f * dpi, vy1);
            drawVuBar(dl, la, lb, vu_.masterL(), false);
            drawVuBar(dl, ra, rb, vu_.masterR(), false);
            dl->AddText(ImVec2(la.x + (vuBarW - ImGui::CalcTextSize("L").x) * 0.5f, vy1 + dpi), col32(p.scopeLine), "L");
            dl->AddText(ImVec2(ra.x + (vuBarW - ImGui::CalcTextSize("R").x) * 0.5f, vy1 + dpi), col32(p.scopeLineR), "R");
        }
    } else if (masterScopeMode_ == MasterScopeMode::VuMeter) {
        // Duze poziome wskazniki VU L/R ze skala dB i odczytem szczytu.
        const float lblW = ImGui::CalcTextSize("L").x + 8.0f * dpi;
        const float dbW = ImGui::CalcTextSize("-48.0 dB").x + 14.0f * dpi;
        const float barX0 = ax + lblW;
        const float barX1 = ax + fullW - dbW;
        const float scaleH = lh + 2.0f * dpi;
        const float barsH = std::max(8.0f, ah - scaleH - 4.0f * dpi);
        const float gapY = 4.0f * dpi;
        const float eachH = std::max(4.0f, (barsH - gapY) * 0.5f);

        auto formatDb = [](float level, char out[16]) {
            if (level <= 0.0005f) std::snprintf(out, 16, "-inf dB");
            else {
                const float db = (level - 1.0f) * kVuFloorDb;
                std::snprintf(out, 16, "%+5.1f dB", db);
            }
        };

        const VuMeter& ml = vu_.masterL();
        const VuMeter& mr = vu_.masterR();
        const float yL = ay;
        const float yR = ay + eachH + gapY;
        dl->AddText(ImVec2(ax + 2.0f * dpi, yL + (eachH - lh) * 0.5f), col32(p.scopeLine), "L");
        dl->AddText(ImVec2(ax + 2.0f * dpi, yR + (eachH - lh) * 0.5f), col32(p.scopeLineR), "R");
        if (barX1 > barX0 + 16.0f) {
            drawHorizVuBar(dl, ImVec2(barX0, yL), ImVec2(barX1, yL + eachH), ml, dpi);
            drawHorizVuBar(dl, ImVec2(barX0, yR), ImVec2(barX1, yR + eachH), mr, dpi);
            // Skala dB pod slupkami.
            const float sy = yR + eachH + 3.0f * dpi;
            constexpr float kTicks[] = {-48.0f, -36.0f, -24.0f, -18.0f, -12.0f, -6.0f, -3.0f, 0.0f};
            for (float db : kTicks) {
                const float u = std::clamp((db + kVuFloorDb) / kVuFloorDb, 0.0f, 1.0f);
                const float tx = barX0 + (barX1 - barX0) * u;
                dl->AddLine(ImVec2(tx, ay), ImVec2(tx, yR + eachH), col32(withAlpha(p.scopeGrid, 0.5f)));
                char tb[12];
                std::snprintf(tb, sizeof tb, "%.0f", db);
                const float tw = ImGui::CalcTextSize(tb).x;
                const float lx = std::clamp(tx - tw * 0.5f, barX0, barX1 - tw);
                dl->AddText(ImVec2(lx, sy), col32(p.textDim), tb);
            }
        }
        char dbL[16], dbR[16];
        formatDb(ml.peak, dbL);
        formatDb(mr.peak, dbR);
        dl->AddText(ImVec2(barX1 + 6.0f * dpi, yL + (eachH - lh) * 0.5f), col32(p.text), dbL);
        dl->AddText(ImVec2(barX1 + 6.0f * dpi, yR + (eachH - lh) * 0.5f), col32(p.text), dbR);
    } else if (masterScopeMode_ == MasterScopeMode::Spectrum) {
        // Analizator widma: 512-punktowe FFT z oknem Hanna -> 32 pasma logarytmiczne.
        updateSpectrumBands(have && view.transport.state == TransportState::Playing, scopeL_, scopeR_,
                            view.sampleRate, dt, kSpectrumBands, specLevel_, specPeak_, specPeakAge_);

        const float axisH = lh + 1.0f * dpi;
        const float plotH = std::max(6.0f, ah - axisH);
        const float plotBottom = ay + plotH;
        for (int i = 0; i <= 4; ++i) {
            const float gy = ay + plotH * static_cast<float>(i) / 4.0f;
            dl->AddLine(ImVec2(ax, gy), ImVec2(ax + fullW, gy), col32(p.scopeGrid));
        }
        const float gapX = std::max(1.0f, 2.0f * dpi);
        const float bw = (fullW - gapX * static_cast<float>(kSpectrumBands - 1)) / static_cast<float>(kSpectrumBands);
        for (int b = 0; b < kSpectrumBands; ++b) {
            const float bx = ax + static_cast<float>(b) * (bw + gapX);
            const float bh = specLevel_[b] * plotH;
            if (bh > 0.5f) {
                const ImVec4 c = specLevel_[b] > 0.82f ? p.vuHigh : (specLevel_[b] > 0.55f ? p.vuMid : p.vuLow);
                dl->AddRectFilled(ImVec2(bx, plotBottom - bh), ImVec2(bx + bw, plotBottom), col32(c));
            }
            if (specPeak_[b] > 0.01f) {
                const float py = plotBottom - specPeak_[b] * plotH;
                dl->AddRectFilled(ImVec2(bx, py - 2.0f * dpi), ImVec2(bx + bw, py), col32(p.accent));
            }
        }
        // Etykiety czestotliwosci na osi X.
        const float sr = view.sampleRate > 0 ? static_cast<float>(view.sampleRate) : 44100.0f;
        const float fMin = 45.0f, fMax = std::min(18000.0f, sr * 0.48f);
        struct FreqLbl { float hz; const char* txt; };
        constexpr FreqLbl kLbls[] = {{100.0f, "100 Hz"}, {1000.0f, "1 kHz"}, {10000.0f, "10 kHz"}};
        for (const FreqLbl& fl : kLbls) {
            if (fl.hz < fMin || fl.hz > fMax) continue;
            const float u = std::log(fl.hz / fMin) / std::log(fMax / fMin);
            const float tw = ImGui::CalcTextSize(fl.txt).x;
            const float lx = std::clamp(ax + fullW * u - tw * 0.5f, ax, ax + fullW - tw);
            dl->AddText(ImVec2(lx, plotBottom + dpi), col32(p.textDim), fl.txt);
        }
    } else if (masterScopeMode_ == MasterScopeMode::RainbowEq) {
        // Segmentowy teczowy EQ LED (styl RetroBeat): 32 pasma FFT, zaokraglone segmenty, gradient fiolet->zielen.
        updateSpectrumBands(have && view.transport.state == TransportState::Playing, scopeL_, scopeR_,
                            view.sampleRate, dt, kSpectrumBands, specLevel_, specPeak_, specPeakAge_);

        const float padY = 2.0f * dpi;
        const float plotY0 = ay + padY;
        const float plotH = std::max(8.0f, ah - 2.0f * padY);
        const float plotBottom = plotY0 + plotH;

        const float gapX = std::max(2.0f, 3.0f * dpi);
        const float gapY = std::max(2.0f, 2.5f * dpi);
        const int segCount = std::clamp(static_cast<int>(plotH / (8.0f * dpi)), 6, 14);
        const float segH = std::max(2.0f, (plotH - gapY * static_cast<float>(segCount - 1)) / static_cast<float>(segCount));
        const float bw = std::max(2.0f, (fullW - gapX * static_cast<float>(kSpectrumBands - 1)) / static_cast<float>(kSpectrumBands));
        const float round = std::min(segH * 0.42f, bw * 0.35f);

        for (int b = 0; b < kSpectrumBands; ++b) {
            const float bx = ax + static_cast<float>(b) * (bw + gapX);
            const float t = static_cast<float>(b) / static_cast<float>(std::max(1, kSpectrumBands - 1));
            const ImVec4 bandCol = rainbowEqColor(t);
            const int lit = static_cast<int>(std::ceil(specLevel_[b] * static_cast<float>(segCount) - 0.05f));
            const int peakSeg = (specPeak_[b] > 0.03f)
                                    ? std::clamp(static_cast<int>(std::ceil(specPeak_[b] * static_cast<float>(segCount))) - 1,
                                                 0, segCount - 1)
                                    : -1;

            for (int s = 0; s < segCount; ++s) {
                const float sy1 = plotBottom - static_cast<float>(s) * (segH + gapY);
                const float sy0 = sy1 - segH;
                if (s < lit) {
                    // Gorne segmenty lekko rozjasnione dla efektu swiecenia LED.
                    const float topBoost = 0.08f * (static_cast<float>(s) / static_cast<float>(std::max(1, segCount - 1)));
                    const ImVec4 c(std::min(1.0f, bandCol.x + topBoost),
                                   std::min(1.0f, bandCol.y + topBoost),
                                   std::min(1.0f, bandCol.z + topBoost), 0.96f);
                    dl->AddRectFilled(ImVec2(bx, sy0), ImVec2(bx + bw, sy1), col32(c), round);
                } else if (s == peakSeg) {
                    const ImVec4 pk(std::min(1.0f, bandCol.x + 0.25f),
                                    std::min(1.0f, bandCol.y + 0.25f),
                                    std::min(1.0f, bandCol.z + 0.25f), 0.92f);
                    dl->AddRectFilled(ImVec2(bx, sy0), ImVec2(bx + bw, sy1), col32(pk), round);
                } else {
                    dl->AddRectFilled(ImVec2(bx, sy0), ImVec2(bx + bw, sy1), col32(withAlpha(bandCol, 0.06f)), round);
                }
            }
        }
    } else {
        // Analizator sygnalu: wektoroskop stereo (Lissajous M/S) po lewej + korelacja fazy i metryki po prawej.
        const float vecSize = std::min(ah, fullW * 0.38f);
        drawVectorscope(dl, ImVec2(ax, ay), ImVec2(ax + vecSize, ay + ah), have, scopeL_, scopeR_, dpi);

        double sumLL = 0.0, sumRR = 0.0, sumLR = 0.0;
        float peakL = 0.0f, peakR = 0.0f;
        if (have) {
            for (std::size_t i = 0; i < kScopeFrames; ++i) {
                const float l = scopeL_[i], r = scopeR_[i];
                sumLL += static_cast<double>(l) * l;
                sumRR += static_cast<double>(r) * r;
                sumLR += static_cast<double>(l) * r;
                peakL = std::max(peakL, std::fabs(l));
                peakR = std::max(peakR, std::fabs(r));
            }
        }
        const float rmsL = have ? static_cast<float>(std::sqrt(sumLL / static_cast<double>(kScopeFrames))) : 0.0f;
        const float rmsR = have ? static_cast<float>(std::sqrt(sumRR / static_cast<double>(kScopeFrames))) : 0.0f;
        const double denom = std::sqrt(sumLL * sumRR);
        const float corr = (have && denom > 1e-12) ? static_cast<float>(std::clamp(sumLR / denom, -1.0, 1.0)) : 0.0f;

        const float mx0 = ax + vecSize + 10.0f * dpi;
        const float mw = ax + fullW - mx0;
        if (mw > lh * 8.0f) {
            auto toDbStr = [](float v, char buf[16]) {
                if (v < 1e-5f) std::snprintf(buf, 16, "-inf");
                else std::snprintf(buf, 16, "%+.1f dB", 20.0f * std::log10(v));
            };
            // Pasek korelacji fazy (-1 .. 0 .. +1).
            const float corrBarH = std::max(8.0f * dpi, lh * 0.7f);
            char cbuf[32];
            std::snprintf(cbuf, sizeof cbuf, "Phase: %+.2f", corr);
            dl->AddText(ImVec2(mx0, ay), col32(p.textDim), cbuf);
            const float cby = ay + lh + 2.0f * dpi;
            const ImVec2 ca(mx0, cby), cb(mx0 + mw, cby + corrBarH);
            dl->AddRectFilled(ca, cb, col32(p.vuOff));
            const float midX = mx0 + mw * 0.5f;
            const float valX = mx0 + mw * (0.5f + 0.5f * corr);
            const ImU32 corrCol = corr < -0.2f ? col32(p.vuHigh) : (corr < 0.2f ? col32(p.vuMid) : col32(p.vuLow));
            dl->AddRectFilled(ImVec2(std::min(midX, valX), cby), ImVec2(std::max(midX, valX), cby + corrBarH), corrCol);
            dl->AddLine(ImVec2(midX, cby - dpi), ImVec2(midX, cby + corrBarH + dpi), col32(p.text));
            dl->AddRect(ca, cb, col32(p.border));

            // Metryki RMS / Peak / Crest.
            const float ty = cby + corrBarH + 5.0f * dpi;
            char rl[16], rr[16], pl[16], pr[16];
            toDbStr(rmsL, rl);
            toDbStr(rmsR, rr);
            toDbStr(peakL, pl);
            toDbStr(peakR, pr);
            char line1[96], line2[96];
            std::snprintf(line1, sizeof line1, "RMS   L: %s   R: %s", rl, rr);
            std::snprintf(line2, sizeof line2, "Peak  L: %s   R: %s", pl, pr);
            clippedText(dl, mx0, mx0 + mw, ty, col32(p.text), line1);
            if (ty + lh + 2.0f * dpi < ay + ah)
                clippedText(dl, mx0, mx0 + mw, ty + lh + 2.0f * dpi, col32(p.textDim), line2);
        }
    }
    fontGuard.pop();
    ImGui::End();
}

void PlayerScreen::drawStatus(const PlayerView& view, PlayerActions& actions, float x, float y, float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##status", x, y, w, h)) { ImGui::End(); return; }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRect(wp, ImVec2(wp.x + w, wp.y + h), col32(p.border));
    const float ty = wp.y + (h - lh) * 0.5f;
    const float x0 = wp.x + 6.0f * dpi, x1 = wp.x + w - 6.0f * dpi;

    std::string text;
    ImVec4 color = p.textDim;
    if (view.error) {
        const Error& e = *view.error;
        text = std::string(tr(Str::ErrorPrefix)) + " [" + errorCodeName(e.code) + "]: " + trError(e.code);
        if (!view.errorFile.empty()) text += "  " + view.errorFile;
        if (!e.message.empty()) text += "  | " + e.message;
        if (e.byteOffset != kNoOffset) {
            char ob[32];
            std::snprintf(ob, sizeof ob, " @0x%llX", static_cast<unsigned long long>(e.byteOffset));
            text += ob;
        }
        color = p.error;
    } else if (!view.audioError.empty()) {
        text = std::string(tr(Str::ErrorPrefix)) + ": " + tr(Str::AudioUnavailable) + " (" +
               tr(Str::AudioSilentFallback) + ")  | " + view.audioError;
        color = p.error;
    } else if (view.zip.extracting) {
        char zb[256];
        std::snprintf(zb, sizeof zb, tr(Str::ZipExtracting), view.zip.archiveName.c_str());
        text = zb;
        color = p.accent;
    } else if (view.notice) {
        text = view.notice->text;
        color = view.notice->error ? p.error : p.notice;
    } else if (view.loading) {
        text = std::string(tr(Str::Loading)) + " " + view.loadingName + "...";
        color = p.text;
    } else if (view.track && !view.track->warnings.empty()) {
        std::vector<WarningCode> seen;
        text = tr(Str::WarningPrefix);
        text += ": ";
        for (const Warning& wn : view.track->warnings) {
            if (std::find(seen.begin(), seen.end(), wn.code) != seen.end()) continue;
            if (!seen.empty()) text += "; ";
            seen.push_back(wn.code);
            text += trWarning(wn.code);
        }
        color = p.notice;
    }
    text = sanitizeForDisplay(text);
    clippedText(dl, x0, x1, ty, col32(color), text.c_str());
    if (!text.empty() && (view.error || !view.audioError.empty() || view.notice) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered()) {
        if (view.error || !view.audioError.empty()) actions.dismissError();
        else actions.dismissNotice();
    }
    ImGui::End();
}

void PlayerScreen::drawDiagnostics(const PlayerView& view, const FrameInfo& info, float x, float y, float w)
{
    const Palette& p = palette();
    const float lh = ImGui::GetTextLineHeight();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    static const char* const kStates[] = {"Idle", "Loading", "Stopped", "Playing", "Paused", "Ended", "Failed"};
    const engine::TransportSnapshot& t = view.transport;

    char l[8][160];
    int n = 0;
    auto line = [&](const char* fmt, auto... args) { std::snprintf(l[n++], sizeof l[0], fmt, args...); };
    if (info.idle) line("%s %.1f [%s]", tr(Str::Fps), info.fps, tr(Str::Idle));
    else line("%s %.0f", tr(Str::Fps), info.fps);
    line("state %s  epoch %llu  loop %u%s", kStates[std::min<std::size_t>(static_cast<std::size_t>(t.state), 6)],
         static_cast<unsigned long long>(t.epoch), t.loopIndex, t.fadeActive ? "  fade" : "");
    line("audible %llu  rendered %llu  total %llu", static_cast<unsigned long long>(t.audibleFrame),
         static_cast<unsigned long long>(t.renderedFrame), static_cast<unsigned long long>(t.totalFrames));
    line("audio %s %u Hz  buf %.1f ms", view.audio.backend.c_str(), view.audio.sampleRate, view.audio.bufferMs);
    line("%s", view.audio.device.c_str());
    line("ring %lld frames (%.0f ms)  underruns pcm %u / engine %u",
         static_cast<long long>(view.audio.queuedFrames),
         view.audio.sampleRate ? 1000.0 * static_cast<double>(view.audio.queuedFrames) / view.audio.sampleRate : 0.0,
         view.audio.underruns, t.underruns);
    if (view.scope) line("scope %llu..%llu  epoch %llu", static_cast<unsigned long long>(view.scope->beginFrame()),
                         static_cast<unsigned long long>(view.scope->endFrame()),
                         static_cast<unsigned long long>(view.scope->epoch()));

    const float h = (lh + 2.0f * dpi) * (n + 1) + 6.0f * dpi;
    // Nakladka na liscie "foreground": zawsze na wierzchu, bez okna ImGui (kolejnosc okien jest
    // nieistotna).
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 a(x, y), b(x + w, y + h);
    const float bar = lh + 4.0f * dpi;
    dl->AddRectFilled(a, b, col32(withAlpha(p.panel, 0.94f)));
    dl->AddRectFilled(a, ImVec2(b.x, a.y + bar), col32(p.focusHeader));
    dl->AddText(ImVec2(a.x + 6.0f * dpi, a.y + 2.0f * dpi), col32(p.text), tr(Str::Diagnostics));
    dl->AddRect(a, b, col32(p.focusBorder));
    float ry = a.y + bar + 3.0f * dpi;
    for (int i = 0; i < n; ++i) {
        clippedText(dl, a.x + 6.0f * dpi, b.x - 4.0f * dpi, ry, col32(p.text), l[i]);
        ry += lh + 2.0f * dpi;
    }
}

} // namespace vgmplay::ui
