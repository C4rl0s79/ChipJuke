// vgmplay - engine: GmeDecoder (IDecoder) na bibliotece Game_Music_Emu (libgme).
// WATEK: wszystko wylacznie z watku silnika. Brak alokacji w render() w stanie ustalonym.
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include <gme/gme.h>

#include "vgmplay/format.hpp"
#include "vgmplay/timeline.hpp"

namespace vgmplay::engine {
namespace {

// Blip_Buffer w libgme ma limit ok. 1,28 MHz dla okna 50 ms; ograniczamy do 384 kHz.
constexpr std::uint32_t kMinGmeRate = 8000;
constexpr std::uint32_t kMaxGmeRate = 384000;
constexpr float kInvInt16 = 1.0f / 32768.0f;

struct GmeDeleter {
    void operator()(Music_Emu* e) const noexcept
    {
        if (e) gme_delete(e);
    }
};
using EmuPtr = std::unique_ptr<Music_Emu, GmeDeleter>;

struct GmeInfoDeleter {
    void operator()(gme_info_t* p) const noexcept
    {
        if (p) gme_free_info(p);
    }
};
using InfoPtr = std::unique_ptr<gme_info_t, GmeInfoDeleter>;

[[nodiscard]] ChipType formatToChipType(format::TrackFormat fmt) noexcept
{
    switch (fmt) {
    case format::TrackFormat::Nsf:
    case format::TrackFormat::Nsfe: return ChipType::NesApu;
    case format::TrackFormat::Gbs:  return ChipType::GameBoyDMG;
    case format::TrackFormat::Hes:  return ChipType::HuC6280;
    case format::TrackFormat::Ay:   return ChipType::AY8910;
    case format::TrackFormat::Sap:  return ChipType::Pokey;
    case format::TrackFormat::Spc:
    case format::TrackFormat::Kss:
    case format::TrackFormat::Vgm:
    case format::TrackFormat::Module:
    case format::TrackFormat::S98:
    case format::TrackFormat::Dro:
    case format::TrackFormat::Gym: break;
    }
    return ChipType::Unknown;
}

[[nodiscard]] std::string formatDeviceName(format::TrackFormat fmt)
{
    switch (fmt) {
    case format::TrackFormat::Nsf:
    case format::TrackFormat::Nsfe: return "NES APU";
    case format::TrackFormat::Spc:  return "SNES S-DSP";
    case format::TrackFormat::Gbs:  return "Game Boy APU";
    case format::TrackFormat::Hes:  return "HuC6280";
    case format::TrackFormat::Ay:   return "AY-3-8910";
    case format::TrackFormat::Kss:  return "KSS PSG/SCC";
    case format::TrackFormat::Sap:  return "POKEY";
    case format::TrackFormat::Vgm:
    case format::TrackFormat::Module:
    case format::TrackFormat::S98:
    case format::TrackFormat::Dro:
    case format::TrackFormat::Gym: break;
    }
    return "GME";
}

class GmeDecoder final : public IDecoder {
public:
    GmeDecoder() = default;
    ~GmeDecoder() override { closeImpl(); }

    Result<TrackInfo> open(std::span<const std::uint8_t> raw, const DecoderConfig& cfg) override
    {
        closeImpl();
        try {
            return openImpl(raw, cfg);
        } catch (const std::bad_alloc&) {
            closeImpl();
            return makeError(ErrorCode::OutOfMemory, "out of memory while opening GME track");
        } catch (const std::exception& e) {
            closeImpl();
            return makeError(ErrorCode::DecoderFailure, std::string("exception in GmeDecoder: ") + e.what());
        }
    }

    Result<void> start() override
    {
        if (!emu_) return makeError(ErrorCode::InvalidArgument, "start() before open()");
        try {
            if (started_) return {};
            // gme_ignore_silence(1) MUSI byc ustawione PRZED gme_start_track: inaczej start_track()
            // pomija poczatkowa cisze i rozjezdza faze miedzy glownym dekoderem a ChannelScopeBank.
            gme_set_autoload_playback_limit(emu_.get(), 0);
            gme_ignore_silence(emu_.get(), 1);
            if (gme_err_t err = gme_start_track(emu_.get(), static_cast<int>(cfg_.subtrack)))
                return makeError(ErrorCode::DecoderFailure, std::string("gme_start_track failed: ") + err);
            frozen_ = false;
            mask_ = MuteMask{};
            applyMute();
            pos_ = 0;
            ended_ = false;
            started_ = true;
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in GmeDecoder::start()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in GmeDecoder: ") + e.what());
        }
    }

    RenderResult render(float* out, std::uint32_t maxFrames, ScopeBlock* scope) override
    {
        RenderResult res;
        if (!started_ || ended_ || !out || maxFrames == 0) {
            res.ended = ended_;
            return res;
        }
        const std::uint32_t cap = std::min(maxFrames, cfg_.maxBlockFrames);
        const std::uint32_t want = tl_.infinite
            ? cap
            : static_cast<std::uint32_t>(std::min<std::uint64_t>(
                  cap, tl_.totalFrames > pos_ ? tl_.totalFrames - pos_ : 0));
        if (want == 0) {
            ended_ = true;
            res.ended = true;
            return res;
        }

        try {
            if (frozen_) {
                std::memset(out, 0, static_cast<std::size_t>(want) * 2u * sizeof(float));
                if (scope) {
                    std::memset(scope->masterL, 0, static_cast<std::size_t>(want) * sizeof(float));
                    std::memset(scope->masterR, 0, static_cast<std::size_t>(want) * sizeof(float));
                    scope->frames = want;
                    scope->extraStreamCount = 0;
                }
                pos_ += want;
                res.frames = want;
                if (!tl_.infinite && pos_ >= tl_.totalFrames) {
                    ended_ = true;
                    res.ended = true;
                }
                return res;
            }

            if (gme_err_t err = gme_play(emu_.get(), static_cast<int>(want * 2u), scratch16_.data())) {
                ended_ = true;
                res.ended = true;
                lastError_ = std::string("gme_play failed: ") + err;
                return res;
            }

            for (std::uint32_t i = 0; i < want; ++i) {
                float gain = 1.0f;
                const SampleTime fPos = pos_ + i;
                if (!tl_.infinite && tl_.fadeFrames > 0 && fPos >= tl_.fadeStartFrame) {
                    const std::uint64_t into = fPos - tl_.fadeStartFrame;
                    if (into >= tl_.fadeFrames) {
                        gain = 0.0f;
                    } else {
                        const float rem = static_cast<float>(tl_.fadeFrames - into) /
                                          static_cast<float>(tl_.fadeFrames);
                        gain = rem * rem; // krzywa kwadratowa zgodna z PlayerA libvgm
                    }
                }
                const float l = static_cast<float>(scratch16_[2u * i + 0u]) * kInvInt16 * gain;
                const float r = static_cast<float>(scratch16_[2u * i + 1u]) * kInvInt16 * gain;
                out[2u * i + 0u] = l;
                out[2u * i + 1u] = r;
                if (scope) {
                    scope->masterL[i] = l;
                    scope->masterR[i] = r;
                }
            }
            if (scope) {
                scope->frames = want;
                scope->extraStreamCount = 0;
            }
            pos_ += want;
            res.frames = want;

            // Koniec planowany lub awaryjne zatrzymanie CPU (np. nieprawidlowy rozkaz 6502/SPC700).
            if ((!tl_.infinite && pos_ >= tl_.totalFrames) || gme_track_ended(emu_.get())) {
                ended_ = true;
                res.ended = true;
            }
        } catch (const std::bad_alloc&) {
            ended_ = true;
            res.ended = true;
            lastError_ = "out of memory in GmeDecoder::render()";
        } catch (const std::exception& e) {
            ended_ = true;
            res.ended = true;
            lastError_ = std::string("exception in GmeDecoder::render(): ") + e.what();
        }
        return res;
    }

    Result<void> seek(SampleTime frame) override
    {
        if (!started_ || !emu_) return makeError(ErrorCode::InvalidArgument, "seek() before start()");
        try {
            const SampleTime target = tl_.infinite ? frame : std::min(frame, tl_.totalFrames);
            gme_set_autoload_playback_limit(emu_.get(), 0);
            gme_ignore_silence(emu_.get(), 1);
            if (target == 0) {
                if (gme_err_t err = gme_start_track(emu_.get(), static_cast<int>(cfg_.subtrack)))
                    return makeError(ErrorCode::DecoderFailure, std::string("gme_start_track failed: ") + err);
            } else {
                const std::uint64_t samples = target * 2ull;
                gme_err_t err = nullptr;
                if (samples <= static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) {
                    err = gme_seek_samples(emu_.get(), static_cast<int>(samples));
                } else {
                    const std::uint64_t ms = target * 1000ull / cfg_.sampleRate;
                    err = gme_seek(emu_.get(), static_cast<int>(
                        std::min<std::uint64_t>(ms, static_cast<std::uint64_t>((std::numeric_limits<int>::max)()))));
                }
                if (err) return makeError(ErrorCode::DecoderFailure, std::string("gme_seek failed: ") + err);
            }
            applyMute();
            pos_ = target;
            ended_ = (!tl_.infinite && pos_ >= tl_.totalFrames) || gme_track_ended(emu_.get());
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in GmeDecoder::seek()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in GmeDecoder::seek(): ") + e.what());
        }
    }

    void fadeOut() override
    {
        if (!started_ || ended_) return;
        const std::uint64_t fade = msToFrames(cfg_.fadeMs, cfg_.sampleRate);
        tl_.infinite = false;
        tl_.fadeStartFrame = pos_;
        tl_.fadeFrames = fade;
        tl_.totalFrames = pos_ + fade;
    }

    void setMute(DeviceId device, MuteMask mask) override
    {
        if (!emu_ || device != 0) return;
        mask_ = mask;
        applyMute();
    }

    bool channelIsolatable(DeviceId device, std::uint16_t channel) const override
    {
        return started_ && emu_ && device == 0 && channel < voiceCount_ && channel < 32;
    }

    void setDeviceFrozen(DeviceId device, bool frozen) override
    {
        if (device != 0) return;
        frozen_ = frozen;
    }

    SampleTime positionFrames() const override { return pos_; }
    const ChipStateSnapshot* chipState() const override { return nullptr; }
    std::vector<CoreInfo> availableCores(ChipType) const override { return {}; }
    void close() override { closeImpl(); }

    std::optional<Error> takeLastError() override
    {
        if (lastError_.empty()) return std::nullopt;
        Error e = makeError(ErrorCode::DecoderFailure, std::move(lastError_));
        lastError_.clear();
        return e;
    }

private:
    void closeImpl() noexcept
    {
        emu_.reset();
        scratch16_.clear();
        scratch16_.shrink_to_fit();
        tl_ = PlaybackTimeline{};
        mask_ = MuteMask{};
        voiceCount_ = 0;
        pos_ = 0;
        started_ = false;
        ended_ = false;
        frozen_ = false;
        lastError_.clear();
    }

    void applyMute() noexcept
    {
        if (!emu_) return;
        const std::uint32_t m = frozen_ ? 0xFFFFFFFFu : mask_.main;
        gme_mute_voices(emu_.get(), static_cast<int>(m));
    }

    Result<TrackInfo> openImpl(std::span<const std::uint8_t> raw, const DecoderConfig& cfg)
    {
        if (cfg.sampleRate < kMinGmeRate || cfg.sampleRate > kMaxGmeRate)
            return makeError(ErrorCode::InvalidArgument, "unsupported output sample rate for GME");

        // Obrona w glebi: walidacja kontenera GME w vgmplay::format przed przekazaniem bajtow do libgme.
        auto ghRes = format::parseGmeHeader(raw);
        if (!ghRes) return ghRes.error();
        format::GmeHeaderInfo gh = std::move(ghRes).value();
        if (cfg.subtrack >= gh.trackCount)
            return makeError(ErrorCode::InvalidArgument, "GME subtrack index out of range");

        cfg_ = cfg;
        if (cfg_.maxBlockFrames == 0 || cfg_.maxBlockFrames > kMaxBlockFrames)
            cfg_.maxBlockFrames = kMaxBlockFrames;

        Music_Emu* rawEmu = nullptr;
        if (gme_err_t err = gme_open_data(raw.data(), static_cast<long>(raw.size()),
                                          &rawEmu, static_cast<int>(cfg_.sampleRate))) {
            if (err == gme_wrong_file_type)
                return makeError(ErrorCode::BadSignature, "libgme rejected file signature");
            return makeError(ErrorCode::BadHeader, std::string("libgme failed to open data: ") + err);
        }
        emu_.reset(rawEmu);
        gme_set_autoload_playback_limit(emu_.get(), 0);
        gme_ignore_silence(emu_.get(), 1);

        const int gmeTracks = gme_track_count(emu_.get());
        if (gmeTracks <= 0 || static_cast<int>(cfg_.subtrack) >= gmeTracks)
            return makeError(ErrorCode::InvalidArgument, "subtrack index rejected by libgme");

        TrackInfo info;
        info.format = std::string(format::trackFormatName(gh.format));
        info.warnings = std::move(gh.warnings);
        if (const char* w = gme_warning(emu_.get()))
            info.warnings.push_back({WarningCode::Other, kNoOffset, std::string("libgme: ") + w});

        info.tags = gh.tags;
        format::GmeSubtrackInfo st = gh.subtracks[cfg_.subtrack];

        // Uaktualnij informacje z gme_track_info, jesli libgme wyliczylo dodatkowe pola (np. xid6 / ID666).
        gme_info_t* rawInfo = nullptr;
        if (gme_track_info(emu_.get(), &rawInfo, static_cast<int>(cfg_.subtrack)) == nullptr && rawInfo) {
            InfoPtr holder(rawInfo);
            if (!st.hasLength) {
                if (holder->loop_length > 0) {
                    st.introMs = holder->intro_length > 0 ? static_cast<std::uint64_t>(holder->intro_length) : 0;
                    st.loopMs = static_cast<std::uint64_t>(holder->loop_length);
                    st.durationMs = st.introMs + st.loopMs;
                    st.hasLength = true;
                } else if (holder->length > 0) {
                    st.durationMs = static_cast<std::uint64_t>(holder->length);
                    st.introMs = st.durationMs;
                    st.hasLength = true;
                }
            }
            if (st.fadeMs == 0 && holder->fade_length > 0 && holder->fade_length <= 60000)
                st.fadeMs = static_cast<std::uint32_t>(holder->fade_length);
        }

        if (!st.title.empty()) {
            info.tags.trackEn = st.title;
            info.tags.present = true;
        } else if (gh.trackCount > 1 && !info.tags.gameEn.empty()) {
            info.tags.trackEn = info.tags.gameEn + " #" + std::to_string(static_cast<unsigned>(cfg_.subtrack) + 1u);
            info.tags.present = true;
        }

        tl_ = computeGmeTimeline(st, cfg_.loopCount, cfg_.sampleRate, cfg_.fadeMs, cfg_.defaultTrackSeconds);
        info.introFrames = tl_.introFrames;
        info.loopFrames = tl_.loopFrames;
        info.totalFrames = tl_.onePassFrames;

        // Zbuduj uklad kanalow z glosow libgme.
        const int vc = std::clamp(gme_voice_count(emu_.get()), 0, 32);
        voiceCount_ = static_cast<std::uint16_t>(vc);
        if (voiceCount_ > 0) {
            DeviceDesc dd;
            dd.id = 0;
            dd.type = formatToChipType(gh.format);
            dd.instance = 0;
            dd.name = formatDeviceName(gh.format);
            dd.channelCount = voiceCount_;
            dd.mainChannelCount = voiceCount_;
            dd.channelNames.reserve(voiceCount_);
            for (std::uint16_t c = 0; c < voiceCount_; ++c) {
                const char* nm = gme_voice_name(emu_.get(), static_cast<int>(c));
                dd.channelNames.push_back((nm && *nm) ? std::string(nm) : ("Voice " + std::to_string(c + 1)));
                info.layout.channels.push_back(ChannelRef{0, c});
            }
            info.layout.devices.push_back(std::move(dd));
        }

        scratch16_.assign(static_cast<std::size_t>(cfg_.maxBlockFrames) * 2u, 0);
        return info;
    }

    DecoderConfig cfg_;
    EmuPtr emu_;
    PlaybackTimeline tl_;
    std::vector<short> scratch16_;
    MuteMask mask_;
    std::string lastError_;
    SampleTime pos_ = 0;
    std::uint16_t voiceCount_ = 0;
    bool started_ = false;
    bool ended_ = false;
    bool frozen_ = false;
};

} // namespace

std::unique_ptr<IDecoder> makeGmeDecoder()
{
    return std::make_unique<GmeDecoder>();
}

std::unique_ptr<IDecoder> makeDecoder(format::TrackFormat fmt)
{
    if (format::isLibvgmFormat(fmt)) return makeVgmDecoder();
    if (format::isModuleFormat(fmt)) return makeMptDecoder();
    if (format::isSidFormat(fmt)) return makeSidDecoder();
    if (format::isPsfFormat(fmt)) return makePsfDecoder();
    return makeGmeDecoder();
}

} // namespace vgmplay::engine
