// vgmplay - engine: VgmDecoder (IDecoder) na PlayerA + TapVgmPlayer. Patrz ADR 0002.
// WATEK: wszystko wylacznie z watku silnika. Granica wyjatkow: std::bad_alloc/std::exception
// z libvgm lapane tu i zamieniane na Result/ended.
#include "vgmplay/vgm_decoder.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>

#include "chip_map.hpp"
#include "tap_vgm_player.hpp"
#include "vgmplay/format.hpp"
#include "vgmplay/timeline.hpp"

namespace vgmplay::engine {
namespace {

using detail::TapVgmPlayer;

constexpr std::uint32_t kMinRate = 8000;
constexpr std::uint32_t kMaxRate = 768000;
constexpr float kInvInt32 = 1.0f / 2147483648.0f;
// Wewnetrzny zapas dynamiki w PlayerA (-18 dB) dla ukladow z duzym offsetem stalym (NES DPCM)
// lub dodatnim volumeModifier (volGain > 1.0): SampleConv_toS32 w libvgm tnie do [-1, +1]
// przed naszym DC blockerem, co obcinalo pozostale kanaly jeszcze wewnatrz PlayerA.
constexpr INT32 kPlayerHeadroomVol = 0x2000; // 1/8 w 16.16 fixed point
constexpr float kHeadroomScale = 8.0f;

// Pierscien ostatnich komunikatow libvgm: staly rozmiar, bez alokacji (callback leci synchronicznie
// z wnetrza Render/Seek).
struct LogRing {
    static constexpr std::size_t kCount = 8;
    static constexpr std::size_t kLen = 160;
    char msg[kCount][kLen] = {};
    std::size_t next = 0;
    std::size_t total = 0;

    void add(const char* tag, const char* text) noexcept
    {
        char* dst = msg[next % kCount];
        std::snprintf(dst, kLen, "%s: %s", tag ? tag : "player", text ? text : "");
        // zdejmij konczacy znak nowej linii
        for (std::size_t i = std::strlen(dst); i > 0 && (dst[i - 1] == '\n' || dst[i - 1] == '\r'); --i)
            dst[i - 1] = '\0';
        ++next;
        ++total;
    }
    [[nodiscard]] std::string tail(std::size_t n = 3) const
    {
        std::string s;
        const std::size_t have = std::min(total, kCount);
        const std::size_t take = std::min(n, have);
        for (std::size_t k = take; k > 0; --k) {
            if (!s.empty()) s += " | ";
            s += msg[(next - k) % kCount];
        }
        return s;
    }
};

struct DevRef {
    std::uint8_t devId = 0;
    std::uint8_t instance = 0;
    std::uint16_t mainChannels = 0;
    std::uint16_t linkedChannels = 0;
    std::uint8_t opl3FourOp = 0; // YMF262: pary 4-op uzyte w utworze (StreamReport::opl3FourOp)
    unsigned muteSup = 0;        // bit 0 = SetMuteMask w rdzeniu glownym, bit 1 = w polaczonym
    MuteMask mask{};             // ostatnio ustawiona maska (do ponownego zastosowania po zmianie zamrozenia)
    bool frozen = false;         // E1.5: Render pomija emulacje (muteOpts.disable) - tylko kopie kanalowe
};

[[nodiscard]] bool coreHasSetMuteMask(const DEV_DECL* decl, UINT32 coreFcc) noexcept
{
    if (!decl || coreFcc == 0) return false;
    for (const DEV_DEF* const* c = decl->cores; *c; ++c) {
        if ((*c)->coreID == coreFcc) return (*c)->SetMuteMask != nullptr;
    }
    return false;
}

class VgmDecoder final : public IDecoder {
public:
    VgmDecoder() = default;
    ~VgmDecoder() override { closeImpl(); }

    Result<TrackInfo> open(std::span<const std::uint8_t> raw, const DecoderConfig& cfg) override
    {
        closeImpl();
        try {
            return openImpl(raw, cfg);
        } catch (const std::bad_alloc&) {
            closeImpl();
            return makeError(ErrorCode::OutOfMemory, "out of memory while opening track");
        } catch (const std::exception& e) {
            closeImpl();
            return makeError(ErrorCode::DecoderFailure, std::string("exception in libvgm: ") + e.what());
        }
    }

    Result<void> start() override
    {
        if (!pa_) return makeError(ErrorCode::InvalidArgument, "start() before open()");
        try {
            if (started_) return {};
            const UINT8 r = pa_->Start();
            romBuf_.clear();          // libvgm skopiowal ROM w Start() - nie trzymamy drugiej kopii
            romBuf_.shrink_to_fit();
            if (r >= 0x80) return makeError(ErrorCode::DecoderFailure, "PlayerA::Start failed");
            started_ = true;
            // Uklady, ktorych rdzen nie wystartowal, libvgm pomija po cichu - tu to bledem.
            if (tap_) {
                if (tap_->startedDeviceCount() != devs_.size()) {
                    return makeError(ErrorCode::DecoderFailure,
                                     "some chip cores failed to start: " + log_.tail());
                }
                for (DevRef& ref : devs_) ref.muteSup = tap_->muteSupport(ref.devId, ref.instance);
            } else if (plr_) {
                std::vector<PLR_DEV_INFO> live;
                if (plr_->GetSongDeviceInfo(live) >= 0x80)
                    return makeError(ErrorCode::DecoderFailure, "GetSongDeviceInfo after Start() failed");
                std::size_t startedMain = 0;
                std::size_t devIdx = 0;
                for (std::size_t i = 0; i < live.size(); ++i) {
                    const PLR_DEV_INFO& d = live[i];
                    if (d.parentIdx != static_cast<UINT32>(-1)) continue;
                    if (!d.devDecl || !d.devDecl->cores[0]) continue;
                    if (d.core != 0) ++startedMain;
                    if (devIdx < devs_.size()) {
                        unsigned sup = coreHasSetMuteMask(d.devDecl, d.core) ? 1u : 0u;
                        for (std::size_t j = 0; j < live.size(); ++j) {
                            if (live[j].parentIdx == i) {
                                if (coreHasSetMuteMask(live[j].devDecl, live[j].core)) sup |= 2u;
                                break;
                            }
                        }
                        devs_[devIdx].muteSup = sup;
                        ++devIdx;
                    }
                }
                if (startedMain != devs_.size()) {
                    return makeError(ErrorCode::DecoderFailure,
                                     "some chip cores failed to start: " + log_.tail());
                }
            }
            // Maski mute zawsze od zera (opcje urzadzen libvgm zyja dluzej niz utwor).
            for (std::size_t i = 0; i < devs_.size(); ++i) { devs_[i].frozen = false; applyMute(i, MuteMask{}); }
            // Dummy-render: poczatkowe bloki danych (0x67) ladowane tu, nie w czasie rzeczywistym.
            (void)pa_->Render(0, nullptr);
            pos_ = pa_->GetCurPos(PLAYPOS_SAMPLE);
            ended_ = false;
            fadeRequested_ = false;
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in start()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in libvgm: ") + e.what());
        }
    }

    RenderResult render(float* out, std::uint32_t maxFrames, ScopeBlock* scope) override
    {
        RenderResult res;
        if (!started_ || ended_ || !out || maxFrames == 0) {
            res.ended = ended_;
            return res;
        }
        const std::uint32_t frames = std::min(maxFrames, cfg_.maxBlockFrames);
        try {
            // Tryb "wyciszenie na koncu utworu bez petli" (opcja; domyslnie wylaczony).
            if (nonLoopFade_ && !fadeRequested_ && pos_ + frames >= fadeStartNonLoop_) {
                (void)pa_->FadeOut();
                fadeRequested_ = true;
            }
            const UINT32 bytes = pa_->Render(frames * 8u, scratch_.data());
            const std::uint32_t n = std::min<std::uint32_t>(bytes / 8u, frames);
            const std::int32_t* s = scratch_.data();
            for (std::uint32_t i = 0; i < n; ++i) {
                const float l = static_cast<float>(s[2 * i + 0]) * (kInvInt32 * headroomComp_);
                const float r = static_cast<float>(s[2 * i + 1]) * (kInvInt32 * headroomComp_);
                out[2 * i + 0] = l;
                out[2 * i + 1] = r;
                if (scope) {
                    scope->masterL[i] = l;
                    scope->masterR[i] = r;
                }
            }
            if (scope) {
                scope->frames = n;
                scope->extraStreamCount = 0;
            }
            pos_ += n;
            res.frames = n;
            if (pa_->GetState() & PLAYSTATE_FIN) {
                ended_ = true;
                res.ended = true;
            }
        } catch (const std::bad_alloc&) {
            ended_ = true;
            res.ended = true;
            lastError_ = "out of memory in render()";
        } catch (const std::exception& e) {
            ended_ = true;
            res.ended = true;
            lastError_ = std::string("exception in libvgm: ") + e.what();
        }
        return res;
    }

    Result<void> seek(SampleTime frame) override
    {
        if (!started_) return makeError(ErrorCode::InvalidArgument, "seek() before start()");
        try {
            const UINT32 target = static_cast<UINT32>(
                std::min<SampleTime>(frame, std::numeric_limits<UINT32>::max()));
            const UINT8 r = pa_->Seek(PLAYPOS_SAMPLE, target);
            if (r >= 0x80) return makeError(ErrorCode::DecoderFailure, "PlayerA::Seek failed");
            for (std::size_t i = 0; i < devs_.size(); ++i) applyMute(i, devs_[i].mask);
            pos_ = pa_->GetCurPos(PLAYPOS_SAMPLE);
            ended_ = (pa_->GetState() & PLAYSTATE_FIN) != 0;
            fadeRequested_ = nonLoopFade_ && pos_ >= fadeStartNonLoop_;
            return {};
        } catch (const std::bad_alloc&) {
            return makeError(ErrorCode::OutOfMemory, "out of memory in seek()");
        } catch (const std::exception& e) {
            return makeError(ErrorCode::DecoderFailure, std::string("exception in libvgm: ") + e.what());
        }
    }

    void fadeOut() override
    {
        if (pa_ && started_) (void)pa_->FadeOut();
    }

    void setMute(DeviceId device, MuteMask mask) override
    {
        if (!pa_ || device >= devs_.size()) return;
        applyMute(device, mask);
    }

    bool channelIsolatable(DeviceId device, std::uint16_t channel) const override
    {
        if (!started_ || !plr_ || device >= devs_.size() || channel >= 32) return false;
        const DevRef& r = devs_[device];
        const unsigned sup = r.muteSup;
        if (channel < r.mainChannels) return (sup & 1u) != 0;
        if (channel < r.mainChannels + r.linkedChannels) {
            return (sup & 2u) != 0 && channel - r.mainChannels < 32;
        }
        return false;
    }

    void setDeviceFrozen(DeviceId device, bool frozen) override
    {
        if (!pa_ || device >= devs_.size()) return;
        devs_[device].frozen = frozen;
        applyMute(device, devs_[device].mask);
    }

    SampleTime positionFrames() const override { return pos_; }
    const ChipStateSnapshot* chipState() const override { return nullptr; }

    std::vector<CoreInfo> availableCores(ChipType type) const override
    {
        std::vector<CoreInfo> out;
        std::uint8_t devId = 0;
        if (!detail::chipTypeToDevId(type, devId)) return out;
        const DEV_DECL* decl = SndEmu_GetDevDecl(devId, nullptr, 0);
        if (!decl) return out;
        for (const DEV_DEF* const* c = decl->cores; *c; ++c) {
            CoreInfo ci;
            ci.coreId = (*c)->coreID;
            ci.name = (*c)->name ? (*c)->name : "";
            ci.author = (*c)->author ? (*c)->author : "";
            out.push_back(std::move(ci));
        }
        return out;
    }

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
        // Kolejnosc: PlayerA (Stop + UnloadFile) przed DataLoader_Deinit - VGMPlayer trzyma
        // wskaznik do danych DataLoadera do UnloadFile().
        try { pa_.reset(); } catch (...) {}
        tap_ = nullptr;
        plr_ = nullptr;
        if (dl_) { DataLoader_Deinit(dl_); dl_ = nullptr; }
        devs_.clear();
        scratch_.clear();
        scratch_.shrink_to_fit();
        romBuf_.clear();
        romBuf_.shrink_to_fit();
        started_ = false;
        ended_ = false;
        pos_ = 0;
        fadeRequested_ = false;
        nonLoopFade_ = false;
        headroomComp_ = 1.0f;
        lastError_.clear();
    }

    void applyMute(std::size_t idx, const MuteMask& m)
    {
        devs_[idx].mask = m;
        PLR_MUTE_OPTS mo{};
        // chnMute, nie "disable" (zamrazanie emulacji) - ADR pkt 4a; "disable" (bity 0/1 = glowny/polaczony)
        // tylko na zadanie dla kopii kanalowych (setDeviceFrozen, E1.5).
        mo.disable = devs_[idx].frozen ? 0x03 : 0x00;
        mo.chnMute[0] = linkFourOpPairs(m.main, devs_[idx].opl3FourOp);
        mo.chnMute[1] = m.linked;
        if (plr_) (void)plr_->SetDeviceMuting(PLR_DEV_ID(devs_[idx].devId, devs_[idx].instance), mo);
    }

    // OPL3 4-op: dzwiek pary wychodzi przez kanal drugiej polowki (4..6, 13..15), a nuta jest na
    // pierwszej (1..3, 10..12). Druga polowka dziedziczy wyciszenie pierwszej: MUTE/SOLO pierwszego
    // kanalu obejmuje cala pare, oscyloskop pierwszego kanalu pokazuje cala pare, a drugiego - cisze.
    [[nodiscard]] static std::uint32_t linkFourOpPairs(std::uint32_t mute, std::uint8_t pairs) noexcept
    {
        for (unsigned k = 0; k < 6; ++k) {
            if (!((pairs >> k) & 1u)) continue;
            const unsigned a = k < 3 ? k : 9 + (k - 3), b = a + 3;
            mute = (mute & ~(1u << b)) | (((mute >> a) & 1u) << b);
        }
        return mute;
    }

    // libvgm prosi o zewnetrzny ROM (dzis tylko yrw801.rom dla OPL4) przy Start(). Tylko ta jedna nazwa,
    // tylko z katalogow DecoderConfig::romDirs, maks. 4 MB; bufor zyje w dekoderze (MemoryLoader go nie kopiuje,
    // libvgm kopiuje dane i zwalnia loader od razu).
    static constexpr const char* kOpl4Rom = "yrw801.rom";
    static constexpr std::uintmax_t kMaxRomBytes = 4u << 20;

    [[nodiscard]] static std::filesystem::path findRom(const std::vector<std::filesystem::path>& dirs, const char* name)
    {
        for (const auto& d : dirs) {
            if (d.empty()) continue;
            std::error_code ec;
            const std::filesystem::path p = d / name;
            if (!std::filesystem::is_regular_file(p, ec)) continue;
            const std::uintmax_t n = std::filesystem::file_size(p, ec);
            if (!ec && n > 0 && n <= kMaxRomBytes) return p;
        }
        return {};
    }

    static DATA_LOADER* fileRequest(void* userParam, PlayerBase* /*player*/, const char* fileName)
    {
        auto* self = static_cast<VgmDecoder*>(userParam);
        if (!fileName || std::strcmp(fileName, kOpl4Rom) != 0) return nullptr;
        const std::filesystem::path p = findRom(self->cfg_.romDirs, kOpl4Rom);
        if (p.empty()) return nullptr;
        try {
            std::ifstream in(p, std::ios::binary);
            std::vector<std::uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (!in.good() && !in.eof()) return nullptr;
            if (buf.empty() || buf.size() > kMaxRomBytes) return nullptr;
            self->romBuf_ = std::move(buf);
        } catch (...) {
            return nullptr;
        }
        DATA_LOADER* dl = MemoryLoader_Init(self->romBuf_.data(), static_cast<UINT32>(self->romBuf_.size()));
        if (!dl) return nullptr;
        if (DataLoader_Load(dl) != 0) { DataLoader_Deinit(dl); return nullptr; }
        return dl;
    }

    static void logCallback(void* userParam, PlayerBase* /*player*/, UINT8 level, UINT8 /*srcType*/,
                            const char* srcTag, const char* message)
    {
        if (level > PLRLOG_WARN) return;
        static_cast<VgmDecoder*>(userParam)->log_.add(srcTag, message);
    }

    Result<TrackInfo> openImpl(std::span<const std::uint8_t> raw, const DecoderConfig& cfg)
    {
        if (cfg.sampleRate < kMinRate || cfg.sampleRate > kMaxRate)
            return makeError(ErrorCode::InvalidArgument, "unsupported output sample rate");

        const auto detected = format::identifyTrackFormat(raw);
        const bool isExtra = detected && format::isLibvgmExtraFormat(*detected);
        if (!isExtra) {
            if (raw.size() < 0x38)
                return makeError(ErrorCode::Truncated, "VGM data shorter than the minimal header");
            if (std::memcmp(raw.data(), "Vgm ", 4) != 0)
                return makeError(ErrorCode::BadSignature, "missing \"Vgm \" signature", 0);
        }
        if (raw.size() > std::numeric_limits<UINT32>::max() - format::kParserPadding)
            return makeError(ErrorCode::TooLarge, "track data too large");

        format::HeaderInfo vhdr;
        format::StreamReport scan;
        TrackInfo info;
        ByteBuffer extraUnpacked;
        std::span<const std::uint8_t> activeRaw = raw;

        cfg_ = cfg;
        if (cfg_.maxBlockFrames == 0 || cfg_.maxBlockFrames > kMaxBlockFrames)
            cfg_.maxBlockFrames = kMaxBlockFrames;
        log_ = LogRing{};

        if (isExtra) {
            auto exRes = format::parseLibvgmExtra(raw);
            if (!exRes) return exRes.error();
            format::LibvgmExtraInfo ex = std::move(exRes).value();
            vhdr = std::move(ex.header);
            scan = std::move(ex.stream);
            info.format = std::string(format::trackFormatName(ex.format));
            info.versionBcd = vhdr.versionBcd;
            info.tags = std::move(ex.tags);
            info.warnings = vhdr.warnings;
            info.warnings.insert(info.warnings.end(), scan.warnings.begin(), scan.warnings.end());
            if (!ex.unpackedGym.empty()) {
                extraUnpacked = std::move(ex.unpackedGym);
                activeRaw = extraUnpacked;
            }
            if (activeRaw.size() > std::numeric_limits<UINT32>::max() - format::kParserPadding)
                return makeError(ErrorCode::TooLarge, "decompressed track data too large");
        } else {
            // Obrona w glebi (ADR 0002 pkt 8): powtarzamy kontrole naglowka i pre-skan strumienia komend.
            auto hdrRes = format::parseVgmHeader(raw);
            if (!hdrRes) return hdrRes.error();
            vhdr = std::move(hdrRes).value();
            auto scanRes = format::validateCommandStream(raw, vhdr);
            if (!scanRes) return scanRes.error();
            scan = std::move(scanRes).value();

            info.format = "VGM";
            info.warnings = vhdr.warnings;
            info.warnings.insert(info.warnings.end(), scan.warnings.begin(), scan.warnings.end());
            if (auto g = format::parseGd3(raw, vhdr); g) {
                info.tags = std::move(g).value();
                if (info.tags.truncated) info.warnings.push_back({WarningCode::TagTruncated, vhdr.gd3Offset, "GD3 field truncated"});
                if (info.tags.sanitized) info.warnings.push_back({WarningCode::TagSanitized, vhdr.gd3Offset, "GD3 text sanitized"});
            } else {
                info.warnings.push_back({WarningCode::Gd3Invalid, g.error().byteOffset, "GD3 tag invalid: " + g.error().message});
            }
        }

        pa_ = std::make_unique<PlayerA>();
        if (!isExtra) {
            tap_ = new TapVgmPlayer();
            plr_ = tap_;
        } else if (*detected == format::TrackFormat::S98) {
            plr_ = new S98Player();
        } else if (*detected == format::TrackFormat::Dro) {
            plr_ = new DROPlayer();
        } else {
            plr_ = new GYMPlayer();
        }
        pa_->RegisterPlayerEngine(plr_);               // PlayerA przejmuje wlasnosc
        if (pa_->SetOutputSettings(cfg_.sampleRate, 2, 32, cfg_.maxBlockFrames) != 0)
            return makeError(ErrorCode::Internal, "PlayerA::SetOutputSettings rejected");
        pa_->SetLogCallback(&VgmDecoder::logCallback, this);
        pa_->SetFileReqCallback(&VgmDecoder::fileRequest, this);

        // Kopia z dopelnieniem zerami (alokacja ma kParserPadding zapasu; dla S98/DRO/GYM dlugosc logiczna
        // MemoryLoadera musi byc dokladnie activeRaw.size(), bo DRO/GYM koncza na DataLoader_GetSize).
        {
            std::vector<std::uint8_t> padded;
            padded.reserve(activeRaw.size() + format::kParserPadding);
            padded.assign(activeRaw.begin(), activeRaw.end());
            padded.resize(activeRaw.size() + format::kParserPadding, 0);
            UINT32 loaderLen = static_cast<UINT32>(padded.size());
            if (!isExtra) {
                format::applyLibvgmPatches(std::span<std::uint8_t>(padded.data(), activeRaw.size()), vhdr, scan);
            } else {
                loaderLen = static_cast<UINT32>(activeRaw.size());
            }
            dl_ = MemoryLoader_Init(padded.data(), loaderLen);
            if (!dl_) return makeError(ErrorCode::OutOfMemory, "MemoryLoader_Init failed");
            if (DataLoader_Load(dl_) != 0)
                return makeError(ErrorCode::Io, "DataLoader_Load failed");
        }
        const UINT8 lr = pa_->LoadFile(dl_);
        if (lr >= 0x80) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "libvgm rejected the file (code 0x%02X)", lr);
            return makeError(lr == 0xF0 ? ErrorCode::BadSignature : ErrorCode::BadHeader,
                             std::string(buf) + (log_.total ? ": " + log_.tail() : ""));
        }

        bool hasLoop = vhdr.hasLoop() && !scan.loopDisabled;
        std::int32_t songVolGain = 0x10000;
        if (tap_) {
            const VGM_HEADER* hdr = tap_->GetFileHeader();
            hasLoop = hdr->loopOfs != 0;
            info.versionBcd = hdr->fileVer;
            PLR_SONG_INFO song{};
            if (plr_->GetSongInfo(song) == 0) songVolGain = song.volGain;
        } else {
            PLR_SONG_INFO song{};
            if (plr_->GetSongInfo(song) == 0) {
                hasLoop = hasLoop && (song.loopTick != static_cast<UINT32>(-1));
                songVolGain = song.volGain;
            }
        }

        // Konfiguracja petli/wyciszenia/ciszy.
        PlayerA::Config pc = pa_->GetConfiguration();
        pc.loopCount = tap_ ? tap_->GetModifiedLoopCount(cfg_.loopCount) : cfg_.loopCount;
        pc.fadeSmpls = static_cast<UINT32>(static_cast<std::uint64_t>(cfg_.sampleRate) * cfg_.fadeMs / 1000u);
        // Cisza koncowa tylko dla utworow bez petli (po wyciszeniu petli konczymy od razu).
        const bool nonLoopStop = !hasLoop && cfg_.nonLoopEnd == NonLoopEnd::Stop;
        pc.endSilenceSmpls = nonLoopStop
            ? static_cast<UINT32>(static_cast<std::uint64_t>(cfg_.sampleRate) * cfg_.endSilenceMs / 1000u)
            : 0u;
        pa_->SetConfiguration(pc);

        // Czasy z WLASNEGO skanu strumienia (nie z naglowka, ktory moze klamac).
        info.totalFrames = ticksToFrames(scan.totalSamples, cfg_.sampleRate);
        if (hasLoop && vhdr.hasLoop() && !scan.loopDisabled && scan.loopStartSample < scan.totalSamples) {
            info.introFrames = ticksToFrames(scan.loopStartSample, cfg_.sampleRate);
            info.loopFrames = info.totalFrames - std::min(info.introFrames, info.totalFrames);
        } else {
            info.introFrames = info.totalFrames;
        }
        nonLoopFade_ = !hasLoop && cfg_.nonLoopEnd == NonLoopEnd::FadeOut;
        const std::uint64_t fadeFrames = static_cast<std::uint64_t>(pc.fadeSmpls);
        fadeStartNonLoop_ = info.totalFrames > fadeFrames ? info.totalFrames - fadeFrames : 0;

        // Uklady, rdzenie, kanaly.
        if (auto r = buildLayoutAndCores(info, scan); !r.ok()) return r.error();

        bool needsHeadroom = songVolGain > 0x18000; // > 1.5x (+3.5 dB) z naglowka VGM
        for (const DevRef& d : devs_) {
            if (d.devId == DEVID_NES_APU) { needsHeadroom = true; break; }
        }
        headroomComp_ = needsHeadroom ? kHeadroomScale : 1.0f;
        if (needsHeadroom) {
            pc.masterVol = kPlayerHeadroomVol;
            pa_->SetConfiguration(pc);
        }

        scratch_.assign(static_cast<std::size_t>(cfg_.maxBlockFrames) * 2u, 0);
        return info;
    }

    // Wyznacza layout i ustawia emuCore wg polityki (przed Start - opcje czytane przy Start).
    Result<void> buildLayoutAndCores(TrackInfo& info, const format::StreamReport& scan)
    {
        bool romWarned = false;   // RomMissing raz na utwor (dwa OPL4 = jedno ostrzezenie)
        std::vector<PLR_DEV_INFO> list;
        if (!plr_ || plr_->GetSongDeviceInfo(list) >= 0x80)
            return makeError(ErrorCode::Internal, "GetSongDeviceInfo failed");

        alignas(8) std::uint8_t dummyCfg[256] = {};   // dla ukladow polaczonych (devCfg == NULL przed Start)

        for (std::size_t i = 0; i < list.size(); ++i) {
            const PLR_DEV_INFO& d = list[i];
            if (d.parentIdx != static_cast<UINT32>(-1)) continue;       // polaczone dolaczamy do rodzica
            if (!d.devDecl || !d.devCfg)
                return makeError(ErrorCode::DecoderFailure, "chip without a built-in device declaration");

            const std::uint8_t devId = static_cast<std::uint8_t>(d.type);
            const std::uint8_t inst = static_cast<std::uint8_t>(d.instance);
            const ChipType ctype = detail::devIdToChipType(devId, d.devCfg->flags);
            if (!d.devDecl->cores[0]) {
                // Deklaracja bez rdzeni (np. ES5506 - zaslepka libvgm): uklad bedzie niemy.
                info.warnings.push_back(Warning{WarningCode::Other, kNoOffset,
                    std::string("chip type ") + std::to_string(static_cast<unsigned>(ctype)) +
                    " has no emulation core in this build; it will be silent"});
                continue;
            }

            if (ctype == ChipType::YMF278B && !romWarned && findRom(cfg_.romDirs, kOpl4Rom).empty()) {
                info.warnings.push_back(Warning{WarningCode::RomMissing, kNoOffset,
                    "OPL4 sample ROM yrw801.rom not found; instruments from the ROM may be silent"});
                romWarned = true;
            }

            DevRef ref;
            ref.devId = devId;
            ref.instance = inst;
            if (ctype == ChipType::YMF262 && inst < 2) ref.opl3FourOp = scan.opl3FourOp[inst];

            DeviceDesc dd;
            dd.id = static_cast<DeviceId>(info.layout.devices.size());
            dd.type = ctype;
            dd.instance = inst;

            // Nazwa: "YM2612" lub "YM2612 #2" przy dwoch ukladach tego samego typu.
            const char* sname = SndEmu_GetDevName(devId, 0x00, d.devCfg);
            dd.name = sname ? sname : "?";
            std::size_t sameType = 0;
            for (const PLR_DEV_INFO& o : list)
                if (o.parentIdx == static_cast<UINT32>(-1) && o.type == d.type) ++sameType;
            if (sameType > 1) dd.name += " #" + std::to_string(inst + 1);

            // Kanaly ukladu glownego.
            appendChannels(dd, d.devDecl, d.devCfg, "");
            ref.mainChannels = static_cast<std::uint16_t>(dd.channelNames.size());

            // Kanaly ukladow polaczonych (maks. jeden liczy sie w maskach libvgm).
            PLR_DEV_OPTS opts{};
            bool haveLinked = false;
            std::uint8_t linkedDevId = 0;
            for (std::size_t j = 0; j < list.size(); ++j) {
                if (list[j].parentIdx != i || haveLinked) continue;
                const PLR_DEV_INFO& l = list[j];
                if (!l.devDecl) continue;
                haveLinked = true;
                linkedDevId = static_cast<std::uint8_t>(l.type);
                const DEV_GEN_CFG* lcfg = l.devCfg ? l.devCfg : reinterpret_cast<const DEV_GEN_CFG*>(dummyCfg);
                const std::size_t before = dd.channelNames.size();
                appendChannels(dd, l.devDecl, lcfg, std::string(SndEmu_GetDevName(linkedDevId, 0, lcfg)) + " ");
                ref.linkedChannels = static_cast<std::uint16_t>(dd.channelNames.size() - before);
            }
            dd.hasLinked = haveLinked;
            dd.mainChannelCount = ref.mainChannels;
            dd.channelCount = static_cast<std::uint16_t>(dd.channelNames.size());

            // Wybor rdzenia: wybor uzytkownika (jesli skompilowany) > polityka vgmplay > domyslny libvgm.
            std::uint32_t mainCore = 0;
            for (const CoreChoice& c : cfg_.cores) {
                if (c.type != ctype || c.instance != inst || c.coreId == 0) continue;
                if (detail::coreAvailable(devId, c.coreId)) {
                    mainCore = c.coreId;
                } else {
                    info.warnings.push_back(Warning{WarningCode::Other, kNoOffset,
                        "requested core " + detail::fccToString(c.coreId) + " is not available for " +
                        dd.name + "; using default"});
                }
                break;
            }
            const detail::CorePreference pref = detail::defaultCorePreference(devId);
            if (mainCore == 0 && !pref.main.empty()) mainCore = detail::firstAvailable(devId, pref.main);
            std::uint32_t linkedCore = 0;
            if (haveLinked && !pref.linked.empty()) {
                linkedCore = detail::firstAvailable(linkedDevId, pref.linked);
                if (linkedCore == 0)
                    info.warnings.push_back(Warning{WarningCode::Other, kNoOffset,
                        "no allowed core for the linked device of " + dd.name});
            }
            dd.coreId = mainCore ? mainCore : detail::libDefaultCore(devId);

            if (mainCore != 0 || linkedCore != 0 || devId == DEVID_NES_APU) {
                const UINT32 id = PLR_DEV_ID(devId, inst);
                if (plr_->GetDeviceOptions(id, opts) == 0) {
                    if (mainCore) opts.emuCore[0] = mainCore;
                    if (linkedCore) opts.emuCore[1] = linkedCore;
                    // NES APU: wylacz nieliniowy mikser (bit 1 = OPT_NONLINEAR_MIXER), ktory tlumi Square 1/2
                    // do ~55% wzgledem Triangle; w trybie liniowym MAME Square 1/2 = 100%, Triangle = 75%.
                    if (devId == DEVID_NES_APU) opts.coreOpts &= ~0x02u;
                    (void)plr_->SetDeviceOptions(id, opts);
                }
            }

            info.layout.devices.push_back(std::move(dd));
            devs_.push_back(ref);
        }

        for (std::size_t di = 0; di < info.layout.devices.size(); ++di) {
            for (std::uint16_t c = 0; c < info.layout.devices[di].channelCount; ++c)
                info.layout.channels.push_back(ChannelRef{static_cast<DeviceId>(di), c});
        }
        return {};
    }

    static void appendChannels(DeviceDesc& dd, const DEV_DECL* decl, const DEV_GEN_CFG* cfg,
                               const std::string& prefix)
    {
        const std::uint16_t n = decl->channelCount ? decl->channelCount(cfg) : 0;
        const char** names = decl->channelNames ? decl->channelNames(cfg) : nullptr;
        for (std::uint16_t c = 0; c < n; ++c) {
            std::string nm = (names && names[c]) ? std::string(names[c]) : ("Ch " + std::to_string(c + 1));
            dd.channelNames.push_back(prefix + nm);
        }
    }

    DecoderConfig cfg_;
    std::unique_ptr<PlayerA> pa_;
    TapVgmPlayer* tap_ = nullptr;          // nie-null tylko dla VGM (wlasnosc PlayerA)
    PlayerBase* plr_ = nullptr;            // aktywny silnik PlayerA (VGM / S98 / DRO / GYM)
    DATA_LOADER* dl_ = nullptr;
    std::vector<DevRef> devs_;
    std::vector<std::int32_t> scratch_;
    std::vector<std::uint8_t> romBuf_;   // yrw801.rom na czas Start() (fileRequest)
    LogRing log_;
    std::string lastError_;
    SampleTime pos_ = 0;
    bool started_ = false;
    bool ended_ = false;
    bool nonLoopFade_ = false;
    bool fadeRequested_ = false;
    float headroomComp_ = 1.0f;
    std::uint64_t fadeStartNonLoop_ = 0;
};

} // namespace

std::unique_ptr<IDecoder> makeVgmDecoder()
{
    return std::make_unique<VgmDecoder>();
}

} // namespace vgmplay::engine
