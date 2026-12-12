// Widok Piano Roll (styl RetroBeat): kolorowe karty kanalow po lewej, poziome tory nut z biala
// linia playheadu (przeszlosc przygaszona po lewej, przyszlosc po prawej) oraz automatyczny
// podzial glownego okna na 2 polowy dla utworow wielokanalowych.
#include "vgmplay_ui/player_screen.h"

#include "screen_util.h"
#include "vgmplay_ui/channel_mix.h"
#include "vgmplay_ui/channel_widgets.h"
#include "vgmplay_ui/layout_config.h"
#include "vgmplay_ui/pattern_view.h"
#include "vgmplay_ui/strings.h"
#include "vgmplay_ui/theme.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace vgmplay::ui {
namespace {

using namespace detail;

constexpr std::size_t kChannelScopeFrames = 768;

constexpr ImVec4 rgb(unsigned hex, float a = 1.0f)
{
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f,
                  (hex & 0xFF) / 255.0f, a);
}

ImVec4 mixColor(const ImVec4& a, const ImVec4& b, float t)
{
    const float u = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u,
                  a.z + (b.z - a.z) * u, a.w + (b.w - a.w) * u);
}

// Paleta kolorow kart i torow inspirowana motywem RetroBeat (8 wyraznych kolorow cyklicznych).
const ImVec4& laneColor(int ch)
{
    static constexpr ImVec4 kColors[] = {
        rgb(0x5CC25A), // Pulse 1 - swieza zielen
        rgb(0xC94A4A), // Pulse 2 - ciepla czerwien
        rgb(0xD6B242), // Triangle - zloty / ochra
        rgb(0x4B6CE6), // Noise - niebieski
        rgb(0xC87A42), // DPCM - miedziany / brazowy
        rgb(0x9B5DE5), // fiolet
        rgb(0x2EC4B6), // turkus
        rgb(0xE85D9E), // roz / magenta
    };
    const int n = static_cast<int>(sizeof(kColors) / sizeof(kColors[0]));
    return kColors[(ch % n + n) % n];
}

std::string toLowerAscii(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool containsAny(std::string_view hay, std::initializer_list<const char*> needles)
{
    for (const char* n : needles) {
        if (hay.find(n) != std::string_view::npos) return true;
    }
    return false;
}

bool isPercussiveChannel(std::string_view chanName)
{
    const std::string low = toLowerAscii(chanName);
    return containsAny(low, {"noise", "dpcm", "dmc", "rhythm", "drum", "perc", "snare", "hat", "cym", "tom", "bd", "sd"});
}

std::string channelSubtitle(std::string_view chanName, const DeviceDesc& dev)
{
    const std::string low = toLowerAscii(chanName);
    if (containsAny(low, {"pulse", "square", "sq", "psg", "ssg", "tone"})) return "square wave";
    if (containsAny(low, {"tri"})) return "bass";
    if (containsAny(low, {"noise"})) return "hi-hat / snare";
    if (containsAny(low, {"dpcm", "dmc", "rhythm", "drum", "perc"})) return "drum samples";
    if (containsAny(low, {"adpcm", "pcm", "dac", "sample"})) return "pcm samples";
    if (containsAny(low, {"fm", "opm", "opn", "opl"})) return "fm synth";
    if (containsAny(low, {"wave", "scc", "fds", "n163", "wt"})) return "wavetable";
    if (containsAny(low, {"sid", "voice"})) return "synth voice";
    return dev.name.empty() ? std::string(chipTypeName(dev.type)) : dev.name;
}

struct NoteSpan {
    std::int16_t note = 0;
    std::int64_t startRow = 0;
    std::int64_t endRow = 0;
    std::uint8_t vol = 0x40;
};

// Zbiera ciagle odcinki nut z wzorca w przedziale [firstVirt, lastVirt] wraz z podtrzymaniem sprzed okna.
void collectNoteSpans(const chipstate::Pattern& pat, const PatternTiming& timing, int patCol,
                      std::int64_t firstVirt, std::int64_t lastVirt,
                      std::vector<NoteSpan>& out)
{
    out.clear();
    if (patCol < 0 || pat.rowCount == 0 || static_cast<std::size_t>(patCol) >= pat.channels.size()) return;

    // Cofniecie przed lewa krawedz okna, aby wychwycic dluga nute trwajaca juz przy wejsciu w okno.
    const std::int64_t lookback = 128;
    const std::int64_t scanStart = firstVirt - lookback;

    std::int16_t activeNote = chipstate::kNoteNone;
    std::int64_t activeStart = scanStart;
    std::uint8_t activeVol = 0x40;

    auto flushSpan = [&](std::int64_t endRow) {
        if (activeNote >= 0 && endRow > activeStart && endRow > firstVirt && activeStart < lastVirt) {
            out.push_back(NoteSpan{activeNote, std::max(activeStart, firstVirt), std::min(endRow, lastVirt), activeVol});
        }
        activeNote = chipstate::kNoteNone;
    };

    for (std::int64_t v = scanStart; v <= lastVirt; ++v) {
        const auto dr = displayRow(v, timing);
        if (!dr) {
            flushSpan(v);
            continue;
        }
        const chipstate::Cell& cell = pat.at(*dr, static_cast<std::size_t>(patCol));
        if (cell.note == chipstate::kNoteOff) {
            flushSpan(v);
        } else if (cell.note >= 0) {
            flushSpan(v);
            if (cell.volume == 0) {
                activeNote = chipstate::kNoteNone;
            } else {
                activeNote = cell.note;
                activeStart = v;
                activeVol = (cell.volume != chipstate::kValueNone) ? cell.volume : 0x40;
            }
        } else if (cell.volume == 0) {
            flushSpan(v);
        } else if (cell.volume != chipstate::kValueNone && activeNote >= 0) {
            activeVol = cell.volume;
        }
    }
    flushSpan(lastVirt + 1);
}

} // namespace

void PlayerScreen::drawPianoRoll(NavInput& nav, const PlayerView& view, PlayerActions& actions,
                                 float x, float y, float w, float h)
{
    const Palette& p = palette();
    if (!beginPanel("##tracker", x, y, w, h)) { ImGui::End(); return; }
    struct PianoFontGuard {
        bool pushed = false;
        explicit PianoFontGuard(float scale)
        {
            if (std::fabs(scale - 1.0f) > 0.005f) {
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
        ~PianoFontGuard() { pop(); }
    };
    const float rawScale = panelFontTracker(view);
    const float trkScale = (rawScale > 0.01f) ? std::clamp(rawScale, 0.5f, 1.5f) : CompactLayoutConfig::FONT_SCALE;
    PianoFontGuard fontGuard(trkScale);
    if (clickedInside()) nav.setFocus(Panel::Tracker);
    kGrid_.begin();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool focused = nav.focus() == Panel::Tracker;
    const ImGuiIO& io = ImGui::GetIO();

    const int nch = view.hasTrack() ? static_cast<int>(view.info->layout.channels.size()) : 0;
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

    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 wp = ImGui::GetWindowPos();

    char title[128];
    int len = std::snprintf(title, sizeof title, "%s  %d ch", tr(Str::PanelPianoRoll), nch);
    if (pat && len > 0 && len < static_cast<int>(sizeof title)) {
        std::snprintf(title + len, sizeof title - static_cast<std::size_t>(len), "  %llX/%llX",
                      static_cast<unsigned long long>(cur),
                      static_cast<unsigned long long>(pat->rowCount ? pat->rowCount - 1 : 0));
    }
    trackerW_ = w;
    const float titleBar = drawFrame(dl, title, focused);
    if (focused) {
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

    // Wyliczenie stalego zakresu wysokosci nut (min/max) z calego utworu raz po zaladowaniu wzorca,
    // zeby paski nut plynely wylacznie poziomo (bez skakania gora-dol przy zmianie widocznego okna).
    if (pat != pianoRangePat_) {
        pianoRangePat_ = pat;
        pianoRanges_.clear();
        if (pat && !pat->channels.empty()) {
            const std::size_t cols = pat->channels.size();
            std::vector<std::int16_t> lo(cols, 127), hi(cols, 0);
            for (std::uint64_t r = 0; r < pat->rowCount; ++r) {
                const std::size_t base = static_cast<std::size_t>(r) * cols;
                for (std::size_t c = 0; c < cols; ++c) {
                    const std::int16_t n = pat->cells[base + c].note;
                    if (n >= 0 && n <= 127) {
                        if (n < lo[c]) lo[c] = n;
                        if (n > hi[c]) hi[c] = n;
                    }
                }
            }
            pianoRanges_.resize(cols);
            for (std::size_t c = 0; c < cols; ++c) {
                std::int16_t minN = lo[c], maxN = hi[c];
                if (minN > maxN) { minN = 48; maxN = 72; }
                if (maxN - minN < 18) {
                    const int mid = (minN + maxN) / 2;
                    minN = static_cast<std::int16_t>(std::max(0, mid - 9));
                    maxN = static_cast<std::int16_t>(std::min(127, minN + 18));
                }
                pianoRanges_[c] = {minN, maxN};
            }
        }
    }

    const float pad = 6.0f * dpi;
    const float areaX = wp.x + pad;
    const float areaY = wp.y + bar + pad * 0.5f;
    const float rawAreaW = std::max(1.0f, w - 2.0f * pad);
    const float areaH = std::max(1.0f, h - bar - pad * 1.5f);

    PianoRollGrid grid = computePianoRollGrid(nch, rawAreaW, areaH, dpi);
    const float sbW = grid.scrollable ? 6.0f * dpi : 0.0f;
    if (grid.scrollable) {
        grid = computePianoRollGrid(nch, std::max(1.0f, rawAreaW - sbW - 4.0f * dpi), areaH, dpi);
    }

    // Przewijanie pionowe, gdy nawet przy podziale na 2 polowy utwor ma bardzo duzo kanalow (np. 24-32 ch).
    const float maxScroll = std::max(0.0f, grid.totalContentH - areaH);
    if (grid.scrollable && ImGui::IsMouseHoveringRect(ImVec2(areaX, areaY), ImVec2(areaX + rawAreaW, areaY + areaH)) &&
        io.MouseWheel != 0.0f) {
        pianoScrollPx_ -= io.MouseWheel * (grid.laneH + grid.rowGap) * 1.5f;
    }
    pianoScrollPx_ = std::clamp(pianoScrollPx_, 0.0f, maxScroll);

    // Utrzymanie wybranego kanalu w widoku podczas nawigacji klawiatura/padem.
    if (grid.scrollable && chan_ != lastRevealChan_) {
        lastRevealChan_ = chan_;
        const int rowIdx = (grid.columns == 2 && chan_ >= grid.leftCount) ? (chan_ - grid.leftCount) : chan_;
        const float chTop = static_cast<float>(rowIdx) * (grid.laneH + grid.rowGap);
        const float chBot = chTop + grid.laneH;
        if (chTop < pianoScrollPx_) pianoScrollPx_ = chTop;
        else if (chBot > pianoScrollPx_ + areaH) pianoScrollPx_ = std::clamp(chBot - areaH, 0.0f, maxScroll);
    }

    visCols_ = nch;
    firstChan_ = 0;
    chanFullyVisible_ = true;
    kGrid_.reg(1, 0);
    kGrid_.end();

    // Tlo obszaru Piano Roll (gleboka czern + opcjonalny obrazek PNG gry na cala szerokosc).
    const ImVec2 bgA(areaX - 2.0f * dpi, areaY - 2.0f * dpi);
    const ImVec2 bgB(areaX + rawAreaW + 2.0f * dpi, areaY + areaH + 2.0f * dpi);
    const ImVec4 bgCol = rgb(0x090B10);
    dl->AddRectFilled(bgA, bgB, col32(bgCol));
    const bool hasCover = (view.coverTexture != 0 && view.coverWidth > 0 && view.coverHeight > 0);
    if (hasCover) {
        const float bw = std::max(1.0f, bgB.x - bgA.x);
        const float bh = std::max(1.0f, bgB.y - bgA.y);
        const float imgAspect = static_cast<float>(view.coverWidth) / static_cast<float>(view.coverHeight);
        const float boxAspect = bw / bh;
        ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
        if (imgAspect > boxAspect) {
            // Obrazek szerszy niz okno: przytnij boki (cover fill).
            const float visU = boxAspect / imgAspect;
            uv0.x = 0.5f * (1.0f - visU);
            uv1.x = 1.0f - uv0.x;
        } else {
            // Obrazek wyzszy niz okno: pelna szerokosc, wycentrowane pionowo.
            const float visV = imgAspect / boxAspect;
            uv0.y = 0.5f * (1.0f - visV);
            uv1.y = 1.0f - uv0.y;
        }
        dl->AddImage(static_cast<ImTextureID>(view.coverTexture), bgA, bgB, uv0, uv1, IM_COL32(255, 255, 255, 92));
        // Delikatna ciemna mgielka dla czytelnego kontrastu nut.
        dl->AddRectFilled(bgA, bgB, col32(rgb(0x090B10, 0.35f)));
    }

    // Parametry osi czasu (okno widocznych nut w wierszach wzorca).
    const float curF = static_cast<float>(cur) + rowFrac;
    const float windowSec = (grid.columns == 2) ? 2.8f : 4.2f;
    const float rowsPerSec = pat ? (static_cast<float>(kVgmTickRate) /
                                    static_cast<float>(std::max<std::uint32_t>(1, pat->rowTicks)))
                                 : 20.0f;
    const float totalRows = std::clamp(windowSec * rowsPerSec, 16.0f, 600.0f);
    constexpr float kPlayheadRatio = 0.20f;
    const float pastRows = totalRows * kPlayheadRatio;
    const float futureRows = totalRows * (1.0f - kPlayheadRatio);
    const std::int64_t firstVirt = static_cast<std::int64_t>(std::floor(curF - pastRows));
    const std::int64_t lastVirt = static_cast<std::int64_t>(std::ceil(curF + futureRows));

    const float cardGap = std::max(4.0f, 5.0f * dpi);
    const float cardRound = std::max(4.0f, 6.0f * dpi);
    std::vector<NoteSpan> spans;
    spans.reserve(128);

    dl->PushClipRect(ImVec2(areaX, areaY), ImVec2(areaX + rawAreaW - sbW, areaY + areaH), true);

    const bool playing = view.transport.state == engine::TransportState::Playing;
    const bool showScopes = (strip_ != ScopeStrip::Hidden);
    if (showScopes && (gainTrack_ != view.track.get() || autoGain_.size() != static_cast<std::size_t>(nch))) {
        autoGain_.assign(static_cast<std::size_t>(nch), ScopeAutoGain{});
        gainTrack_ = view.track.get();
    }
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    const ChannelScopeBuffer* cs = showScopes ? view.channelScopes : nullptr;
    const bool epochOk = cs && cs->epoch() == view.transport.epoch &&
                         view.transport.state != engine::TransportState::Idle &&
                         view.transport.state != engine::TransportState::Failed;

    for (int col = 0; col < grid.columns; ++col) {
        const int chBegin = (col == 0) ? 0 : grid.leftCount;
        const int chEnd = (col == 0) ? grid.leftCount : nch;
        const float colX = areaX + static_cast<float>(col) * (grid.colW + grid.colGap);
        const float laneX0 = colX + grid.cardW + cardGap;
        const float laneX1 = colX + grid.colW;
        const float laneW = std::max(1.0f, laneX1 - laneX0);
        const float playheadX = laneX0 + laneW * kPlayheadRatio;
        const float pxPerRow = laneW / totalRows;

        float colTopY = areaY - pianoScrollPx_;
        float colBotY = colTopY;

        for (int ch = chBegin; ch < chEnd; ++ch) {
            const int rowInCol = ch - chBegin;
            const float ry = areaY + static_cast<float>(rowInCol) * (grid.laneH + grid.rowGap) - pianoScrollPx_;
            const float ry1 = ry + grid.laneH;
            colBotY = ry1;
            if (ry1 < areaY || ry > areaY + areaH) continue;

            const ChannelRef ref = ti.layout.channels[static_cast<std::size_t>(ch)];
            const DeviceDesc& dev = ti.layout.devices[ref.deviceIdx];
            const std::string& chName = (ref.channelIdx < dev.channelNames.size())
                                            ? dev.channelNames[ref.channelIdx]
                                            : std::string("Ch ") + std::to_string(ch + 1);
            const std::string subName = channelSubtitle(chName, dev);
            const bool userMuted = view.mix && view.mix->muted(ch);
            const bool soloed = view.mix && view.mix->solo(ch);
            const bool muted = view.mix && !view.mix->audible(ch);
            const bool isSelected = (ch == chan_);
            const ImVec4 baseCol = laneColor(ch);

            const int patCol = (static_cast<std::size_t>(ch) < columnMap_.size()) ? columnMap_[static_cast<std::size_t>(ch)] : -1;
            bool soundingNow = false;
            spans.clear();
            if (pat && patCol >= 0) {
                collectNoteSpans(*pat, timing, patCol, firstVirt, lastVirt, spans);
                for (const NoteSpan& sp : spans) {
                    if (static_cast<float>(sp.startRow) <= curF && static_cast<float>(sp.endRow) > curF) {
                        soundingNow = true;
                        break;
                    }
                }
            }

            const float vuLvl = (static_cast<std::size_t>(ch) < vu_.size()) ? vu_.channel(static_cast<std::size_t>(ch)).level : 0.0f;
            const bool activeCard = !muted && ((playing && (soundingNow || vuLvl > 0.04f)) || (!playing && !spans.empty()));

            // ---- 1. Kolorowa karta kanalu po lewej ----
            const ImVec2 cardA(colX, ry);
            const ImVec2 cardB(colX + grid.cardW, ry1);
            const bool inArea = io.MousePos.y >= areaY && io.MousePos.y <= areaY + areaH;
            const bool cardHover = inArea && ImGui::IsMouseHoveringRect(cardA, cardB);

            ImVec4 cardFill = muted ? rgb(0x1D2028)
                                    : (activeCard ? (soundingNow && playing ? mixColor(baseCol, rgb(0xFFFFFF), 0.08f) : baseCol)
                                                  : mixColor(rgb(0x161820), baseCol, 0.28f));
            if (cardHover) cardFill = mixColor(cardFill, rgb(0xFFFFFF), 0.12f);

            dl->AddRectFilled(cardA, cardB, col32(cardFill), cardRound);
            if (soloed) {
                dl->AddRect(cardA, cardB, col32(p.soloOn), cardRound, 0, 2.0f * dpi);
            } else if (cardHover) {
                dl->AddRect(cardA, cardB, col32(withAlpha(p.text, 0.5f)), cardRound, 0, 1.0f * dpi);
            }
            if (isSelected && focused && !modalOpen()) {
                drawFocusRing(dl, ImVec2(cardA.x + dpi, cardA.y + dpi), ImVec2(cardB.x - dpi, cardB.y - dpi), dpi);
            }

            // Przycisk/znacznik Solo (S) po prawej stronie karty (na dotyku duzy przycisk na cala wysokosc karty).
            const bool touch = isTouchScreen();
            const float cardW = cardB.x - cardA.x;
            const float soloBtnW = touch
                ? std::clamp(cardW * 0.28f, std::max(lh * 1.9f, 26.0f * dpi), lh * 2.8f)
                : std::max(ImGui::CalcTextSize("S").x + 10.0f * dpi, lh * 1.25f);
            const float soloBtnH = touch
                ? std::max(lh, (cardB.y - cardA.y) - 4.0f * dpi)
                : std::min(grid.laneH - 4.0f * dpi, std::max(lh + 2.0f * dpi, lh * 1.15f));
            const ImVec2 sBtnA(cardB.x - soloBtnW - 2.0f * dpi, cardA.y + 2.0f * dpi);
            const ImVec2 sBtnB(cardB.x - 2.0f * dpi, cardA.y + 2.0f * dpi + soloBtnH);
            const bool soloBtnHov = touch && cardHover && ImGui::IsMouseHoveringRect(sBtnA, sBtnB);

            // Klikniecie karty:
            // - desktop: lewy = Mute, prawy = Solo
            // - dotyk: krotki tap = Mute, tap w przycisk [S] lub przytrzymanie (~0.35 s) = Solo
            if (touch) {
                if (cardHover && !soloBtnHov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    pianoHoldChan_ = ch;
                    pianoHoldFired_ = false;
                }
                if (pianoHoldChan_ == ch && !pianoHoldFired_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
                    const float maxMove = 10.0f * (dpi > 0.4f ? dpi : 0.4f);
                    if ((d.x * d.x + d.y * d.y) > (maxMove * maxMove)) {
                        pianoHoldChan_ = -1;
                    } else if (io.MouseDownDuration[0] >= 0.35f) {
                        chan_ = ch;
                        actions.toggleChannelSolo(ch);
                        pianoHoldFired_ = true;
                    }
                }
                if (soloBtnHov && touchTapReleased(dpi)) {
                    chan_ = ch;
                    actions.toggleChannelSolo(ch);
                    pianoHoldChan_ = -1;
                    pianoHoldFired_ = false;
                } else if (cardHover && touchTapReleased(dpi)) {
                    if (!(pianoHoldChan_ == ch && pianoHoldFired_)) {
                        chan_ = ch;
                        actions.toggleChannelMute(ch);
                    }
                    pianoHoldChan_ = -1;
                    pianoHoldFired_ = false;
                }
            } else if (cardHover) {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    chan_ = ch;
                    actions.toggleChannelMute(ch);
                } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    chan_ = ch;
                    actions.toggleChannelSolo(ch);
                }
            }

            // Tekst wewnatrz karty: nazwa kanalu + podtytul (fala/typ) + znacznik M/S + opcjonalny oscyloskop.
            const float textPadX = 8.0f * dpi;
            const float textPadY = showScopes
                                       ? std::clamp(grid.laneH * 0.10f, 3.0f * dpi, 7.0f * dpi)
                                       : std::clamp(grid.laneH * 0.14f, 4.0f * dpi, 10.0f * dpi);
            const bool showSub = showScopes ? (grid.laneH >= lh * 3.1f + textPadY * 2.0f)
                                            : (grid.laneH >= lh * 2.1f + textPadY * 2.0f);

            if (showScopes) {
                const bool dedicatedWell = (grid.laneH >= lh * 2.2f + textPadY * 2.0f);
                const float scopeTop = dedicatedWell
                                           ? (cardA.y + textPadY + (showSub ? (lh * 2.0f + 3.0f * dpi) : (lh + 2.0f * dpi)))
                                           : (cardA.y + 3.0f * dpi);
                const ImVec2 wa(cardA.x + 5.0f * dpi, scopeTop);
                const ImVec2 wb(cardB.x - 5.0f * dpi, cardB.y - 4.0f * dpi);
                if (wb.x - wa.x >= 8.0f && wb.y - wa.y >= 6.0f) {
                    if (dedicatedWell) {
                        dl->AddRectFilled(wa, wb, col32(rgb(0x090B10, 0.48f)), 3.0f * dpi);
                    }
                    const ImVec2 waveA(wa.x + dpi, wa.y + dpi);
                    const ImVec2 waveB(wb.x - dpi, wb.y - dpi);
                    const bool live = epochOk && cs->live(ref.deviceIdx, ref.channelIdx);
                    const bool haveWave = live && cs->extract(ref.deviceIdx, ref.channelIdx,
                                                              view.transport.audibleFrame, kChannelScopeFrames, wave_);
                    const ImVec4 waveCol = muted ? withAlpha(baseCol, 0.28f)
                                                 : (activeCard ? rgb(0xFFFFFF, dedicatedWell ? 0.92f : 0.45f)
                                                               : withAlpha(mixColor(baseCol, rgb(0xFFFFFF), 0.35f),
                                                                           dedicatedWell ? 0.85f : 0.45f));
                    if (haveWave) {
                        float winPeak = 0.0f;
                        for (const float v : wave_) winPeak = std::max(winPeak, std::fabs(v));
                        const float gain = autoGain_[static_cast<std::size_t>(ch)].update(winPeak, dt);
                        drawWave(dl, waveA, waveB, wave_, gain, waveCol, wavePts_);
                    } else {
                        drawWave(dl, waveA, waveB, {}, 1.0f, withAlpha(waveCol, 0.4f), wavePts_);
                    }
                }
            }

            const ImVec4 titleCol = muted ? rgb(0x707888)
                                          : (activeCard ? rgb(0xFFFFFF) : rgb(0xA0A6B4));
            const ImVec4 subCol = muted ? rgb(0x525866)
                                        : (activeCard ? rgb(0xFFFFFF, 0.80f) : rgb(0x7A8090));

            const float badgeReserve = touch ? (soloBtnW + 8.0f * dpi)
                                             : ((userMuted || soloed) ? (20.0f * dpi) : 0.0f);
            clippedText(dl, cardA.x + textPadX, cardB.x - textPadX - badgeReserve, cardA.y + textPadY,
                        col32(titleCol), chName.c_str());
            if (showSub) {
                clippedText(dl, cardA.x + textPadX, cardB.x - textPadX - (touch ? (soloBtnW + 4.0f * dpi) : 0.0f),
                            cardA.y + textPadY + lh + 2.0f * dpi, col32(subCol), subName.c_str());
            }
            if (touch) {
                const ImVec4 bgS = soloed ? withAlpha(p.soloOn, 0.90f)
                                          : (soloBtnHov ? withAlpha(p.accent, 0.35f) : rgb(0x090B10, 0.48f));
                dl->AddRectFilled(sBtnA, sBtnB, col32(bgS), 3.0f * dpi);
                dl->AddRect(sBtnA, sBtnB, col32(soloed ? p.soloOn : withAlpha(p.text, 0.32f)), 3.0f * dpi);
                const ImVec2 st = ImGui::CalcTextSize("S");
                dl->AddText(ImVec2(sBtnA.x + (soloBtnW - st.x) * 0.5f, sBtnA.y + (soloBtnH - st.y) * 0.5f),
                            col32(soloed ? p.cursorText : rgb(0xFFFFFF, 0.85f)), "S");
                if (userMuted && !soloed) {
                    const float mw = ImGui::CalcTextSize("M").x + 6.0f * dpi;
                    const ImVec2 ma(sBtnA.x - mw - 3.0f * dpi, sBtnA.y);
                    const ImVec2 mb(sBtnA.x - 3.0f * dpi, sBtnB.y);
                    dl->AddRectFilled(ma, mb, col32(withAlpha(p.muteOn, 0.85f)), 3.0f * dpi);
                    const ImVec2 mt = ImGui::CalcTextSize("M");
                    dl->AddText(ImVec2(ma.x + (mw - mt.x) * 0.5f, ma.y + (soloBtnH - mt.y) * 0.5f),
                                col32(p.cursorText), "M");
                }
            } else if (userMuted || soloed) {
                const char* badge = soloed ? "S" : "M";
                const ImVec4 bCol = soloed ? p.soloOn : p.muteOn;
                const float bw = ImGui::CalcTextSize(badge).x + 8.0f * dpi;
                const ImVec2 ba(cardB.x - bw - 4.0f * dpi, cardA.y + 4.0f * dpi);
                const ImVec2 bb(cardB.x - 4.0f * dpi, cardA.y + 4.0f * dpi + lh);
                dl->AddRectFilled(ba, bb, col32(withAlpha(bCol, 0.85f)), 3.0f * dpi);
                dl->AddText(ImVec2(ba.x + 4.0f * dpi, ba.y), col32(p.cursorText), badge);
            }

            // ---- 2. Poziomy tor nut (Piano Roll lane) ----
            const ImVec2 laneA(laneX0, ry);
            const ImVec2 laneB(laneX1, ry1);
            ImVec4 laneBg = mixColor(rgb(0x101218), baseCol, muted ? 0.04f : (activeCard ? 0.22f : 0.12f));
            if (hasCover) laneBg.w = muted ? 0.48f : (activeCard ? 0.62f : 0.54f);
            dl->AddRectFilled(laneA, laneB, col32(laneBg), 2.0f * dpi);
            // Subtelna gorne obramowanie w kolorze kanalu (jak na zrzucie RetroBeat).
            dl->AddLine(ImVec2(laneX0, ry + 0.5f), ImVec2(laneX1, ry + 0.5f),
                        col32(withAlpha(baseCol, muted ? 0.15f : 0.50f)), 1.5f * dpi);

            dl->PushClipRect(laneA, laneB, true);

            const ImVec4 pastCol = mixColor(laneBg, baseCol, muted ? 0.15f : 0.42f);
            const ImVec4 futureCol = muted ? mixColor(laneBg, rgb(0x8890A0), 0.35f)
                                           : mixColor(baseCol, rgb(0xFFFFFF), 0.18f);
            const ImVec4 hitCol = rgb(0xFFFFFF, muted ? 0.35f : 0.98f);

            if (pat && patCol >= 0) {
                const bool perc = isPercussiveChannel(chName);
                if (perc) {
                    // Kanal perkusyjny / Noise / DPCM: pionowe impulsy jak w niebieskim torze Noise.
                    for (const NoteSpan& sp : spans) {
                        const float sx0 = playheadX + (static_cast<float>(sp.startRow) - curF) * pxPerRow;
                        const float sx1 = std::max(sx0 + 3.0f * dpi,
                                                   playheadX + (static_cast<float>(sp.endRow) - curF) * pxPerRow);
                        if (sx1 < laneX0 || sx0 > laneX1) continue;

                        const float frac = static_cast<float>(sp.note % 12) / 11.0f;
                        const float barH = std::clamp(grid.laneH * (0.28f + 0.32f * frac), 5.0f * dpi, grid.laneH * 0.72f);
                        const float cy = ry + grid.laneH * (0.24f + 0.42f * (1.0f - frac));
                        const float y0 = std::clamp(cy - barH * 0.5f, ry + 2.0f * dpi, ry1 - barH - 2.0f * dpi);
                        const float y1 = y0 + barH;

                        const float cx0 = std::max(sx0, laneX0);
                        const float cx1 = std::min(sx1, laneX1);
                        if (cx1 <= playheadX) {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), col32(pastCol));
                        } else if (cx0 >= playheadX) {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), col32(futureCol));
                        } else {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(playheadX, y1), col32(pastCol));
                            dl->AddRectFilled(ImVec2(playheadX, y0), ImVec2(cx1, y1), col32(futureCol));
                            const float capX1 = std::min(cx1, playheadX + std::max(4.0f * dpi, 5.0f * dpi));
                            dl->AddRectFilled(ImVec2(playheadX, y0 - dpi), ImVec2(capX1, y1 + dpi), col32(hitCol));
                        }
                    }
                } else {
                    // Kanal melodyczny: poziome paski nut o stalej skali wysokosci dla calego utworu.
                    const PitchRange pr = (static_cast<std::size_t>(patCol) < pianoRanges_.size())
                                              ? pianoRanges_[static_cast<std::size_t>(patCol)]
                                              : PitchRange{48, 72};
                    const std::int16_t minN = pr.minNote;
                    const std::int16_t maxN = pr.maxNote;
                    const float noteRange = static_cast<float>(std::max(1, maxN - minN));
                    const float noteH = std::clamp(grid.laneH * 0.12f, 4.0f * dpi, 9.0f * dpi);
                    const float vPad = std::max(3.0f * dpi, noteH * 0.6f);
                    const float usableH = std::max(2.0f, grid.laneH - 2.0f * vPad - noteH);

                    for (const NoteSpan& sp : spans) {
                        const float sx0 = playheadX + (static_cast<float>(sp.startRow) - curF) * pxPerRow;
                        const float sx1 = std::max(sx0 + 2.5f * dpi,
                                                   playheadX + (static_cast<float>(sp.endRow) - curF) * pxPerRow);
                        if (sx1 < laneX0 || sx0 > laneX1) continue;

                        const float norm = static_cast<float>(sp.note - minN) / noteRange;
                        const float y0 = ry + vPad + (1.0f - norm) * usableH;
                        const float y1 = y0 + noteH;

                        const float cx0 = std::max(sx0, laneX0);
                        const float cx1 = std::min(sx1, laneX1);
                        if (cx1 <= playheadX) {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), col32(pastCol));
                        } else if (cx0 >= playheadX) {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), col32(futureCol));
                        } else {
                            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(playheadX, y1), col32(pastCol));
                            dl->AddRectFilled(ImVec2(playheadX, y0), ImVec2(cx1, y1), col32(futureCol));
                            const float capX1 = std::min(cx1, playheadX + 5.0f * dpi);
                            dl->AddRectFilled(ImVec2(playheadX, y0 - 0.5f * dpi), ImVec2(capX1, y1 + 0.5f * dpi), col32(hitCol));
                        }
                    }
                }
            } else if (vuLvl > 0.01f && !muted) {
                // Fallback dla kanalow bez dekodera nut: dynamiczny pasek poziomu z oscyloskopu/VU.
                const float barW = vuLvl * (laneX1 - playheadX);
                const float barH = std::clamp(grid.laneH * 0.25f, 4.0f * dpi, 12.0f * dpi);
                const float cy = (ry + ry1) * 0.5f;
                dl->AddRectFilled(ImVec2(playheadX, cy - barH * 0.5f), ImVec2(playheadX + barW, cy + barH * 0.5f),
                                  col32(futureCol), 2.0f * dpi);
            }

            dl->PopClipRect();
        }

        // Biala pionowa linia playheadu przechodzaca przez wszystkie tory danej kolumny.
        const float phY0 = std::max(areaY, colTopY);
        const float phY1 = std::min(areaY + areaH, colBotY);
        if (phY1 > phY0) {
            dl->AddLine(ImVec2(playheadX, phY0), ImVec2(playheadX, phY1),
                        col32(rgb(0xFFFFFF, 0.90f)), std::max(1.5f, 1.8f * dpi));
        }
    }

    dl->PopClipRect();

    // Pasek przewijania pionowego, gdy utwor przekracza wysokosc nawet po podziale na 2 polowy.
    if (grid.scrollable && maxScroll > 0.5f) {
        const float sbX = areaX + rawAreaW - sbW;
        dl->AddRectFilled(ImVec2(sbX, areaY), ImVec2(sbX + sbW, areaY + areaH), col32(p.scopeCell), 2.0f * dpi);
        const float thumbH = std::max(18.0f * dpi, areaH * (areaH / grid.totalContentH));
        const float thumbY = areaY + (areaH - thumbH) * (pianoScrollPx_ / maxScroll);
        dl->AddRectFilled(ImVec2(sbX, thumbY), ImVec2(sbX + sbW, thumbY + thumbH), col32(p.focusBorder), 2.0f * dpi);
    }

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        pianoHoldChan_ = -1;
        pianoHoldFired_ = false;
    }

    fontGuard.pop();
    ImGui::End();
}

} // namespace vgmplay::ui
