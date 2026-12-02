// vgmplay - engine: MptDecoder (IDecoder) na bibliotece libopenmpt (MOD, XM, S3M, IT, MPTM...).
// WATEK: wszystko wylacznie z watku silnika. Brak alokacji w render() w stanie ustalonym.
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <ostream>
#include <streambuf>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <libopenmpt/libopenmpt.hpp>
#include <libopenmpt/libopenmpt_ext.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "vgmplay/format.hpp"
#include "vgmplay/timeline.hpp"

namespace vgmplay::engine {
namespace {

constexpr std::uint32_t kMinMptRate = 8000;
constexpr std::uint32_t kMaxMptRate = 192000;
constexpr std::uint16_t kChannelsPerDevice = 32;

class NullStreambuf final : public std::streambuf {
protected:
    int overflow(int c) override { return c; }
};

struct DevSlice {
    std::uint16_t firstChannel = 0;
    std::uint16_t channelCount = 0;
    MuteMask mask{};
    bool frozen = false;
};

class MptDecoder final : public IDecoder {
public:
    MptDecoder() : nullLog_(&nullBuf_) {}
    ~MptDecoder() override { closeImpl(); }

    Result<TrackInfo> open(std::span<const std::uint8_t> raw, const DecoderConfig& cfg) override
    {
        closeImpl();
        try {
            return openImpl(raw, cfg);
        } catch (const std::bad_alloc&) {
            closeImpl();
            return makeError(ErrorCode::OutOfMemory, "out of memory while opening tracker module");
        } catch (const openmpt::exception& e) {
            closeImpl();
            return makeError(ErrorCode::BadHeader, std::string("libopenmpt failed to open module: ") + e.what());
        } catch (const std::exception& e) {
            closeImpl();
            return makeError(ErrorCode::DecoderFailure, std::string("exception in MptDecoder: ") + e.what());
        }
    }

    Result<void> start() override
    {
        if (!mod_) return makeError(ErrorCode::InvalidArgument, "start() before open()");
        try {
            if (started_) return {};
            configureSubsongAndLoop();
            for (DevSlice& d : devs_) {
                d.frozen = false;
                d.mask = MuteMask{};
            }
            applyAllMutes();
            pos_ = 0;
            ended_ = false;
            started_ = true;
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in MptDecoder::start()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in MptDecoder::start(): ") + e.what());
        }
    }

    RenderResult render(float* out, std::uint32_t maxFrames, ScopeBlock* scope) override
    {
        RenderResult res;
        if (!started_ || ended_ || !mod_ || !out || maxFrames == 0) {
            res.ended = ended_;
            return res;
        }

        std::uint32_t want = std::min(maxFrames, cfg_.maxBlockFrames);
        if (!tl_.infinite) {
            if (pos_ >= tl_.totalFrames) {
                ended_ = true;
                res.ended = true;
                return res;
            }
            const std::uint64_t rem = tl_.totalFrames - pos_;
            if (want > rem) want = static_cast<std::uint32_t>(rem);
        }
        if (want == 0) {
            ended_ = true;
            res.ended = true;
            return res;
        }

        try {
            const bool allFrozen = !devs_.empty() &&
                std::all_of(devs_.begin(), devs_.end(), [](const DevSlice& d) { return d.frozen; });

            std::size_t got = 0;
            if (!allFrozen) {
                got = mod_->read_interleaved_stereo(static_cast<std::int32_t>(cfg_.sampleRate), want, out);
            }
            if (got < want) {
                std::memset(out + 2u * got, 0, static_cast<std::size_t>(want - got) * 2u * sizeof(float));
            }

            const bool checkFade = !tl_.infinite && tl_.fadeFrames > 0 && (pos_ + want > tl_.fadeStartFrame);
            for (std::uint32_t i = 0; i < want; ++i) {
                float gain = 1.0f;
                if (checkFade) {
                    const std::uint64_t f = pos_ + i;
                    if (f >= tl_.fadeStartFrame) {
                        const std::uint64_t into = f - tl_.fadeStartFrame;
                        gain = into >= tl_.fadeFrames
                                   ? 0.0f
                                   : static_cast<float>(tl_.fadeFrames - into) / static_cast<float>(tl_.fadeFrames);
                    }
                }
                const float l = out[2u * i + 0] * gain;
                const float r = out[2u * i + 1] * gain;
                out[2u * i + 0] = l;
                out[2u * i + 1] = r;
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

            if (!tl_.infinite && pos_ >= tl_.totalFrames) {
                ended_ = true;
                res.ended = true;
            }
        } catch (const std::bad_alloc&) {
            ended_ = true;
            res.ended = true;
            lastError_ = "out of memory in MptDecoder::render()";
        } catch (const std::exception& e) {
            ended_ = true;
            res.ended = true;
            lastError_ = std::string("exception in MptDecoder::render(): ") + e.what();
        }
        return res;
    }

    Result<void> seek(SampleTime frame) override
    {
        if (!started_ || !mod_) return makeError(ErrorCode::InvalidArgument, "seek() before start()");
        try {
            const SampleTime target = tl_.infinite ? frame : std::min(frame, tl_.totalFrames);
            configureSubsongAndLoop();
            if (target > 0) {
                SampleTime effective = target;
                if (tl_.loopFrames > 0 && target >= tl_.introFrames) {
                    effective = tl_.introFrames + (target - tl_.introFrames) % tl_.loopFrames;
                } else if (tl_.onePassFrames > 0 && target > tl_.onePassFrames) {
                    // Utwor bez jawnej petli, ale powtarzany w calosci (play.at_end = continue): zawijamy
                    // jak w galezi petli, zeby pozycja libopenmpt zgadzala sie z pos_.
                    effective = repeatsModule() ? target % tl_.onePassFrames : tl_.onePassFrames;
                }
                const double sec = static_cast<double>(effective) / static_cast<double>(cfg_.sampleRate);
                (void)mod_->set_position_seconds(sec);
            }
            applyAllMutes();
            pos_ = target;
            ended_ = (!tl_.infinite && pos_ >= tl_.totalFrames);
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in MptDecoder::seek()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in MptDecoder::seek(): ") + e.what());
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
        if (!mod_ || device >= devs_.size()) return;
        devs_[device].mask = mask;
        applySliceMute(devs_[device]);
    }

    bool channelIsolatable(DeviceId device, std::uint16_t channel) const override
    {
        if (!started_ || !mod_ || !interactive_ || device >= devs_.size()) return false;
        const DevSlice& d = devs_[device];
        if (channel >= d.channelCount || channel >= kChannelsPerDevice) return false;
        const std::size_t globalCh = static_cast<std::size_t>(d.firstChannel) + channel;
        return globalCh < initialMuted_.size() && !initialMuted_[globalCh];
    }

    void setDeviceFrozen(DeviceId device, bool frozen) override
    {
        if (!mod_ || device >= devs_.size()) return;
        devs_[device].frozen = frozen;
        applySliceMute(devs_[device]);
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
        interactive_ = nullptr;
        try { mod_.reset(); } catch (...) {}
        devs_.clear();
        initialMuted_.clear();
        tl_ = PlaybackTimeline{};
        subInfo_ = format::GmeSubtrackInfo{};
        pos_ = 0;
        started_ = false;
        ended_ = false;
        lastError_.clear();
    }

    [[nodiscard]] bool repeatsModule() const noexcept
    {
        return tl_.infinite || subInfo_.loopMs > 0 || cfg_.loopCount == 0;
    }

    void configureSubsongAndLoop()
    {
        mod_->select_subsong(static_cast<std::int32_t>(cfg_.subtrack));
        const bool loopModule = repeatsModule();
        mod_->set_repeat_count(loopModule ? -1 : 0);
        mod_->ctl_set_text("play.at_end", loopModule ? "continue" : "stop");
    }

    void applySliceMute(const DevSlice& d) noexcept
    {
        if (!interactive_) return;
        for (std::uint16_t c = 0; c < d.channelCount; ++c) {
            const std::size_t g = static_cast<std::size_t>(d.firstChannel) + c;
            const bool initMute = g < initialMuted_.size() && initialMuted_[g];
            const bool reqMute = d.frozen || ((d.mask.main >> c) & 1u) != 0;
            try {
                interactive_->set_channel_mute_status(static_cast<std::int32_t>(g), initMute || reqMute);
            } catch (...) {
            }
        }
    }

    void applyAllMutes() noexcept
    {
        for (const DevSlice& d : devs_) applySliceMute(d);
    }

    Result<TrackInfo> openImpl(std::span<const std::uint8_t> raw, const DecoderConfig& cfg)
    {
        if (cfg.sampleRate < kMinMptRate || cfg.sampleRate > kMaxMptRate)
            return makeError(ErrorCode::InvalidArgument, "unsupported output sample rate for tracker module");

        auto mhRes = format::parseModuleHeader(raw);
        if (!mhRes) return mhRes.error();
        format::GmeHeaderInfo mh = std::move(mhRes).value();
        if (cfg.subtrack >= mh.trackCount)
            return makeError(ErrorCode::InvalidArgument, "module subtrack index out of range");

        cfg_ = cfg;
        if (cfg_.maxBlockFrames == 0 || cfg_.maxBlockFrames > kMaxBlockFrames)
            cfg_.maxBlockFrames = kMaxBlockFrames;

        const std::map<std::string, std::string> ctls{
            {"load.skip_plugins", "1"},
        };
        mod_ = std::make_unique<openmpt::module_ext>(raw.data(), raw.size(), nullLog_, ctls);
        interactive_ = static_cast<openmpt::ext::interactive*>(
            mod_->get_interface(openmpt::ext::interactive_id));
        mod_->ctl_set_boolean("render.resampler.emulate_amiga", true);

        const std::int32_t numSubsongs = std::max<std::int32_t>(1, mod_->get_num_subsongs());
        if (static_cast<std::int32_t>(cfg_.subtrack) >= numSubsongs)
            return makeError(ErrorCode::InvalidArgument, "module subtrack rejected by libopenmpt");

        const std::int32_t rawChannels = mod_->get_num_channels();
        if (rawChannels <= 0 || rawChannels > 128)
            return makeError(ErrorCode::BadHeader, "invalid module channel count");
        const auto totalChannels = static_cast<std::uint16_t>(rawChannels);

        initialMuted_.assign(totalChannels, false);
        if (interactive_) {
            for (std::uint16_t c = 0; c < totalChannels; ++c) {
                try {
                    initialMuted_[c] = interactive_->get_channel_mute_status(static_cast<std::int32_t>(c));
                } catch (...) {
                    initialMuted_[c] = false;
                }
            }
        }

        subInfo_ = mh.subtracks[cfg_.subtrack];
        tl_ = computeModuleTimeline(subInfo_, cfg_.loopCount, cfg_.sampleRate, cfg_.fadeMs,
                                    cfg_.nonLoopEnd, cfg_.endSilenceMs, cfg_.defaultTrackSeconds);

        TrackInfo info;
        info.format = mh.formatLabel.empty() ? "MOD" : mh.formatLabel;
        info.introFrames = tl_.introFrames;
        info.loopFrames = tl_.loopFrames;
        info.totalFrames = tl_.onePassFrames;
        info.tags = mh.tags;
        if (!subInfo_.title.empty()) {
            info.tags.trackEn = subInfo_.title;
            info.tags.present = true;
        }
        info.warnings = std::move(mh.warnings);

        const std::string baseDevName = !mh.tags.systemEn.empty() ? mh.tags.systemEn : info.format;
        const std::uint16_t devCount = static_cast<std::uint16_t>(
            (totalChannels + kChannelsPerDevice - 1u) / kChannelsPerDevice);

        devs_.reserve(devCount);
        info.layout.devices.reserve(devCount);
        info.layout.channels.reserve(totalChannels);

        for (std::uint16_t di = 0; di < devCount; ++di) {
            const std::uint16_t first = static_cast<std::uint16_t>(di * kChannelsPerDevice);
            const std::uint16_t count = std::min<std::uint16_t>(
                kChannelsPerDevice, static_cast<std::uint16_t>(totalChannels - first));

            DeviceDesc dd;
            dd.id = di;
            dd.type = ChipType::Unknown;
            dd.instance = static_cast<std::uint8_t>(di);
            dd.name = devCount > 1 ? (baseDevName + " #" + std::to_string(di + 1u)) : baseDevName;
            dd.channelCount = count;
            dd.mainChannelCount = count;
            dd.hasLinked = false;
            dd.channelNames.reserve(count);
            for (std::uint16_t c = 0; c < count; ++c) {
                dd.channelNames.push_back("Ch " + std::to_string(static_cast<unsigned>(first + c) + 1u));
                info.layout.channels.push_back(ChannelRef{di, c});
            }
            info.layout.devices.push_back(std::move(dd));

            DevSlice ds;
            ds.firstChannel = first;
            ds.channelCount = count;
            devs_.push_back(ds);
        }

        return info;
    }

    NullStreambuf nullBuf_;
    std::ostream nullLog_;
    DecoderConfig cfg_;
    std::unique_ptr<openmpt::module_ext> mod_;
    openmpt::ext::interactive* interactive_ = nullptr;
    std::vector<DevSlice> devs_;
    std::vector<bool> initialMuted_;
    format::GmeSubtrackInfo subInfo_;
    PlaybackTimeline tl_;
    std::string lastError_;
    SampleTime pos_ = 0;
    bool started_ = false;
    bool ended_ = false;
};

} // namespace

std::unique_ptr<IDecoder> makeMptDecoder()
{
    return std::make_unique<MptDecoder>();
}

} // namespace vgmplay::engine
