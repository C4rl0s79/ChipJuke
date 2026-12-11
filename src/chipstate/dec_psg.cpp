// vgmplay - modul chipstate: dekodery PSG - SN76489/SN76496, AY-3-8910 (rdzen wspoldzielony z SSG YM2203)
// oraz Konami SCC (K051649 / K052539, PSG z tablica fali).
// Uklady bez key-on: kanal "gra", gdy tlumienie < maks. (SN) / amplituda > 0 (AY) i ton jest w zakresie MIDI;
// zdarzenia wynikaja z roznicy miedzy stanem zadanym a ostatnio zgloszonym (emitState).
#include <string>

#include "cs_internal.hpp"

namespace vgmplay::chipstate::detail {
namespace {

// --- SN76489 -----------------------------------------------------------------------------------
// Instrument: 0 = ton, 1 = szum bialy, 2 = szum periodyczny (kanal "Noise").
// Nuta kanalu szumu: czestotliwosc zegara przesuwania rejestru dla wybranej szybkosci (clock/(32*p), p = 16/32/64
// albo okres tonu kanalu 3) - to samo "przeliczenie na nute" co dla tonu, wiec rozne szybkosci szumu daja rozne nuty.
// Glosnosc: (15 - tlumienie) liniowo -> 0..0x40 (tlumienie 15 = wylaczony).
class Sn76489 final : public ChipDecoder {
public:
    Sn76489(Host& h, std::size_t first, double clock, bool fastClockDiv)
        : ChipDecoder(h, first), clock_(clock), div_(fastClockDiv ? 4.0 : 32.0)
    {
        for (auto& a : att_) a = 15;
    }

    void write(std::uint8_t /*port*/, std::uint8_t /*reg*/, std::uint8_t val) override
    {
        if (val & 0x80) {
            latchCh_ = (val >> 5) & 3;
            latchVol_ = (val & 0x10) != 0;
            data(val & 0x0F, true);
        } else {
            data(val, false);
        }
    }

private:
    void data(std::uint8_t v, bool lowNibbleOnly)
    {
        const int ch = latchCh_;
        if (latchVol_) {
            att_[ch] = v & 0x0F;
            update(ch, false);
            return;
        }
        if (ch < 3) {
            if (lowNibbleOnly) period_[ch] = static_cast<std::uint16_t>((period_[ch] & 0x3F0) | (v & 0x0F));
            else period_[ch] = static_cast<std::uint16_t>((period_[ch] & 0x00F) | ((v & 0x3F) << 4));
            update(ch, false);
            if (ch == 2 && (noise_ & 3) == 3) update(3, false);   // szum "z kanalu 3"
        } else {
            noise_ = v & 7;
            update(3, true);   // zapis rejestru szumu resetuje LFSR - kazdy zapis to nowe uderzenie
        }
    }

    void update(int ch, bool retrigger)
    {
        const bool audible = att_[ch] < 15;
        const std::uint8_t vol = scaleVolume(15 - att_[ch], 15);
        int midi;
        std::uint8_t inst = 0;
        if (ch < 3) {
            const unsigned p = period_[ch] ? period_[ch] : 0x400u;
            midi = midiFromHz(clock_ / (div_ * p));
        } else {
            const unsigned r = noise_ & 3;
            const unsigned p = r < 3 ? (16u << r) : (period_[2] ? period_[2] : 0x400u);
            midi = midiFromHz(clock_ / (div_ * p));
            if (midi < 0 && audible) midi = 127;
            inst = (noise_ & 4) ? 1 : 2;
        }
        emitState(host_.rec, base_ + static_cast<std::size_t>(ch), tr_[ch], audible, midi, inst, vol,
                  retrigger && audible);
    }

    double clock_;
    double div_;
    int latchCh_ = 0;
    bool latchVol_ = false;
    std::uint16_t period_[3] = {};
    std::uint8_t att_[4] = {};
    std::uint8_t noise_ = 0;
    Tracked tr_[4];
};

// --- AY-3-8910 ---------------------------------------------------------------------------------
class AyDecoder final : public ChipDecoder {
public:
    AyDecoder(Host& h, std::size_t first, double clock) : ChipDecoder(h, first), core_(h, first, clock) {}
    void write(std::uint8_t /*port*/, std::uint8_t reg, std::uint8_t val) override { core_.write(reg & 0x0F, val); }
    [[nodiscard]] std::uint64_t deadline() const override { return core_.deadline(); }
    void onDeadline(std::uint64_t when) override { core_.onDeadline(when); }

private:
    AyCore core_;
};

// --- Konami SCC (K051649 / SCC+ K052539) ------------------------------------------------------
// Komenda VGM 0xD2 pp aa dd: port 0 = fala SCC (0x00..0x7F; 0x60..0x7F wspolne dla kanalow 4 i 5), 1 = okres
// (rejestry 0..9: mlodszy/starszy bajt, 12 bit), 2 = glosnosc (0..4, 4 bit), 3 = key-on (bity 0..4),
// 4 = fala SCC+ (0x00..0x9F, osobna dla kazdego kanalu), 5 = rejestr testowy (pomijany).
// Kanal gra, gdy key-on, glosnosc > 0 i okres > 8 (krotszy okres zatrzymuje kanal - jak w libvgm).
// Nuta: f = zegar / (32 * (okres + 1)) (fala 32 probki). Instrument: numer unikatowej fali kanalu (32 bajty)
// w kolejnosci pojawienia sie. Glosnosc: 0..15 liniowo -> 0..0x40.
class Scc final : public ChipDecoder {
public:
    Scc(Host& h, std::size_t first, double clock) : ChipDecoder(h, first), clock_(clock) {}

    void write(std::uint8_t port, std::uint8_t reg, std::uint8_t val) override
    {
        switch (port) {
        case 0:
            if (reg >= 0x80) return;
            if (reg >= 0x60) {
                wave_[3][reg & 0x1F] = val;
                wave_[4][reg & 0x1F] = val;
                update(3);
                update(4);
            } else {
                wave_[reg >> 5][reg & 0x1F] = val;
                update(reg >> 5);
            }
            break;
        case 4:
            if (reg >= 0xA0) return;
            wave_[reg >> 5][reg & 0x1F] = val;
            update(reg >> 5);
            break;
        case 1: {
            if (reg >= 10) return;
            const unsigned c = reg >> 1;
            if (reg & 1) period_[c] = static_cast<std::uint16_t>((period_[c] & 0x0FF) | ((val & 0x0F) << 8));
            else period_[c] = static_cast<std::uint16_t>((period_[c] & 0xF00) | val);
            update(c);
            break;
        }
        case 2:
            if (reg >= 5) return;
            vol_[reg] = val & 0x0F;
            update(reg);
            break;
        case 3:
            key_ = val & 0x1F;
            for (unsigned c = 0; c < 5; ++c) update(c);
            break;
        default: break;
        }
    }

private:
    void update(unsigned c)
    {
        const bool audible = ((key_ >> c) & 1u) && vol_[c] > 0 && period_[c] > 8;
        const int midi = midiFromHz(clock_ / (32.0 * (period_[c] + 1u)));
        // Fala zmieniana w trakcie nuty (animacja fali) nie tworzy nowej nuty: instrument z key-on / zmiany tonu.
        std::uint8_t inst = kValueNone;
        if (audible) {
            inst = (tr_[c].on && tr_[c].midi == midi)
                       ? tr_[c].inst
                       : waves_.id(std::string(reinterpret_cast<const char*>(wave_[c]), 32));
        }
        emitState(host_.rec, base_ + c, tr_[c], audible, midi, inst, scaleVolume(vol_[c], 15));
    }

    double clock_;
    std::uint8_t wave_[5][32] = {};
    std::uint16_t period_[5] = {};
    std::uint8_t vol_[5] = {};
    std::uint8_t key_ = 0;
    InstrumentBank waves_;
    Tracked tr_[5];
};

// --- Game Boy DMG APU (VGM 0xB3 aa dd) ---------------------------------------------------------
// Rejestry 0x00..0x2F odpowiadaja $FF10..$FF3F (Square 1, Square 2, Wave, Noise).
class GameBoyDmg final : public ChipDecoder {
public:
    GameBoyDmg(Host& h, std::size_t first, double clock)
        : ChipDecoder(h, first), clock_(clock > 0.0 ? clock : 4194304.0)
    {
    }

    void write(std::uint8_t /*port*/, std::uint8_t reg, std::uint8_t val) override
    {
        if (reg >= 0x30) return;
        if (reg == 0x16) {
            if (!(val & 0x80)) {
                std::fill(std::begin(r_), std::begin(r_) + 0x16, std::uint8_t{0});
                std::fill(std::begin(en_), std::end(en_), false);
                std::fill(std::begin(lenEnd_), std::end(lenEnd_), kNever);
                std::fill(std::begin(envEnd_), std::end(envEnd_), kNever);
            }
            r_[0x16] = val;
            updateAll();
            return;
        }
        if (!(r_[0x16] & 0x80) && reg < 0x20) return;
        r_[reg] = val;
        const std::uint64_t now = host_.now;

        switch (reg) {
        case 0x01: loadLen(0, 64 - (val & 0x3F), (r_[0x04] & 0x40) != 0); break;
        case 0x02:
            if ((val & 0xF8) == 0) en_[0] = false;
            updateSquare(0, false);
            break;
        case 0x03: updateSquare(0, false); break;
        case 0x04: {
            const bool trig = (val & 0x80) != 0;
            if (trig) {
                en_[0] = (r_[0x02] & 0xF8) != 0;
                loadEnv(0, r_[0x02]);
                loadLen(0, 64 - (r_[0x01] & 0x3F), (val & 0x40) != 0);
            } else {
                setLenEnable(0, 64 - (r_[0x01] & 0x3F), (val & 0x40) != 0, now);
            }
            updateSquare(0, trig);
            break;
        }
        case 0x06: loadLen(1, 64 - (val & 0x3F), (r_[0x09] & 0x40) != 0); break;
        case 0x07:
            if ((val & 0xF8) == 0) en_[1] = false;
            updateSquare(1, false);
            break;
        case 0x08: updateSquare(1, false); break;
        case 0x09: {
            const bool trig = (val & 0x80) != 0;
            if (trig) {
                en_[1] = (r_[0x07] & 0xF8) != 0;
                loadEnv(1, r_[0x07]);
                loadLen(1, 64 - (r_[0x06] & 0x3F), (val & 0x40) != 0);
            } else {
                setLenEnable(1, 64 - (r_[0x06] & 0x3F), (val & 0x40) != 0, now);
            }
            updateSquare(1, trig);
            break;
        }
        case 0x0A:
            if (!(val & 0x80)) en_[2] = false;
            updateWave(false);
            break;
        case 0x0B: loadLen(2, 256 - val, (r_[0x0E] & 0x40) != 0); break;
        case 0x0C:
        case 0x0D: updateWave(false); break;
        case 0x0E: {
            const bool trig = (val & 0x80) != 0;
            if (trig) {
                en_[2] = (r_[0x0A] & 0x80) != 0;
                loadLen(2, 256 - r_[0x0B], (val & 0x40) != 0);
            } else {
                setLenEnable(2, 256 - r_[0x0B], (val & 0x40) != 0, now);
            }
            updateWave(trig);
            break;
        }
        case 0x10: loadLen(3, 64 - (val & 0x3F), (r_[0x13] & 0x40) != 0); break;
        case 0x11:
            if ((val & 0xF8) == 0) en_[3] = false;
            updateNoise(false);
            break;
        case 0x12: updateNoise(false); break;
        case 0x13: {
            const bool trig = (val & 0x80) != 0;
            if (trig) {
                en_[3] = (r_[0x11] & 0xF8) != 0;
                loadEnv(3, r_[0x11]);
                loadLen(3, 64 - (r_[0x10] & 0x3F), (val & 0x40) != 0);
            } else {
                setLenEnable(3, 64 - (r_[0x10] & 0x3F), (val & 0x40) != 0, now);
            }
            updateNoise(trig);
            break;
        }
        case 0x14:
        case 0x15: updateAll(); break;
        default: break;
        }
    }

    [[nodiscard]] std::uint64_t deadline() const override
    {
        std::uint64_t d = kNever;
        const std::uint64_t now = host_.now;
        for (int c = 0; c < 4; ++c) {
            if (!tr_[c].on) continue;
            if (lenEnd_[c] > now && lenEnd_[c] < d) d = lenEnd_[c];
            if (envEnd_[c] > now && envEnd_[c] < d) d = envEnd_[c];
        }
        return d;
    }

    void onDeadline(std::uint64_t /*when*/) override
    {
        updateAll();
    }

private:
    void loadLen(int c, int steps, bool lenEn)
    {
        lenSteps_[c] = std::max(1, steps);
        lenEnd_[c] = lenEn ? (host_.now + ticksFromSeconds(lenSteps_[c] / 256.0)) : kNever;
    }
    void setLenEnable(int c, int defaultSteps, bool lenEn, std::uint64_t now)
    {
        if (!lenEn) {
            lenEnd_[c] = kNever;
        } else if (lenEnd_[c] == kNever) {
            const int st = lenSteps_[c] > 0 ? lenSteps_[c] : std::max(1, defaultSteps);
            lenEnd_[c] = now + ticksFromSeconds(st / 256.0);
        }
    }
    void loadEnv(int c, std::uint8_t nrx2)
    {
        const int initVol = nrx2 >> 4;
        const bool up = (nrx2 & 0x08) != 0;
        const int period = nrx2 & 0x07;
        if (!up && period > 0 && initVol > 0) {
            envEnd_[c] = host_.now + ticksFromSeconds((initVol * period) / 64.0);
        } else {
            envEnd_[c] = kNever;
        }
    }
    [[nodiscard]] bool isAlive(int c) const
    {
        return en_[c] && (lenEnd_[c] == kNever || host_.now < lenEnd_[c]) &&
               (envEnd_[c] == kNever || host_.now < envEnd_[c]);
    }
    void updateAll()
    {
        updateSquare(0, false);
        updateSquare(1, false);
        updateWave(false);
        updateNoise(false);
    }
    void updateSquare(int i, bool retrig)
    {
        const int base = i * 5;
        const std::uint8_t nr1 = r_[base + 1];
        const std::uint8_t nr2 = r_[base + 2];
        const int freq = static_cast<int>(r_[base + 3]) | (static_cast<int>(r_[base + 4] & 7) << 8);
        const bool power = (r_[0x16] & 0x80) != 0;
        const bool routed = (r_[0x15] & (0x11u << i)) != 0;
        const int initVol = nr2 >> 4;
        const bool up = (nr2 & 8) != 0;
        const bool volOk = initVol > 0 || (up && (nr2 & 7) > 0);
        const bool audible = power && routed && isAlive(i) && volOk && freq >= 1 && freq <= 2041;
        const int midi = midiFromHz((clock_ / 32.0) / (2048.0 - freq));
        const auto inst = static_cast<std::uint8_t>(nr1 >> 6);
        const std::uint8_t vol = (initVol == 0 && up) ? std::uint8_t{0x40} : scaleVolume(initVol, 15);
        emitState(host_.rec, base_ + static_cast<std::size_t>(i), tr_[i], audible, midi, inst, vol,
                  retrig && audible);
    }
    void updateWave(bool retrig)
    {
        static constexpr std::uint8_t kWaveVol[4] = {0, 0x40, 0x20, 0x10};
        const bool power = (r_[0x16] & 0x80) != 0;
        const bool routed = (r_[0x15] & 0x44u) != 0;
        const bool dacOn = (r_[0x0A] & 0x80) != 0;
        const int vCode = (r_[0x0C] >> 5) & 3;
        const int freq = static_cast<int>(r_[0x0D]) | (static_cast<int>(r_[0x0E] & 7) << 8);
        const bool audible = power && routed && dacOn && isAlive(2) && vCode > 0 && freq >= 1 && freq <= 2045;
        const int midi = midiFromHz((clock_ / 64.0) / (2048.0 - freq));
        std::uint8_t inst = kValueNone;
        if (audible) {
            inst = (tr_[2].on && tr_[2].midi == midi && !retrig)
                       ? tr_[2].inst
                       : waveBank_.id(std::string(reinterpret_cast<const char*>(&r_[0x20]), 16));
        }
        emitState(host_.rec, base_ + 2, tr_[2], audible, midi, inst, kWaveVol[vCode], retrig && audible);
    }
    void updateNoise(bool retrig)
    {
        static constexpr unsigned kNoiseDiv[8] = {8, 16, 32, 48, 64, 80, 96, 112};
        const bool power = (r_[0x16] & 0x80) != 0;
        const bool routed = (r_[0x15] & 0x88u) != 0;
        const std::uint8_t nr2 = r_[0x11];
        const std::uint8_t nr3 = r_[0x12];
        const int initVol = nr2 >> 4;
        const bool up = (nr2 & 8) != 0;
        const bool volOk = initVol > 0 || (up && (nr2 & 7) > 0);
        const bool audible = power && routed && isAlive(3) && volOk;
        const unsigned period = kNoiseDiv[nr3 & 7] << (nr3 >> 4);
        const int midi = midiFromHzClamped(clock_ / (2.0 * std::max(1u, period)));
        const std::uint8_t inst = (nr3 & 8) ? 2 : 1;
        const std::uint8_t vol = (initVol == 0 && up) ? std::uint8_t{0x40} : scaleVolume(initVol, 15);
        emitState(host_.rec, base_ + 3, tr_[3], audible, midi, inst, vol, retrig && audible);
    }

    double clock_;
    std::uint8_t r_[0x30] = {};
    bool en_[4] = {};
    int lenSteps_[4] = {};
    std::uint64_t lenEnd_[4] = {kNever, kNever, kNever, kNever};
    std::uint64_t envEnd_[4] = {kNever, kNever, kNever, kNever};
    InstrumentBank waveBank_;
    Tracked tr_[4];
};

// --- HuC6280 PSG (VGM 0xB9 aa dd) --------------------------------------------------------------
class HuC6280 final : public ChipDecoder {
public:
    HuC6280(Host& h, std::size_t first, double clock)
        : ChipDecoder(h, first), clock_(clock > 0.0 ? clock : 3579545.0)
    {
        for (auto& c : ch_) {
            c.control = 0x40;
            c.balance = 0xFF;
        }
    }

    void write(std::uint8_t /*port*/, std::uint8_t reg, std::uint8_t val) override
    {
        switch (reg & 0x0F) {
        case 0x00: select_ = val & 7; break;
        case 0x01:
            masterBal_ = val;
            for (int i = 0; i < 6; ++i) update(i);
            break;
        case 0x02:
            if (select_ < 6) {
                ch_[select_].period = static_cast<std::uint16_t>((ch_[select_].period & 0xF00) | val);
                update(select_);
            }
            break;
        case 0x03:
            if (select_ < 6) {
                ch_[select_].period = static_cast<std::uint16_t>((ch_[select_].period & 0x0FF) | ((val & 0x0F) << 8));
                update(select_);
            }
            break;
        case 0x04:
            if (select_ < 6) {
                if ((ch_[select_].control & 0x40) && !(val & 0x40)) ch_[select_].index = 0;
                ch_[select_].control = val;
                update(select_);
            }
            break;
        case 0x05:
            if (select_ < 6) {
                ch_[select_].balance = val;
                update(select_);
            }
            break;
        case 0x06:
            if (select_ < 6 && !(ch_[select_].control & 0x40)) {
                ch_[select_].wave[ch_[select_].index & 0x1F] = val & 0x1F;
                ch_[select_].index = (ch_[select_].index + 1) & 0x1F;
            }
            break;
        case 0x07:
            if (select_ >= 4 && select_ < 6) {
                ch_[select_].noise = val;
                update(select_);
            }
            break;
        default: break;
        }
    }

private:
    struct Chan {
        std::uint16_t period = 0;
        std::uint8_t control = 0x40;
        std::uint8_t balance = 0xFF;
        std::uint8_t noise = 0;
        std::uint8_t index = 0;
        std::uint8_t wave[32] = {};
    };

    void update(int i)
    {
        const Chan& c = ch_[i];
        const int baseVol = (c.control & 0x1F) - 0x1E * 2;
        const int left = std::max(0, baseVol + ((c.balance >> 3) & 0x1E) + ((masterBal_ >> 3) & 0x1E));
        const int right = std::max(0, baseVol + ((c.balance << 1) & 0x1E) + ((masterBal_ << 1) & 0x1E));
        const int level = std::max(left, right); // 0..31
        const bool on = (c.control & 0xC0) == 0x80;
        const bool noiseMode = (i >= 4) && ((c.noise & 0x80) != 0);

        int midi = -1;
        std::uint8_t inst = kValueNone;
        bool audible = false;
        if (on && level > 0) {
            if (noiseMode) {
                const int nper = (32 - (c.noise & 0x1F)) * 32;
                midi = midiFromHzClamped(clock_ / (2.0 * std::max(1, nper)));
                inst = 254;
                audible = true;
            } else if (c.period >= 7) {
                midi = midiFromHz(clock_ / (32.0 * c.period));
                audible = midi >= 0;
                if (audible) {
                    inst = (tr_[i].on && tr_[i].midi == midi)
                               ? tr_[i].inst
                               : waveBank_.id(std::string(reinterpret_cast<const char*>(c.wave), 32));
                }
            }
        }
        emitState(host_.rec, base_ + static_cast<std::size_t>(i), tr_[i], audible, midi, inst, scaleVolume(level, 31));
    }

    double clock_;
    int select_ = 0;
    std::uint8_t masterBal_ = 0xFF;
    Chan ch_[6];
    InstrumentBank waveBank_;
    Tracked tr_[6];
};

// --- Atari POKEY (VGM 0xBB aa dd) --------------------------------------------------------------
class Pokey final : public ChipDecoder {
public:
    Pokey(Host& h, std::size_t first, double clock)
        : ChipDecoder(h, first), clock_(clock > 0.0 ? clock : 1789772.5)
    {
    }

    void write(std::uint8_t /*port*/, std::uint8_t reg, std::uint8_t val) override
    {
        const std::uint8_t r = reg & 0x0F;
        if (r < 8) {
            const int ch = r >> 1;
            if (r & 1) audc_[ch] = val;
            else audf_[ch] = val;
            updateAll();
        } else if (r == 8) {
            audctl_ = val;
            updateAll();
        }
    }

private:
    [[nodiscard]] int periodOf(int i) const noexcept
    {
        static constexpr std::uint8_t kFastBits[4] = {1u << 6, 1u << 4, 1u << 5, 1u << 3};
        const int divider = (audctl_ & 1) ? 114 : 28;
        const int reload = audf_[i];
        int period = (reload + 1) * divider;
        if (audctl_ & kFastBits[i]) {
            period = reload + 4;
            if (i & 1) {
                period = reload * 0x100 + audf_[i - 1] + 7;
                if (!(audctl_ & kFastBits[i - 1]))
                    period = (period - 6) * divider;
            }
        }
        return period;
    }

    void updateAll()
    {
        for (int i = 0; i < 4; ++i) {
            const std::uint8_t audc = audc_[i];
            const int vol = audc & 0x0F;
            const bool dacMode = (audc & 0x10) != 0;
            const bool pure = (audc & 0xA0) == 0xA0;
            const int period = periodOf(i);
            const bool audible = !dacMode && vol > 0 && period > 0 &&
                                 !(pure && period < static_cast<int>(clock_ / 24000.0));
            int midi = -1;
            if (audible) {
                double div = 2.0;
                if ((audc & 0xA0) == 0x20) div = 31.0;
                else if ((audc & 0xE0) == 0xC0) div = 15.0;
                const double hz = clock_ / (div * static_cast<double>(period));
                midi = pure ? midiFromHz(hz) : midiFromHzClamped(hz);
            }
            const auto inst = static_cast<std::uint8_t>((audc >> 5) & 7);
            emitState(host_.rec, base_ + static_cast<std::size_t>(i), tr_[i], audible && midi >= 0,
                      midi, inst, scaleVolume(vol, 15));
        }
    }

    double clock_;
    std::uint8_t audf_[4] = {};
    std::uint8_t audc_[4] = {};
    std::uint8_t audctl_ = 0;
    Tracked tr_[4];
};

} // namespace

// Instrument AY: bit0 = szum wmieszany, bit1 = obwiednia amplitudy, bit2 = ton wylaczony (sam szum) -> 0..7;
// 8 = 4-bitowy PCM programowy (ton i szum wylaczone, szybkie zapisy do rejestru amplitudy, np. SSG Ch3 w PC-98).
// Nuta: z okresu tonu (f = clock / (16 * okres)); przy samym szumie z okresu szumu (obcieta do 0..127); PCM = C-4.
// Glosnosc: amplituda 0..15 liniowo -> 0..0x40; tryb obwiedni i PCM = 0x40.
void AyCore::write(std::uint8_t reg, std::uint8_t val)
{
    if (reg > 15) return;
    r_[reg] = val;
    auto isPcmMode = [&](int c) {
        const bool toneOn = !(r_[7] & (1u << c));
        const bool noiseOn = !(r_[7] & (8u << c));
        if (noiseOn) return false;
        if (!toneOn) return true;
        const unsigned p = static_cast<unsigned>(r_[2 * c]) | (static_cast<unsigned>(r_[2 * c + 1] & 0x0F) << 8);
        return p <= 1;
    };
    if (reg <= 7) {
        for (int c = 0; c < 3; ++c) {
            if (!isPcmMode(c)) {
                pcmActive_[c] = false;
                pcmDeadline_[c] = kNever;
                pcmLastWrite_[c] = kNever;
            }
        }
    } else if (reg >= 8 && reg <= 10) {
        const int c = reg - 8;
        const bool env = (val & 0x10) != 0;
        const std::uint8_t amp = val & 0x0F;
        if (isPcmMode(c) && !env) {
            if (amp != pcmLastAmp_[c]) {
                if (pcmLastWrite_[c] != kNever && host_.now >= pcmLastWrite_[c] &&
                    (host_.now - pcmLastWrite_[c]) <= kPcmWindowTicks) {
                    pcmActive_[c] = true;
                    pcmDeadline_[c] = host_.now + kPcmIdleTicks;
                }
                pcmLastWrite_[c] = host_.now;
                pcmLastAmp_[c] = amp;
            } else if (pcmActive_[c]) {
                pcmDeadline_[c] = host_.now + kPcmIdleTicks;
            }
        } else {
            pcmActive_[c] = false;
            pcmDeadline_[c] = kNever;
            pcmLastWrite_[c] = kNever;
        }
    }
    if (reg <= 10) {
        for (int c = 0; c < 3; ++c) update(c);
    }
}

std::uint64_t AyCore::deadline() const
{
    std::uint64_t d = kNever;
    for (int c = 0; c < 3; ++c)
        if (pcmActive_[c]) d = std::min(d, pcmDeadline_[c]);
    return d;
}

void AyCore::onDeadline(std::uint64_t when)
{
    for (int c = 0; c < 3; ++c) {
        if (pcmActive_[c] && pcmDeadline_[c] <= when) {
            pcmActive_[c] = false;
            pcmDeadline_[c] = kNever;
            pcmLastWrite_[c] = kNever;
            update(c);
        }
    }
}

void AyCore::update(int c)
{
    const bool toneOn = !(r_[7] & (1u << c));
    const bool noiseOn = !(r_[7] & (8u << c));
    const std::uint8_t v = r_[8 + c];
    const bool env = (v & 0x10) != 0;
    const int amp = v & 0x0F;
    const unsigned toneP = static_cast<unsigned>(r_[2 * c]) | (static_cast<unsigned>(r_[2 * c + 1] & 0x0F) << 8);
    if (!noiseOn && (!toneOn || toneP <= 1)) {
        if (pcmActive_[c]) {
            emitState(host_.rec, base_ + static_cast<std::size_t>(c), tr_[c], true, 60, 8, 0x40);
        } else {
            emitState(host_.rec, base_ + static_cast<std::size_t>(c), tr_[c], false, 60, 8, 0);
        }
        return;
    }
    const bool audible = env || amp > 0;
    int midi;
    if (toneOn) {
        const unsigned p = toneP ? toneP : 1u;
        midi = midiFromHz(clock_ / (16.0 * p));
    } else {
        unsigned p = r_[6] & 0x1F;
        if (p == 0) p = 1;
        midi = midiFromHzClamped(clock_ / (16.0 * p));
    }
    const std::uint8_t inst = static_cast<std::uint8_t>((noiseOn ? 1 : 0) | (env ? 2 : 0) | (toneOn ? 0 : 4));
    const std::uint8_t vol = env ? std::uint8_t{0x40} : scaleVolume(amp, 15);
    emitState(host_.rec, base_ + static_cast<std::size_t>(c), tr_[c], audible, midi, inst, vol);
}

std::unique_ptr<ChipDecoder> makeSn76489(Host& h, std::size_t first, std::uint32_t clockHz, std::uint32_t flags)
{
    // flags bit 27 = bit 3 bajtu 0x2B naglowka (clkDiv: 1 = SN76494/SN94624, 0 = dzielnik 8).
    return std::make_unique<Sn76489>(h, first, static_cast<double>(clockHz), (flags & (1u << 27)) != 0);
}

std::unique_ptr<ChipDecoder> makeAy8910(Host& h, std::size_t first, std::uint32_t clockHz)
{
    return std::make_unique<AyDecoder>(h, first, static_cast<double>(clockHz));
}

std::unique_ptr<ChipDecoder> makeK051649(Host& h, std::size_t first, std::uint32_t clockHz)
{
    return std::make_unique<Scc>(h, first, static_cast<double>(clockHz));
}

std::unique_ptr<ChipDecoder> makeGameBoyDmg(Host& h, std::size_t first, std::uint32_t clockHz)
{
    return std::make_unique<GameBoyDmg>(h, first, static_cast<double>(clockHz));
}

std::unique_ptr<ChipDecoder> makeHuC6280(Host& h, std::size_t first, std::uint32_t clockHz)
{
    return std::make_unique<HuC6280>(h, first, static_cast<double>(clockHz));
}

std::unique_ptr<ChipDecoder> makePokey(Host& h, std::size_t first, std::uint32_t clockHz)
{
    return std::make_unique<Pokey>(h, first, static_cast<double>(clockHz));
}

} // namespace vgmplay::chipstate::detail
