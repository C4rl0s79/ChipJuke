// vgmplay - modul chipstate: buildGmePattern (kontrakt: include/vgmplay/chipstate.hpp).
//
// Buduje wzorzec nut, instrumentow i glosnosci dla formatow Game_Music_Emu (NSF, NSFE, SPC, GBS, HES,
// AY, KSS, SAP) bez modyfikowania zrodel submodulu external/game-music-emu.
// Emulacja biegnie w kroku ~4 ms (1/250 s): dla emulatorow Classic_Emu z lekkim buforem krokowym
// (pomijajacym synteze Blip_Synth na kanalach rejestrach), a dla Spc_Emu w natywnym 32 kHz bez
// filtra i resamplera FIR. Po kazdym kroku stan rejestrow/oscylatorow jest probkowany do Recordera.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <gme/gme.h>
#include <gme/Ay_Apu.h>
#include <gme/Ay_Emu.h>
#include <gme/Blip_Buffer.h>
#include <gme/Classic_Emu.h>
#include <gme/Gb_Apu.h>
#include <gme/Gb_Oscs.h>
#include <gme/Gbs_Emu.h>
#include <gme/Gme_File.h>
#include <gme/Hes_Apu.h>
#include <gme/Hes_Emu.h>
#include <gme/Kss_Emu.h>
#include <gme/Kss_Scc_Apu.h>
#include <gme/Multi_Buffer.h>
#include <gme/Music_Emu.h>
#include <gme/Nes_Apu.h>
#include <gme/Nes_Fds_Apu.h>
#include <gme/Nes_Fme7_Apu.h>
#include <gme/Nes_Mmc5_Apu.h>
#include <gme/Nes_Namco_Apu.h>
#include <gme/Nes_Oscs.h>
#include <gme/Nes_Vrc6_Apu.h>
#include <gme/Nes_Vrc7_Apu.h>
#include <gme/Nsf_Emu.h>
#include <gme/Nsfe_Emu.h>
#include <gme/Sap_Apu.h>
#include <gme/Sap_Emu.h>
#include <gme/Sms_Apu.h>
#include <gme/Sms_Oscs.h>
#include <gme/Snes_Spc.h>
#include <gme/Spc_Dsp.h>
#include <gme/Spc_Emu.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "cs_internal.hpp"

namespace vgmplay::chipstate {
namespace {

using namespace detail;

// Dostep do pol prywatnych klas libgme przez jawna konkretyzacje szablonu (ISO C++20 [temp.spec.general]/6:
// jawna konkretyzacja pomija reguly kontroli dostepu bez modyfikowania naglowkow submodulu i bez UB).
namespace rob {

#define VGMPLAY_ROB_FIELD(Func, Class, Type, Member) \
    Type& Func(Class& o) noexcept; \
    Type const& Func(const Class& o) noexcept; \
    template <auto M> struct Func##_Acc { \
        friend Type& Func(Class& o) noexcept { return o.*M; } \
        friend Type const& Func(const Class& o) noexcept { return o.*M; } \
    }; \
    template struct Func##_Acc<&Class::Member>

using Byte16   = unsigned char[16];
using Byte48   = std::uint8_t[48];
using Byte83   = unsigned char[0x53];
using Byte128  = std::uint8_t[0x80];
using Byte144  = unsigned char[0x90];
using HesOsc6  = Hes_Osc[6];
using SmsSq3   = Sms_Square[3];

// Nsf_Emu / Nes_Apu / dodatki
VGMPLAY_ROB_FIELD(nsfNamco, Nsf_Emu, Nes_Namco_Apu*, namco);
VGMPLAY_ROB_FIELD(nsfVrc6,  Nsf_Emu, Nes_Vrc6_Apu*,  vrc6);
VGMPLAY_ROB_FIELD(nsfFme7,  Nsf_Emu, Nes_Fme7_Apu*,  fme7);
VGMPLAY_ROB_FIELD(nsfFds,   Nsf_Emu, Nes_Fds_Apu*,   fds);
VGMPLAY_ROB_FIELD(nsfMmc5,  Nsf_Emu, Nes_Mmc5_Apu*,  mmc5);
VGMPLAY_ROB_FIELD(nsfVrc7,  Nsf_Emu, Nes_Vrc7_Apu*,  vrc7);

VGMPLAY_ROB_FIELD(nesSq1,     Nes_Apu, Nes_Square,   square1);
VGMPLAY_ROB_FIELD(nesSq2,     Nes_Apu, Nes_Square,   square2);
VGMPLAY_ROB_FIELD(nesTri,     Nes_Apu, Nes_Triangle, triangle);
VGMPLAY_ROB_FIELD(nesNoi,     Nes_Apu, Nes_Noise,    noise);
VGMPLAY_ROB_FIELD(nesDmc,     Nes_Apu, Nes_Dmc,      dmc);
VGMPLAY_ROB_FIELD(nesEnables, Nes_Apu, int,          osc_enables);

VGMPLAY_ROB_FIELD(namcoRegs, Nes_Namco_Apu, Byte128,       reg);
VGMPLAY_ROB_FIELD(fdsRegs,   Nes_Fds_Apu,   Byte83,        regs_);
VGMPLAY_ROB_FIELD(vrc7Kon,   Nes_Vrc7_Apu,  std::uint8_t,  kon);

// Spc_Emu / Snes_Spc / Spc_Dsp
VGMPLAY_ROB_FIELD(spcApu,  Spc_Emu,  Snes_Spc, apu);
VGMPLAY_ROB_FIELD(snesDsp, Snes_Spc, Spc_Dsp,  dsp);

const Spc_Dsp::voice_t* dspVoices(const Spc_Dsp& d) noexcept;
std::uint8_t* dspRegs(Spc_Dsp& d) noexcept;
const std::uint8_t* dspRegs(const Spc_Dsp& d) noexcept;
template <auto M>
struct DspStateAcc {
    friend const Spc_Dsp::voice_t* dspVoices(const Spc_Dsp& d) noexcept { return (d.*M).voices; }
    friend std::uint8_t* dspRegs(Spc_Dsp& d) noexcept { return (d.*M).regs; }
    friend const std::uint8_t* dspRegs(const Spc_Dsp& d) noexcept { return (d.*M).regs; }
};
template struct DspStateAcc<&Spc_Dsp::m>;

// Gbs_Emu / Gb_Apu
VGMPLAY_ROB_FIELD(gbsApu, Gbs_Emu, Gb_Apu,    apu);
VGMPLAY_ROB_FIELD(gbSq1,  Gb_Apu,  Gb_Square, square1);
VGMPLAY_ROB_FIELD(gbSq2,  Gb_Apu,  Gb_Square, square2);
VGMPLAY_ROB_FIELD(gbWv,   Gb_Apu,  Gb_Wave,   wave);
VGMPLAY_ROB_FIELD(gbNoi,  Gb_Apu,  Gb_Noise,  noise);
VGMPLAY_ROB_FIELD(gbRegs, Gb_Apu,  Byte48,    regs);

// Hes_Emu / Hes_Apu
VGMPLAY_ROB_FIELD(hesApu,     Hes_Emu, Hes_Apu, apu);
VGMPLAY_ROB_FIELD(hesOscs,    Hes_Apu, HesOsc6, oscs);
VGMPLAY_ROB_FIELD(hesBalance, Hes_Apu, int,     balance);

// Ay_Emu / Ay_Apu
VGMPLAY_ROB_FIELD(ayApu,  Ay_Emu, Ay_Apu, apu);
VGMPLAY_ROB_FIELD(ayRegs, Ay_Apu, Byte16, regs);

// Kss_Emu / Sms_Apu / Scc_Apu
Sms_Apu* kssSmsPsg(const Kss_Emu& e) noexcept;
template <auto M>
struct KssSmsAcc {
    friend Sms_Apu* kssSmsPsg(const Kss_Emu& e) noexcept { return (e.*M).psg; }
};
template struct KssSmsAcc<&Kss_Emu::sms>;

Ay_Apu* kssMsxPsg(const Kss_Emu& e) noexcept;
Scc_Apu* kssMsxScc(const Kss_Emu& e) noexcept;
template <auto M>
struct KssMsxAcc {
    friend Ay_Apu* kssMsxPsg(const Kss_Emu& e) noexcept { return (e.*M).psg; }
    friend Scc_Apu* kssMsxScc(const Kss_Emu& e) noexcept { return (e.*M).scc; }
};
template struct KssMsxAcc<&Kss_Emu::msx>;

VGMPLAY_ROB_FIELD(smsSquares,  Sms_Apu, SmsSq3,    squares);
VGMPLAY_ROB_FIELD(smsNoise,    Sms_Apu, Sms_Noise, noise);
VGMPLAY_ROB_FIELD(smsLoopedFb, Sms_Apu, unsigned,  looped_feedback);
VGMPLAY_ROB_FIELD(sccRegs,     Scc_Apu, Byte144,   regs);

// Sap_Emu / Sap_Apu
VGMPLAY_ROB_FIELD(sapApu1,    Sap_Emu, Sap_Apu,         apu);
VGMPLAY_ROB_FIELD(sapApu2,    Sap_Emu, Sap_Apu,         apu2);
VGMPLAY_ROB_FIELD(sapInfo,    Sap_Emu, Sap_Emu::info_t, info);
VGMPLAY_ROB_FIELD(sapControl, Sap_Apu, int,             control);

std::uint8_t sapOscAudf(const Sap_Apu& a, int i) noexcept;
std::uint8_t sapOscAudc(const Sap_Apu& a, int i) noexcept;
template <auto M>
struct SapOscsAcc {
    friend std::uint8_t sapOscAudf(const Sap_Apu& a, int i) noexcept { return (a.*M)[i].regs[0]; }
    friend std::uint8_t sapOscAudc(const Sap_Apu& a, int i) noexcept { return (a.*M)[i].regs[1]; }
};
template struct SapOscsAcc<&Sap_Apu::oscs>;

#undef VGMPLAY_ROB_FIELD

} // namespace rob

constexpr std::uint32_t kStepSampleRate = 44100;
constexpr int kStepMs = 4; // ~250 Hz probkowania stanu ukladu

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

[[nodiscard]] gme_type_t formatToGmeType(format::TrackFormat fmt) noexcept
{
    switch (fmt) {
    case format::TrackFormat::Nsf:  return gme_nsf_type;
    case format::TrackFormat::Nsfe: return gme_nsfe_type;
    case format::TrackFormat::Spc:  return gme_spc_type;
    case format::TrackFormat::Gbs:  return gme_gbs_type;
    case format::TrackFormat::Hes:  return gme_hes_type;
    case format::TrackFormat::Ay:   return gme_ay_type;
    case format::TrackFormat::Kss:  return gme_kss_type;
    case format::TrackFormat::Sap:  return gme_sap_type;
    case format::TrackFormat::Vgm:
    case format::TrackFormat::Module:
    case format::TrackFormat::S98:
    case format::TrackFormat::Dro:
    case format::TrackFormat::Gym: break;
    }
    return nullptr;
}

[[nodiscard]] std::uint64_t msToVgmTicks(std::uint64_t ms) noexcept
{
    return (ms / 1000ull) * format::kVgmSampleRate + (ms % 1000ull) * format::kVgmSampleRate / 1000ull;
}

// Lekki bufor dla Classic_Emu: wymusza krok emulacji kStepMs (4 ms) na kazde wywolanie play(2, dummy).
// Dla zwyklych kanalow zwraca nullptr (brak kosztu syntezy Blip_Synth); opcjonalnie podlacza Blip_Buffer
// wyłącznie dla kanalu Beeper w ZX Spectrum AY (kanal 3), ktory nie ma rejestru okresu.
class StepBuffer final : public Multi_Buffer {
public:
    explicit StepBuffer(bool enableBeeper) : Multi_Buffer(2), enableBeeper_(enableBeeper) {}

    blargg_err_t set_sample_rate(long rate, int /*msec*/ = blip_default_length) override
    {
        if (enableBeeper_) {
            if (blargg_err_t err = beeper_.set_sample_rate(rate, kStepMs * 4)) return err;
        }
        return Multi_Buffer::set_sample_rate(rate, kStepMs);
    }

    void clock_rate(uint32_t rate) override
    {
        clockRate_ = rate ? rate : 1u;
        if (enableBeeper_) beeper_.clock_rate(rate);
    }

    void bass_freq(int freq) override
    {
        if (enableBeeper_) beeper_.bass_freq(freq);
    }

    void clear() override
    {
        avail_ = 0;
        lastClocks_ = 0;
        if (enableBeeper_) beeper_.clear();
    }

    channel_t channel(int index, int /*type*/) override
    {
        if (enableBeeper_ && index == 3) {
            return channel_t{&beeper_, &beeper_, &beeper_};
        }
        return channel_t{nullptr, nullptr, nullptr};
    }

    void end_frame(blip_time_t clocks) override
    {
        lastClocks_ = clocks;
        avail_ = 2;
        if (enableBeeper_) beeper_.end_frame(clocks);
    }

    long samples_avail() const override { return avail_; }

    long read_samples(blip_sample_t* out, long count) override
    {
        const long n = std::min(count, avail_);
        if (n > 0) {
            std::memset(out, 0, static_cast<std::size_t>(n) * sizeof(blip_sample_t));
            avail_ -= n;
        }
        return n;
    }

    [[nodiscard]] std::uint32_t clockRate() const noexcept { return clockRate_; }
    [[nodiscard]] blip_time_t lastClocks() const noexcept { return lastClocks_; }
    [[nodiscard]] Blip_Buffer& beeperBuffer() noexcept { return beeper_; }

private:
    bool enableBeeper_ = false;
    std::uint32_t clockRate_ = kStepSampleRate;
    blip_time_t lastClocks_ = 0;
    long avail_ = 0;
    Blip_Buffer beeper_;
};

// Wspolna logika dekodowania 3 kanalow AY-3-8910 / YM2149F z tablicy 16 rejestrow.
void sampleAyRegs(Recorder& rec, std::size_t base, const std::uint8_t* r, double ayClock, Tracked (&tr)[3],
                  bool envRetrig = false)
{
    for (int c = 0; c < 3; ++c) {
        const bool toneOn = !(r[7] & (1u << c));
        const bool noiseOn = !(r[7] & (8u << c));
        const std::uint8_t v = r[8 + c];
        const bool env = (v & 0x10) != 0;
        const int amp = v & 0x0F;
        const bool audible = (toneOn || noiseOn) && (env || amp > 0);
        int midi = -1;
        if (toneOn) {
            unsigned p = static_cast<unsigned>(r[2 * c]) | (static_cast<unsigned>(r[2 * c + 1] & 0x0F) << 8);
            if (p == 0) p = 1;
            midi = midiFromHz(ayClock / (16.0 * p));
        } else {
            unsigned p = r[6] & 0x1F;
            if (p == 0) p = 1;
            midi = midiFromHzClamped(ayClock / (16.0 * p));
        }
        const auto inst = static_cast<std::uint8_t>((noiseOn ? 1 : 0) | (env ? 2 : 0) | (toneOn ? 0 : 4));
        const std::uint8_t vol = env ? std::uint8_t{0x40} : scaleVolume(amp, 15);
        emitState(rec, base + static_cast<std::size_t>(c), tr[c], audible, midi, inst, vol,
                  env && envRetrig && audible);
    }
}

// ---------------------------------------------------------------------------------------------
// Sampler dla NSF / NSFE (2A03 + VRC6, Namco 163, FME-7, FDS, MMC5, VRC7).
// ---------------------------------------------------------------------------------------------
struct NsfSampler {
    double clock = 1789772.72727;
    Tracked tr[32];
    int prevSqLen[2] = {};
    int prevSqEnv[2] = {};
    int prevSqPhase[2] = {};
    int prevTriLen = 0;
    int prevNoiLen = 0;
    int prevNoiEnv = 0;
    int prevDmcLen = 0;
    int prevDmcAddr = 0;
    int prevMmc5Len[2] = {};
    int prevMmc5Env[2] = {};
    int prevMmc5Phase[2] = {};
    std::uint8_t prevVrc7Kon = 0;
    InstrumentBank dmcBank;
    InstrumentBank fdsBank;
    InstrumentBank namcoBank;
    InstrumentBank vrc7Bank{16};

    explicit NsfSampler(const Nsf_Emu& emu)
    {
        clock = (emu.header().speed_flags & 1) ? 1662607.0 : 1789772.72727;
    }

    static void clearMarkers(Nes_Apu& apu)
    {
        Nes_Square& sq1 = rob::nesSq1(apu);
        Nes_Square& sq2 = rob::nesSq2(apu);
        Nes_Triangle& tri = rob::nesTri(apu);
        Nes_Noise& noi = rob::nesNoi(apu);
        sq1.reg_written[2] = sq1.reg_written[3] = false;
        sq2.reg_written[2] = sq2.reg_written[3] = false;
        tri.reg_written[2] = tri.reg_written[3] = false;
        noi.reg_written[2] = noi.reg_written[3] = false;
    }

    static void clearBeforeStep(Nsf_Emu& emu)
    {
        clearMarkers(*emu.apu_());
        if (Nes_Mmc5_Apu* mmc5 = rob::nsfMmc5(emu)) {
            clearMarkers(*mmc5);
        }
    }

    void sampleSquare(Recorder& rec, std::size_t ch, const Nes_Square& sq, bool enabled, bool hasSweep,
                      int& prevLen, int& prevEnv, int& prevPhase)
    {
        const int timer = sq.period();
        const bool constVol = (sq.regs[0] & 0x10) != 0;
        const int envVal = sq.reg_written[3] ? 15 : sq.envelope;
        const int v = sq.length_counter == 0 ? 0 : (constVol ? (sq.regs[0] & 15) : envVal);
        bool audible = enabled && v > 0 && timer >= 8;
        if (audible && hasSweep) {
            int offset = timer >> (sq.regs[1] & 7);
            if (sq.regs[1] & 8) offset = 0;
            if (timer + offset >= 0x800) audible = false;
        }
        const bool phaseReset = (sq.phase == Nes_Square::phase_range - 1) &&
                                ((timer + 1) * 2 <= 900 || sq.phase != prevPhase);
        const bool retrig = sq.reg_written[3] || (sq.length_counter > prevLen) ||
                            (!constVol && envVal > prevEnv) || phaseReset;
        prevLen = sq.length_counter;
        prevEnv = envVal;
        prevPhase = sq.phase;

        const int midi = midiFromHz(clock / (16.0 * (timer + 1.0)));
        const auto inst = static_cast<std::uint8_t>(sq.regs[0] >> 6);
        const std::uint8_t vol = scaleVolume(v, 15);
        emitState(rec, ch, tr[ch], audible, midi, inst, vol, retrig && audible);
    }

    void sample(Recorder& rec, Nsf_Emu& emu)
    {
        static constexpr unsigned kNoisePeriod[16] = {
            4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068
        };
        static constexpr unsigned kDmcPeriod[16] = {
            428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54
        };
        static constexpr double kFdsMasterVol[4] = {1.0, 2.0 / 3.0, 0.5, 0.4};

        Nes_Apu& apu = *emu.apu_();
        const int enables = rob::nesEnables(apu);
        Nes_Square& sq1 = rob::nesSq1(apu);
        Nes_Square& sq2 = rob::nesSq2(apu);
        Nes_Triangle& tri = rob::nesTri(apu);
        Nes_Noise& noi = rob::nesNoi(apu);
        Nes_Dmc& dmc = rob::nesDmc(apu);

        // 0..1: Square 1, Square 2
        sampleSquare(rec, 0, sq1, (enables & 1) != 0, true, prevSqLen[0], prevSqEnv[0], prevSqPhase[0]);
        sampleSquare(rec, 1, sq2, (enables & 2) != 0, true, prevSqLen[1], prevSqEnv[1], prevSqPhase[1]);

        // 2: Triangle
        {
            const int timer = tri.period();
            const int lin = tri.reg_written[3] ? (tri.regs[0] & 0x7F) : tri.linear_counter;
            const bool audible = (enables & 4) != 0 && tri.length_counter > 0 && lin > 0 && timer >= 2;
            const bool retrig = tri.reg_written[3] || (tri.length_counter > prevTriLen) ||
                                (tri.reg_written[2] && !tr[2].on);
            prevTriLen = tri.length_counter;
            const int midi = midiFromHz(clock / (32.0 * (timer + 1.0)));
            emitState(rec, 2, tr[2], audible, midi, 0, 0x40, retrig && audible);
        }

        // 3: Noise
        {
            const bool constVol = (noi.regs[0] & 0x10) != 0;
            const int envVal = noi.reg_written[3] ? 15 : noi.envelope;
            const int v = noi.length_counter == 0 ? 0 : (constVol ? (noi.regs[0] & 15) : envVal);
            const bool audible = (enables & 8) != 0 && v > 0;
            const bool retrig = noi.reg_written[3] || (noi.length_counter > prevNoiLen) ||
                                (!constVol && envVal > prevNoiEnv);
            prevNoiLen = noi.length_counter;
            prevNoiEnv = envVal;
            int midi = midiFromHz(clock / (32.0 * kNoisePeriod[noi.regs[2] & 15]));
            if (midi < 0) midi = 127;
            const std::uint8_t inst = (noi.regs[2] & 0x80) ? 2 : 1;
            emitState(rec, 3, tr[3], audible, midi, inst, scaleVolume(v, 15), retrig && audible);
        }

        // 4: DMC
        {
            const bool audible = dmc.length_counter > 0;
            const bool retrig = (dmc.length_counter > prevDmcLen) ||
                                (audible && dmc.address < prevDmcAddr);
            prevDmcLen = dmc.length_counter;
            prevDmcAddr = audible ? dmc.address : 0;
            int midi = -1;
            std::uint8_t inst = kValueNone;
            if (audible) {
                const unsigned addr = 0xC000u + 64u * dmc.regs[2];
                const unsigned bytes = 16u * dmc.regs[3] + 1u;
                char key[16];
                std::snprintf(key, sizeof key, "%04X:%03X", addr, bytes);
                inst = dmcBank.id(key);
                const unsigned period = dmc.period > 0 ? static_cast<unsigned>(dmc.period) : kDmcPeriod[dmc.regs[0] & 15];
                midi = midiFromRatio(static_cast<double>(kDmcPeriod[15]) / period, 1.0);
                if (midi < 0) midi = 60;
            }
            emitState(rec, 4, tr[4], audible, midi, inst, 0x40, retrig && audible);
        }

        std::size_t ch = 5;

        // VRC6 (Saw Wave, Square 3, Square 4)
        if (Nes_Vrc6_Apu* vrc6 = rob::nsfVrc6(emu)) {
            vrc6_apu_state_t st{};
            vrc6->save_state(&st);
            // Saw Wave = osc 2
            {
                const int period = ((st.regs[2][2] & 0x0F) << 8) + st.regs[2][1] + 1;
                const int step = st.regs[2][0] & 0x3F;
                const bool audible = (st.regs[2][2] & 0x80) != 0 && step > 0 && period > 4;
                const int midi = midiFromHz(clock / (14.0 * period));
                emitState(rec, ch, tr[ch], audible, midi, 8, scaleVolume(std::min(step, 42), 42));
                ++ch;
            }
            // Square 3, Square 4 = osc 0, 1
            for (int i = 0; i < 2; ++i) {
                const int period = ((st.regs[i][2] & 0x0F) << 8) + st.regs[i][1] + 1;
                const int vol = st.regs[i][0] & 0x0F;
                const bool gate = (st.regs[i][0] & 0x80) != 0;
                const auto duty = static_cast<std::uint8_t>((st.regs[i][0] >> 4) & 7);
                const bool audible = (st.regs[i][2] & 0x80) != 0 && !gate && vol > 0 && period > 4;
                const int midi = midiFromHz(clock / (16.0 * period));
                emitState(rec, ch, tr[ch], audible, midi, duty, scaleVolume(vol, 15));
                ++ch;
            }
        }

        // Namco 163 (Wave 1 .. Wave 8)
        if (Nes_Namco_Apu* namco = rob::nsfNamco(emu)) {
            const auto& reg = rob::namcoRegs(*namco);
            const int activeOscs = ((reg[0x7F] >> 4) & 7) + 1;
            for (int i = 0; i < 8; ++i) {
                const std::uint8_t* r = &reg[i * 8 + 0x40];
                const int vol = r[7] & 0x0F;
                const int freq = ((r[4] & 3) << 16) | (r[2] << 8) | r[0];
                const int waveSize = 32 - ((r[4] >> 2) & 7) * 4;
                const bool audible = (i >= 8 - activeOscs) && vol > 0 && freq >= 64 * activeOscs && waveSize > 0;
                int midi = -1;
                std::uint8_t inst = kValueNone;
                if (audible) {
                    const double hz = (clock * static_cast<double>(freq)) /
                                      (15.0 * 65536.0 * static_cast<double>(activeOscs) * static_cast<double>(waveSize));
                    midi = midiFromHz(hz);
                    inst = static_cast<std::uint8_t>(std::min<unsigned>(r[6], 254u));
                }
                emitState(rec, ch, tr[ch], audible, midi, inst, scaleVolume(vol, 15));
                ++ch;
            }
        }

        // Sunsoft FME-7 / 5B (Square 3, Square 4, Square 5)
        if (Nes_Fme7_Apu* fme7 = rob::nsfFme7(emu)) {
            fme7_apu_state_t st{};
            fme7->save_state(&st);
            Tracked ayTr[3] = {tr[ch], tr[ch + 1], tr[ch + 2]};
            sampleAyRegs(rec, ch, st.regs, clock / 2.0, ayTr);
            for (std::size_t i = 0; i < 3; ++i) tr[ch + i] = ayTr[i];
            ch += 3;
        }

        // FDS (Wave)
        if (Nes_Fds_Apu* fds = rob::nsfFds(emu)) {
            const auto& r = rob::fdsRegs(*fds);
            const std::uint8_t volReg = r[0x80 - 0x40];
            const std::uint8_t freqLo = r[0x82 - 0x40];
            const std::uint8_t freqHi = r[0x83 - 0x40];
            const std::uint8_t masterReg = r[0x89 - 0x40];
            const unsigned freq = (static_cast<unsigned>(freqHi & 0x0F) << 8) | freqLo;
            const bool halt = ((freqHi | masterReg) & 0x80) != 0;
            const bool envOff = (volReg & 0x80) != 0;
            const int lvl = std::min<int>(volReg & 0x3F, 32);
            const bool audible = !halt && freq > 0 && (!envOff || lvl > 0);
            const int midi = midiFromHz(static_cast<double>(freq) * clock / 4194304.0);
            const double base = envOff ? (lvl / 32.0) : 1.0;
            const auto vol = static_cast<std::uint8_t>(std::lround(64.0 * base * kFdsMasterVol[masterReg & 3]));
            std::uint8_t inst = kValueNone;
            if (audible) {
                inst = (tr[ch].on && tr[ch].midi == midi)
                           ? tr[ch].inst
                           : fdsBank.id(std::string(reinterpret_cast<const char*>(r), 64));
            }
            emitState(rec, ch, tr[ch], audible, midi, inst, vol);
            ++ch;
        }

        // MMC5 (Square 3, Square 4, PCM)
        if (Nes_Mmc5_Apu* mmc5 = rob::nsfMmc5(emu)) {
            const int mEn = rob::nesEnables(*mmc5);
            sampleSquare(rec, ch, rob::nesSq1(*mmc5), (mEn & 1) != 0, false,
                         prevMmc5Len[0], prevMmc5Env[0], prevMmc5Phase[0]);
            sampleSquare(rec, ch + 1, rob::nesSq2(*mmc5), (mEn & 2) != 0, false,
                         prevMmc5Len[1], prevMmc5Env[1], prevMmc5Phase[1]);
            ch += 3; // trzeci glos MMC5 (PCM) nie jest uzywany przez zapisy rejestrow
        }

        // VRC7 (FM 1 .. FM 6)
        if (Nes_Vrc7_Apu* vrc7 = rob::nsfVrc7(emu)) {
            vrc7_snapshot_t snap{};
            vrc7->save_snapshot(&snap);
            const std::uint8_t konMask = rob::vrc7Kon(*vrc7);
            const double sr = 3579545.0 / 72.0;
            for (int i = 0; i < 6; ++i) {
                const unsigned fnum = snap.regs[i][0] | ((snap.regs[i][1] & 1u) << 8);
                const int block = (snap.regs[i][1] >> 1) & 7;
                const bool key = (snap.regs[i][1] & 0x10) != 0;
                const bool retrig = key && !(prevVrc7Kon & (1u << i));
                const int midi = midiFromHzClamped(std::ldexp(static_cast<double>(fnum) * sr, block - 19));
                std::uint8_t inst = snap.regs[i][2] >> 4;
                if (inst == 0) {
                    inst = vrc7Bank.id(std::string(reinterpret_cast<const char*>(snap.inst), 8));
                }
                const std::uint8_t vol = scaleVolume(15 - (snap.regs[i][2] & 0x0F), 15);
                emitState(rec, ch, tr[ch], key && fnum > 0, midi, inst, vol, retrig);
                ++ch;
            }
            prevVrc7Kon = konMask;
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla SPC (SNES S-DSP, 8 glosow BRR/Noise).
// ---------------------------------------------------------------------------------------------
struct SpcSampler {
    Tracked tr[8];
    Spc_Dsp::env_mode_t prevMode[8] = {
        Spc_Dsp::env_release, Spc_Dsp::env_release, Spc_Dsp::env_release, Spc_Dsp::env_release,
        Spc_Dsp::env_release, Spc_Dsp::env_release, Spc_Dsp::env_release, Spc_Dsp::env_release
    };
    int prevEnv[8] = {};
    int prevBrrAddr[8] = {};
    int prevBrrOff[8] = {};

    void clearKonBeforeStep(Spc_Emu& emu)
    {
        Snes_Spc& apu = rob::spcApu(emu);
        Spc_Dsp& dsp = rob::snesDsp(apu);
        rob::dspRegs(dsp)[Spc_Dsp::r_kon] = 0;
    }

    void sample(Recorder& rec, Spc_Emu& emu)
    {
        Snes_Spc& apu = rob::spcApu(emu);
        const Spc_Dsp& dsp = rob::snesDsp(apu);
        const std::uint8_t* regs = rob::dspRegs(dsp);
        const Spc_Dsp::voice_t* voices = rob::dspVoices(dsp);

        const int konWritten = regs[Spc_Dsp::r_kon];
        const int nonMask = regs[Spc_Dsp::r_non];
        const int flg = regs[Spc_Dsp::r_flg];
        if (flg & 0xC0) { // soft reset lub mute flag
            for (std::size_t i = 0; i < 8; ++i) {
                emitState(rec, i, tr[i], false, -1, kValueNone, 0);
                prevMode[i] = Spc_Dsp::env_release;
                prevEnv[i] = 0;
            }
            return;
        }

        const unsigned dirBase = static_cast<unsigned>(regs[Spc_Dsp::r_dir]) * 0x100u;

        for (int i = 0; i < 8; ++i) {
            const Spc_Dsp::voice_t& v = voices[i];
            const std::uint8_t* vr = &regs[i * 0x10];
            const int voll = std::abs(static_cast<int>(static_cast<std::int8_t>(vr[Spc_Dsp::v_voll])));
            const int volr = std::abs(static_cast<int>(static_cast<std::int8_t>(vr[Spc_Dsp::v_volr])));
            int maxVol = std::max(voll, volr);
            const std::uint8_t adsr0 = vr[Spc_Dsp::v_adsr0];
            const std::uint8_t gain = vr[Spc_Dsp::v_gain];
            if ((adsr0 & 0x80) == 0 && (gain & 0x80) == 0) {
                maxVol = (maxVol * (gain & 0x7F)) / 127;
            }

            const int pitch = (static_cast<int>(vr[Spc_Dsp::v_pitchl]) |
                               (static_cast<int>(vr[Spc_Dsp::v_pitchh]) << 8)) & 0x3FFF;
            // W S-DSP glos w trybie env_sustain z ADSR po opadnieciu obwiedni do v.env == 0 NIE przechodzi
            // sam do env_release (zostaje w env_sustain z v.env == 0); aktywnosc glosu zalezy wiec od
            // kon_delay > 0, env_attack lub niezerowej obwiedni v.env > 0.
            const bool active = (v.kon_delay > 0) || (v.env_mode == Spc_Dsp::env_attack) ||
                                (v.env > 0 && v.env_mode != Spc_Dsp::env_release);
            const bool isNoise = (nonMask & (1 << i)) != 0;
            const bool audible = active && maxVol > 0 && (isNoise || pitch > 0);

            // Detekcja retriggera: oprocz rejestru KON i fazy kon_delay/env_attack uwzględnia skok obwiedni
            // w gore z fazy decay/sustain/release (gdy szybki atak AR=15 skonczyl sie wewnatrz okna kroku).
            const bool envJumped = (prevMode[i] != Spc_Dsp::env_attack) && (v.env > prevEnv[i] + 0x40);
            const bool retrig = ((konWritten & (1 << i)) != 0) || (v.kon_delay > 0) ||
                                (v.env_mode == Spc_Dsp::env_attack && prevMode[i] != Spc_Dsp::env_attack) ||
                                envJumped;
            prevMode[i] = v.env_mode;
            prevEnv[i] = v.env;
            prevBrrAddr[i] = v.brr_addr;
            prevBrrOff[i] = v.brr_offset;
            (void)dirBase;

            int midi = -1;
            if (audible) {
                if (isNoise) {
                    midi = 36 + (flg & 0x1F) * 2;
                } else {
                    midi = midiFromRatio(static_cast<double>(pitch), 4096.0);
                }
            }
            const auto inst = static_cast<std::uint8_t>(std::min<unsigned>(vr[Spc_Dsp::v_srcn], 254u));
            const int envScale = (v.kon_delay > 0 || v.env_mode == Spc_Dsp::env_attack)
                                     ? 0x7FF
                                     : std::clamp(v.env, 0, 0x7FF);
            const int effVol = (std::min(maxVol, 127) * envScale + 0x3FF) / 0x7FF;
            const std::uint8_t vol = scaleVolume(std::max(audible ? 1 : 0, effVol), 127);
            emitState(rec, static_cast<std::size_t>(i), tr[i], audible, midi, inst, vol, retrig && audible);
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla GBS (Game Boy DMG APU: Square 1, Square 2, Wave, Noise).
// ---------------------------------------------------------------------------------------------
struct GbsSampler {
    Tracked tr[4];
    int prevSqEnv[2] = {};
    int prevSqLen[2] = {};
    int prevWaveLen = 0;
    int prevNoiEnv = 0;
    int prevNoiLen = 0;
    InstrumentBank waveBank;

    void sample(Recorder& rec, Gbs_Emu& emu)
    {
        static constexpr unsigned kNoiseDiv[8] = {8, 16, 32, 48, 64, 80, 96, 112};
        static constexpr std::uint8_t kWaveVol[4] = {0, 0x40, 0x20, 0x10};

        Gb_Apu& apu = rob::gbsApu(emu);
        auto& regs = rob::gbRegs(apu);
        const std::uint8_t nr51 = regs[0xFF25 - Gb_Apu::start_addr];
        const std::uint8_t nr52 = regs[0xFF26 - Gb_Apu::start_addr];
        const bool power = (nr52 & 0x80) != 0;

        Gb_Square* sqs[2] = {&rob::gbSq1(apu), &rob::gbSq2(apu)};
        for (int i = 0; i < 2; ++i) {
            Gb_Square& sq = *sqs[i];
            const bool trigBit = (sq.regs[4] & 0x80) != 0;
            sq.regs[4] &= ~0x80;
            const bool envJump = ((sq.regs[2] & 8) == 0) && (sq.volume > prevSqEnv[i]);
            const bool retrig = trigBit || (sq.length > prevSqLen[i]) || envJump;
            prevSqEnv[i] = sq.volume;
            prevSqLen[i] = sq.length;
            const int freq = sq.frequency();
            const bool routed = (nr51 & (0x11u << i)) != 0;
            const bool lenOk = !(sq.regs[4] & Gb_Osc::len_enabled_mask) || sq.length > 0;
            const bool sweepOk = (i != 0) || (sq.sweep_freq < 2048);
            const bool audible = power && routed && sq.enabled && sq.volume > 0 && lenOk && sweepOk &&
                                 freq >= 1 && freq <= 2041;
            const int midi = midiFromHz(131072.0 / (2048.0 - freq));
            const auto inst = static_cast<std::uint8_t>(sq.regs[1] >> 6);
            const std::uint8_t vol = scaleVolume(sq.volume, 15);
            emitState(rec, static_cast<std::size_t>(i), tr[i], audible, midi, inst, vol, retrig && audible);
        }

        // 2: Wave
        {
            Gb_Wave& wv = rob::gbWv(apu);
            const bool trigBit = (wv.regs[4] & 0x80) != 0;
            wv.regs[4] &= ~0x80;
            const bool retrig = trigBit || (wv.length > prevWaveLen);
            prevWaveLen = wv.length;
            const int freq = wv.frequency();
            const bool routed = (nr51 & 0x44u) != 0;
            const bool dacOn = (wv.regs[0] & 0x80) != 0;
            const bool lenOk = !(wv.regs[4] & Gb_Osc::len_enabled_mask) || wv.length > 0;
            const int vCode = wv.volume & 3;
            const bool audible = power && routed && dacOn && wv.enabled && vCode > 0 && lenOk &&
                                 freq >= 1 && freq <= 2045;
            const int midi = midiFromHz(65536.0 / (2048.0 - freq));
            std::uint8_t inst = kValueNone;
            if (audible) {
                inst = (tr[2].on && tr[2].midi == midi && !retrig)
                           ? tr[2].inst
                           : waveBank.id(std::string(reinterpret_cast<const char*>(wv.wave), Gb_Wave::wave_size));
            }
            emitState(rec, 2, tr[2], audible, midi, inst, kWaveVol[vCode], retrig && audible);
        }

        // 3: Noise
        {
            Gb_Noise& noi = rob::gbNoi(apu);
            const bool trigBit = (noi.regs[4] & 0x80) != 0;
            noi.regs[4] &= ~0x80;
            const bool envJump = ((noi.regs[2] & 8) == 0) && (noi.volume > prevNoiEnv);
            const bool retrig = trigBit || (noi.length > prevNoiLen) || envJump;
            prevNoiEnv = noi.volume;
            prevNoiLen = noi.length;
            const bool routed = (nr51 & 0x88u) != 0;
            const bool lenOk = !(noi.regs[4] & Gb_Osc::len_enabled_mask) || noi.length > 0;
            const bool audible = power && routed && noi.enabled && noi.volume > 0 && lenOk;
            const unsigned period = kNoiseDiv[noi.regs[3] & 7] << (noi.regs[3] >> 4);
            const int midi = midiFromHzClamped(4194304.0 / (2.0 * std::max(1u, period)));
            const std::uint8_t inst = (noi.regs[3] & 8) ? 2 : 1;
            const std::uint8_t vol = scaleVolume(noi.volume, 15);
            emitState(rec, 3, tr[3], audible, midi, inst, vol, retrig && audible);
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla HES (PC Engine / HuC6280 PSG, 6 glosow).
// ---------------------------------------------------------------------------------------------
struct HesSampler {
    Tracked tr[6];
    InstrumentBank waveBank;

    void sample(Recorder& rec, Hes_Emu& emu)
    {
        constexpr double kClock = 7159091.0;
        Hes_Apu& apu = rob::hesApu(emu);
        const auto& oscs = rob::hesOscs(apu);
        const int masterBal = rob::hesBalance(apu);

        for (int i = 0; i < 6; ++i) {
            const Hes_Osc& osc = oscs[i];
            const int baseVol = (osc.control & 0x1F) - 0x1E * 2;
            const int left = std::max(0, baseVol + ((osc.balance >> 3) & 0x1E) + ((masterBal >> 3) & 0x1E));
            const int right = std::max(0, baseVol + ((osc.balance << 1) & 0x1E) + ((masterBal << 1) & 0x1E));
            const int level = std::max(left, right); // 0..31
            const bool on = (osc.control & 0xC0) == 0x80; // wlaczony i nie w trybie DDA
            const bool noiseMode = (i >= 4) && ((osc.noise & 0x80) != 0);

            int midi = -1;
            std::uint8_t inst = kValueNone;
            bool audible = false;
            if (on && level > 0) {
                if (noiseMode) {
                    const int nper = (32 - (osc.noise & 0x1F)) * 64;
                    midi = midiFromHzClamped(kClock / (2.0 * std::max(1, nper)));
                    inst = 254;
                    audible = true;
                } else if (osc.period >= 7) {
                    midi = midiFromHz(kClock / (64.0 * osc.period));
                    audible = midi >= 0;
                    if (audible) {
                        inst = (tr[i].on && tr[i].midi == midi)
                                   ? tr[i].inst
                                   : waveBank.id(std::string(reinterpret_cast<const char*>(osc.wave), 32));
                    }
                }
            }
            emitState(rec, static_cast<std::size_t>(i), tr[i], audible, midi, inst, scaleVolume(level, 31));
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla AY (ZX Spectrum / Amstrad CPC: 3 glosy AY-3-8910 + Beeper).
// ---------------------------------------------------------------------------------------------
struct AySampler {
    Tracked tr[3];
    Tracked beeperTr;
    std::vector<blip_sample_t> beepBuf;

    static void clearBeforeStep(Ay_Apu& apu)
    {
        rob::ayRegs(apu)[13] = 0xFF;
    }

    void sample(Recorder& rec, Ay_Emu& emu, StepBuffer& stepBuf)
    {
        Ay_Apu& apu = rob::ayApu(emu);
        auto& regs = rob::ayRegs(apu);
        const bool envRetrig = regs[13] != 0xFF;
        const double clock = static_cast<double>(stepBuf.clockRate());
        sampleAyRegs(rec, 0, regs, clock / 2.0, tr, envRetrig);
        regs[13] = 0xFF;

        // Glos 3: Beeper (estymacja czestotliwosci z przejsc przez zero w oknie kroku)
        Blip_Buffer& bb = stepBuf.beeperBuffer();
        const int modified = bb.clear_modified();
        const long avail = bb.samples_avail();
        bool beepAudible = false;
        int beepMidi = -1;
        if (avail > 0) {
            if (static_cast<std::size_t>(avail) > beepBuf.size())
                beepBuf.resize(static_cast<std::size_t>(avail));
            const long got = bb.read_samples(beepBuf.data(), avail);
            if (modified && got >= 8) {
                int crossings = 0;
                for (long i = 1; i < got; ++i) {
                    if ((beepBuf[i - 1] < 0 && beepBuf[i] >= 0) || (beepBuf[i - 1] >= 0 && beepBuf[i] < 0))
                        ++crossings;
                }
                if (crossings >= 2) {
                    const double secs = static_cast<double>(got) / static_cast<double>(kStepSampleRate);
                    const double hz = (static_cast<double>(crossings) * 0.5) / secs;
                    beepMidi = midiFromHz(hz);
                    beepAudible = beepMidi >= 0;
                }
            }
        }
        emitState(rec, 3, beeperTr, beepAudible, beepMidi, 0, 0x40);
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla KSS (Sega Master System SN76489 lub MSX AY-3-8910 + Konami SCC).
// ---------------------------------------------------------------------------------------------
struct KssSampler {
    Tracked tr[8];
    InstrumentBank sccWaves;

    void sample(Recorder& rec, Kss_Emu& emu)
    {
        constexpr double kClock = 3579545.0;

        if (Sms_Apu* psg = rob::kssSmsPsg(emu)) {
            const auto& squares = rob::smsSquares(*psg);
            const Sms_Noise& noise = rob::smsNoise(*psg);
            const unsigned loopedFb = rob::smsLoopedFb(*psg);

            for (int i = 0; i < 3; ++i) {
                const Sms_Square& sq = squares[i];
                const bool audible = sq.volume > 0 && sq.period > 128;
                const int midi = audible ? midiFromHz(kClock / (2.0 * sq.period)) : -1;
                const auto vol = static_cast<std::uint8_t>(std::clamp(sq.volume, 0, 64));
                emitState(rec, static_cast<std::size_t>(i), tr[i], audible && midi >= 0, midi, 0, vol);
            }
            {
                const bool audible = noise.volume > 0;
                const int p = (noise.period && *noise.period > 0) ? *noise.period : 16;
                int midi = midiFromHz(kClock / (2.0 * p));
                if (midi < 0 && audible) midi = 127;
                const std::uint8_t inst = (noise.feedback == loopedFb) ? 2 : 1;
                const auto vol = static_cast<std::uint8_t>(std::clamp(noise.volume, 0, 64));
                emitState(rec, 3, tr[3], audible, midi, inst, vol);
            }
            return;
        }

        if (Ay_Apu* ay = rob::kssMsxPsg(emu)) {
            auto& regs = rob::ayRegs(*ay);
            const bool envRetrig = regs[13] != 0xFF;
            Tracked ayTr[3] = {tr[0], tr[1], tr[2]};
            sampleAyRegs(rec, 0, regs, kClock / 2.0, ayTr, envRetrig);
            for (int i = 0; i < 3; ++i) tr[i] = ayTr[i];
            regs[13] = 0xFF;
        }

        if (Scc_Apu* scc = rob::kssMsxScc(emu)) {
            const auto& r = rob::sccRegs(*scc);
            const std::uint8_t keyMask = r[0x8F];
            for (int c = 0; c < 5; ++c) {
                const unsigned period = static_cast<unsigned>(r[0x80 + c * 2]) |
                                        (static_cast<unsigned>(r[0x80 + c * 2 + 1] & 0x0F) << 8);
                const int vol = r[0x8A + c] & 0x0F;
                const bool audible = ((keyMask >> c) & 1u) != 0 && vol > 0 && period > 8;
                const int midi = midiFromHz(kClock / (32.0 * (period + 1.0)));
                std::uint8_t inst = kValueNone;
                const std::size_t ch = 3 + static_cast<std::size_t>(c);
                if (audible && midi >= 0) {
                    const int wIdx = std::min(c, 3);
                    inst = (tr[ch].on && tr[ch].midi == midi)
                               ? tr[ch].inst
                               : sccWaves.id(std::string(reinterpret_cast<const char*>(&r[wIdx * 32]), 32));
                }
                emitState(rec, ch, tr[ch], audible && midi >= 0, midi, inst, scaleVolume(vol, 15));
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Sampler dla SAP (Atari POKEY, 4 glosy mono lub 8 glosow stereo).
// ---------------------------------------------------------------------------------------------
struct SapSampler {
    Tracked tr[8];

    static int computePokeyPeriod(const Sap_Apu& apu, int control, int i) noexcept
    {
        static constexpr std::uint8_t kFastBits[4] = {1u << 6, 1u << 4, 1u << 5, 1u << 3};
        const int divider = (control & 1) ? 114 : 28;
        const int reload = rob::sapOscAudf(apu, i);
        int period = (reload + 1) * divider;
        if (control & kFastBits[i]) {
            period = reload + 4;
            if (i & 1) {
                period = reload * 0x100 + rob::sapOscAudf(apu, i - 1) + 7;
                if (!(control & kFastBits[i - 1]))
                    period = (period - 6) * divider;
            }
        }
        return period;
    }

    void sampleChip(Recorder& rec, std::size_t base, const Sap_Apu& apu)
    {
        constexpr double kClock = 1773447.0;
        const int control = rob::sapControl(apu);

        for (int i = 0; i < 4; ++i) {
            const std::uint8_t audc = rob::sapOscAudc(apu, i);
            const int vol = audc & 0x0F;
            const bool dacMode = (audc & 0x10) != 0;
            const bool pure = (audc & 0xA0) == 0xA0;
            const int period = computePokeyPeriod(apu, control, i);
            const bool audible = !dacMode && vol > 0 && period > 0 &&
                                 !(pure && period < (1789773 / 2 / 12000));
            int midi = -1;
            if (audible) {
                double div = 2.0;
                if ((audc & 0xA0) == 0x20) div = 31.0;      // poly5
                else if ((audc & 0xE0) == 0xC0) div = 15.0; // poly4
                const double hz = kClock / (div * static_cast<double>(period));
                midi = pure ? midiFromHz(hz) : midiFromHzClamped(hz);
            }
            const auto inst = static_cast<std::uint8_t>((audc >> 5) & 7);
            const std::size_t ch = base + static_cast<std::size_t>(i);
            emitState(rec, ch, tr[ch], audible && midi >= 0, midi, inst, scaleVolume(vol, 15));
        }
    }

    void sample(Recorder& rec, Sap_Emu& emu)
    {
        sampleChip(rec, 0, rob::sapApu1(emu));
        if (rob::sapInfo(emu).stereo) {
            sampleChip(rec, 4, rob::sapApu2(emu));
        }
    }
};

} // namespace

Result<Pattern> buildGmePattern(std::span<const std::uint8_t> raw, const format::GmeHeaderInfo& gme,
                                std::uint16_t subtrack, const PatternOptions& options)
{
    try {
        if (gme.trackCount == 0 || subtrack >= gme.trackCount || subtrack >= gme.subtracks.size())
            return makeError(ErrorCode::InvalidArgument, "buildGmePattern: subtrack index out of range");

        const gme_type_t gmeType = formatToGmeType(gme.format);
        if (!gmeType)
            return makeError(ErrorCode::InvalidArgument, "buildGmePattern: unsupported GME track format");

        const bool isSpc = (gme.format == format::TrackFormat::Spc);
        const bool isAy = (gme.format == format::TrackFormat::Ay);

        StepBuffer stepBuf(isAy);
        std::unique_ptr<Music_Emu> emu(gmeType->new_emu());
        if (!emu)
            return makeError(ErrorCode::OutOfMemory, "buildGmePattern: out of memory creating emulator");

        if (!isSpc) emu->set_buffer(&stepBuf);
        const long emuRate = isSpc ? static_cast<long>(Spc_Emu::native_sample_rate)
                                   : static_cast<long>(kStepSampleRate);
        if (const char* err = emu->set_sample_rate(emuRate))
            return makeError(ErrorCode::DecoderFailure, std::string("buildGmePattern: ") + err);
        if (const char* err = gme_load_data(emu.get(), raw.data(), static_cast<long>(raw.size())))
            return makeError(ErrorCode::BadHeader, std::string("buildGmePattern: ") + err);

        emu->set_autoload_playback_limit(false);
        emu->ignore_silence(true);
        if (const char* err = emu->start_track(static_cast<int>(subtrack)))
            return makeError(ErrorCode::DecoderFailure, std::string("buildGmePattern: ") + err);

        // Ustal czas trwania i poczatek petli identycznie jak GmeDecoder::open().
        format::GmeSubtrackInfo st = gme.subtracks[subtrack];
        if (!st.hasLength) {
            track_info_t ti{};
            if (emu->track_info(&ti, static_cast<int>(subtrack)) == nullptr) {
                if (ti.loop_length > 0) {
                    st.introMs = ti.intro_length > 0 ? static_cast<std::uint64_t>(ti.intro_length) : 0;
                    st.loopMs = static_cast<std::uint64_t>(ti.loop_length);
                    st.durationMs = st.introMs + st.loopMs;
                    st.hasLength = true;
                } else if (ti.length > 0) {
                    st.durationMs = static_cast<std::uint64_t>(ti.length);
                    st.introMs = st.durationMs;
                    st.hasLength = true;
                }
            }
        }
        const std::uint64_t durMs = st.hasLength && st.durationMs > 0 ? st.durationMs : format::kDefaultGmeDurationMs;
        const std::uint64_t totalTicks = std::max<std::uint64_t>(1, msToVgmTicks(durMs));

        Pattern pat;
        pat.rowTicks = options.rowTicks == 0 ? 735u : options.rowTicks;

        const int vc = std::clamp(emu->voice_count(), 0, 32);
        const char** vnames = emu->voice_names();
        const ChipType chipType = formatToChipType(gme.format);
        pat.channels.reserve(static_cast<std::size_t>(vc));
        for (int c = 0; c < vc; ++c) {
            PatternChannel pc;
            pc.type = chipType;
            pc.instance = 0;
            pc.channelIdx = static_cast<std::uint16_t>(c);
            const char* nm = vnames ? vnames[c] : nullptr;
            pc.name = (nm && *nm) ? std::string(nm) : ("Voice " + std::to_string(c + 1));
            // W MMC5 trzeci kanal rozszerzenia (PCM) nie jest emulowany przez Nsf_Emu
            pc.decoded = !(pc.name == "PCM" && (gme.format == format::TrackFormat::Nsf ||
                                                gme.format == format::TrackFormat::Nsfe));
            pat.channels.push_back(std::move(pc));
        }

        if (pat.channels.empty()) {
            const std::uint64_t totalRows = (totalTicks + pat.rowTicks - 1) / pat.rowTicks;
            pat.rowCount = std::clamp<std::uint64_t>(totalRows, 1, std::max<std::uint64_t>(1, options.maxRows));
            return pat;
        }

        Host host(pat.channels.size(), pat.rowTicks, options.maxRows);

        if (isSpc) {
            auto& spcEmu = static_cast<Spc_Emu&>(*emu);
            Snes_Spc& snes = rob::spcApu(spcEmu);
            SpcSampler sampler;
            // Probka poczatkowa (stan rejestrow S-DSP z naglowka SPC w ticku 0)
            sampler.sample(host.rec, spcEmu);

            constexpr int kSpcStepFrames = 128; // 128 klatek @ 32000 Hz = 4 ms
            Snes_Spc::sample_t spcBuf[kSpcStepFrames * 2] = {};
            std::uint64_t tickRem = 0;
            while (host.now < totalTicks) {
                sampler.clearKonBeforeStep(spcEmu);
                if (snes.play(kSpcStepFrames * 2, spcBuf) != nullptr) break;
                sampler.sample(host.rec, spcEmu);

                tickRem += static_cast<std::uint64_t>(kSpcStepFrames) * format::kVgmSampleRate;
                host.now += tickRem / static_cast<std::uint64_t>(Spc_Emu::native_sample_rate);
                tickRem %= static_cast<std::uint64_t>(Spc_Emu::native_sample_rate);
                if (!host.rec.advanceTo(std::min(host.now, totalTicks))) break;
            }
        } else {
            std::unique_ptr<NsfSampler> nsfSampler;
            std::unique_ptr<GbsSampler> gbsSampler;
            std::unique_ptr<HesSampler> hesSampler;
            std::unique_ptr<AySampler>  aySampler;
            std::unique_ptr<KssSampler> kssSampler;
            std::unique_ptr<SapSampler> sapSampler;

            switch (gme.format) {
            case format::TrackFormat::Nsf:
            case format::TrackFormat::Nsfe:
                nsfSampler = std::make_unique<NsfSampler>(static_cast<Nsf_Emu&>(*emu));
                break;
            case format::TrackFormat::Gbs:
                gbsSampler = std::make_unique<GbsSampler>();
                break;
            case format::TrackFormat::Hes:
                hesSampler = std::make_unique<HesSampler>();
                break;
            case format::TrackFormat::Ay:
                aySampler = std::make_unique<AySampler>();
                break;
            case format::TrackFormat::Kss:
                kssSampler = std::make_unique<KssSampler>();
                break;
            case format::TrackFormat::Sap:
                sapSampler = std::make_unique<SapSampler>();
                break;
            default:
                break;
            }

            auto sampleCurrent = [&]() {
                if (nsfSampler) nsfSampler->sample(host.rec, static_cast<Nsf_Emu&>(*emu));
                else if (gbsSampler) gbsSampler->sample(host.rec, static_cast<Gbs_Emu&>(*emu));
                else if (hesSampler) hesSampler->sample(host.rec, static_cast<Hes_Emu&>(*emu));
                else if (aySampler)  aySampler->sample(host.rec, static_cast<Ay_Emu&>(*emu), stepBuf);
                else if (kssSampler) kssSampler->sample(host.rec, static_cast<Kss_Emu&>(*emu));
                else if (sapSampler) sapSampler->sample(host.rec, static_cast<Sap_Emu&>(*emu));
            };

            // Probka poczatkowa po wykonaniu procedury INIT w start_track()
            sampleCurrent();

            Music_Emu::sample_t dummy[2] = {};
            std::uint64_t tickRem = 0;
            while (host.now < totalTicks && !emu->track_ended()) {
                if (nsfSampler) NsfSampler::clearBeforeStep(static_cast<Nsf_Emu&>(*emu));
                if (emu->play(2, dummy) != nullptr) break;
                sampleCurrent();

                const std::uint32_t clk = std::max<std::uint32_t>(1, stepBuf.clockRate());
                const std::uint64_t clocks = stepBuf.lastClocks() > 0
                                                 ? static_cast<std::uint64_t>(stepBuf.lastClocks())
                                                 : static_cast<std::uint64_t>(clk) * kStepMs / 1000ull;
                tickRem += clocks * format::kVgmSampleRate;
                host.now += tickRem / clk;
                tickRem %= clk;
                if (!host.rec.advanceTo(std::min(host.now, totalTicks))) break;
            }
        }

        const std::uint64_t totalRows = std::max<std::uint64_t>(1, (totalTicks + pat.rowTicks - 1) / pat.rowTicks);
        pat.cells = host.rec.finish(totalRows, pat.rowCount);
        if (st.loopMs > 0) {
            const std::uint64_t loopStartTicks = msToVgmTicks(st.introMs);
            pat.loopStartRow = std::min<std::uint64_t>(loopStartTicks / pat.rowTicks, pat.rowCount - 1);
        }
        if (host.rec.truncated()) {
            pat.warnings.push_back({WarningCode::Other, kNoOffset,
                                    "pattern truncated to maxRows (" + std::to_string(options.maxRows) + ")"});
        }
        return pat;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while building GME pattern");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception while building GME pattern");
    }
}

} // namespace vgmplay::chipstate
