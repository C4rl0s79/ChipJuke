// vgmplay - modul format: rozpoznawanie i pre-walidacja strumieni S98, DRO i GYM dla libvgm.
// Blokuje bledy pamieci/UB w S98Player, DROPlayer i GYMPlayer (niezaufane liczniki urzadzen,
// przesuniecia bitowe ReadVarInt >= 32, uciete operandy na koncu pliku, niesprawdzany rozmiar
// zlib w GYMX) przed przekazaniem bufora do libvgm.
#include "vgmplay/format.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif
#include <zlib.h>

#include "internal.hpp"

namespace vgmplay::format {
namespace {

[[nodiscard]] constexpr bool isBidiCp(std::uint32_t cp) noexcept
{
    return cp == 0x061C || cp == 0x200E || cp == 0x200F ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

void appendUtf8Cp(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

[[nodiscard]] constexpr std::size_t utf8CpLen(std::uint32_t cp) noexcept
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
}

[[nodiscard]] bool isValidUtf8(std::string_view s) noexcept
{
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<std::uint8_t>(s[i]);
        if (b0 < 0x80) { ++i; continue; }
        if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 >= s.size()) return false;
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            if ((b1 & 0xC0) != 0x80 || (((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu)) < 0x80) return false;
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(s[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            const std::uint32_t v = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            if (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF)) return false;
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(s[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(s[i + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            const std::uint32_t v =
                ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (v < 0x10000 || v > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::string decodeShiftJisOrLatin1ToUtf8(std::string_view raw, std::uint32_t codePage)
{
    if (raw.empty() || isValidUtf8(raw)) return std::string(raw);
#if defined(_WIN32)
    const int wlen = MultiByteToWideChar(codePage, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wlen > 0) {
        std::wstring ws(static_cast<std::size_t>(wlen), L'\0');
        MultiByteToWideChar(codePage, 0, raw.data(), static_cast<int>(raw.size()), ws.data(), wlen);
        const int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.data(), wlen, nullptr, 0, nullptr, nullptr);
        if (ulen > 0) {
            std::string u8(static_cast<std::size_t>(ulen), '\0');
            WideCharToMultiByte(CP_UTF8, 0, ws.data(), wlen, u8.data(), ulen, nullptr, nullptr);
            return u8;
        }
    }
#else
    (void)codePage;
#endif
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) appendUtf8Cp(out, c);
    return out;
}

detail::Utf8Result sanitizeTagStr(std::string_view utf8, std::uint32_t maxBytes, bool allowLf = false)
{
    detail::Utf8Result r;
    while (!utf8.empty() && (utf8.back() == ' ' || utf8.back() == '\t' || utf8.back() == '\r' || utf8.back() == '\n'))
        utf8.remove_suffix(1);
    r.text.reserve(std::min<std::size_t>(utf8.size(), maxBytes));

    std::size_t i = 0;
    while (i < utf8.size()) {
        const auto b0 = static_cast<std::uint8_t>(utf8[i]);
        std::uint32_t cp = 0;
        std::size_t step = 1;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
            if ((b1 & 0xC0) == 0x80) {
                const std::uint32_t v = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (v >= 0x80) { cp = v; step = 2; }
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(utf8[i + 2]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                const std::uint32_t v = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (v >= 0x800 && (v < 0xD800 || v > 0xDFFF)) { cp = v; step = 3; }
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(utf8[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(utf8[i + 3]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
                const std::uint32_t v =
                    ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; step = 4; }
            }
        }
        if (cp == 0 && b0 >= 0x80) { cp = 0xFFFD; r.sanitized = true; }
        i += step;

        if (cp == '\r') {
            if (allowLf) {
                if (i < utf8.size() && utf8[i] == '\n') continue;
                cp = '\n';
            } else {
                cp = ' ';
                r.sanitized = true;
            }
        } else if (cp == '\n') {
            if (!allowLf) { cp = ' '; r.sanitized = true; }
        } else if (cp == '\t') {
            cp = ' ';
        } else if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || isBidiCp(cp)) {
            r.sanitized = true;
            continue;
        }

        const std::size_t need = utf8CpLen(cp);
        if (r.text.size() + need > maxBytes) {
            r.truncated = true;
            break;
        }
        appendUtf8Cp(r.text, cp);
    }
    while (!r.text.empty() && r.text.back() == ' ') r.text.pop_back();
    return r;
}

void setTagField(std::string& dst, Gd3Tag& tags, std::string_view raw, std::uint32_t fallbackCp,
                 std::uint32_t maxBytes, bool allowLf = false)
{
    if (raw.empty()) return;
    const std::string u8 = decodeShiftJisOrLatin1ToUtf8(raw, fallbackCp);
    auto s = sanitizeTagStr(u8, maxBytes, allowLf);
    if (s.sanitized) tags.sanitized = true;
    if (s.truncated) tags.truncated = true;
    if (!s.text.empty()) dst = std::move(s.text);
}

[[nodiscard]] std::string lowerAsciiKey(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

// Bezpieczna konwersja s98Ticks * (tickMult / tickDiv) * 44100 bez przepelnienia UINT64 i bez bledu float.
[[nodiscard]] std::uint64_t s98TicksToVgmSamples(std::uint64_t ticks, std::uint32_t mult, std::uint32_t div) noexcept
{
    if (ticks == 0 || mult == 0 || div == 0) return 0;
    const std::uint64_t numFactor = static_cast<std::uint64_t>(mult) * static_cast<std::uint64_t>(kVgmSampleRate);
    if (numFactor != 0 && ticks <= (std::numeric_limits<std::uint64_t>::max)() / numFactor)
        return (ticks * numFactor) / static_cast<std::uint64_t>(div);
    const long double samples =
        (static_cast<long double>(ticks) * static_cast<long double>(numFactor)) / static_cast<long double>(div);
    if (samples >= static_cast<long double>((std::numeric_limits<std::uint64_t>::max)() / 2))
        return (std::numeric_limits<std::uint64_t>::max)() / 2;
    return static_cast<std::uint64_t>(samples + 0.5L);
}

// ---- S98 ----------------------------------------------------------------------------------------

Result<LibvgmExtraInfo> parseS98(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() < 0x20)
        return makeError(ErrorCode::Truncated, "S98 file shorter than 32-byte header", 0);
    if (std::memcmp(f.data(), "S98", 3) != 0)
        return makeError(ErrorCode::BadSignature, "missing S98 signature", 0);
    if (f[3] < '0' || f[3] > '3')
        return makeError(ErrorCode::UnsupportedVersion, "unsupported S98 header version", 3);

    const std::uint8_t ver = static_cast<std::uint8_t>(f[3] - '0');
    std::uint32_t tickMult = ver == 0 ? 0u : detail::rd32(&f[0x04]);
    std::uint32_t tickDiv = ver <= 1 ? 0u : detail::rd32(&f[0x08]);
    const std::uint32_t compr = detail::rd32(&f[0x0C]);
    const std::uint32_t tagOfs = detail::rd32(&f[0x10]);
    const std::uint32_t dataOfs = detail::rd32(&f[0x14]);
    std::uint32_t loopOfs = detail::rd32(&f[0x18]);

    if (compr != 0)
        return makeError(ErrorCode::UnsupportedVersion, "internal S98 v1 compression is not supported", 0x0C);
    if (tickMult == 0) tickMult = 10;
    if (tickDiv == 0) tickDiv = 1000;
    if (tickMult > 100'000'000u || tickDiv > 100'000'000u)
        return makeError(ErrorCode::BadHeader, "S98 tick rate out of range", 0x04);

    struct RawS98Dev {
        std::uint32_t devType = 0;
        std::uint32_t clock = 0;
    };
    std::vector<RawS98Dev> rawDevs;
    std::size_t minDataOfs = 0x20;

    if (ver == 2) {
        std::size_t pos = 0x20;
        for (std::size_t n = 0; ; ++n, pos += 0x10) {
            if (pos + 0x10 > f.size())
                return makeError(ErrorCode::Truncated, "unterminated S98 v2 device table", pos);
            const std::uint32_t dt = detail::rd32(&f[pos]);
            if (dt == 0) { minDataOfs = pos + 0x10; break; }
            if (n >= 16) return makeError(ErrorCode::LimitExceeded, "too many S98 devices", pos); // jak v3: maks. 16
            rawDevs.push_back({dt, detail::rd32(&f[pos + 0x04])});
        }
    } else if (ver == 3) {
        const std::uint32_t devCount = detail::rd32(&f[0x1C]);
        if (devCount > 16)
            return makeError(ErrorCode::LimitExceeded, "too many S98 v3 devices", 0x1C);
        minDataOfs = 0x20 + static_cast<std::size_t>(devCount) * 0x10u;
        if (minDataOfs > f.size())
            return makeError(ErrorCode::Truncated, "S98 v3 device table exceeds file size", 0x1C);
        rawDevs.reserve(devCount);
        for (std::uint32_t i = 0; i < devCount; ++i) {
            const std::size_t pos = 0x20 + static_cast<std::size_t>(i) * 0x10u;
            rawDevs.push_back({detail::rd32(&f[pos]), detail::rd32(&f[pos + 0x04])});
        }
    }
    if (rawDevs.empty()) rawDevs.push_back({4u /*S98DEV_OPNA*/, 7987200u});

    if (dataOfs < minDataOfs || dataOfs > f.size())
        return makeError(ErrorCode::BadHeader, "S98 data offset out of bounds", 0x14);

    LibvgmExtraInfo out;
    out.format = TrackFormat::S98;
    out.header.versionBcd = static_cast<std::uint32_t>(ver) << 8;
    out.header.dataOffset = dataOfs;
    out.header.dataEnd = f.size();
    out.header.eofOffset = f.size();
    out.header.fileSize = f.size();

    std::uint8_t instCount[static_cast<std::size_t>(ChipType::Count_)] = {};
    std::uint8_t opl3InstForSlot[16];
    std::memset(opl3InstForSlot, 0xFF, sizeof(opl3InstForSlot));

    for (std::size_t i = 0; i < rawDevs.size(); ++i) {
        ChipType ct = ChipType::Unknown;
        std::uint32_t clk = rawDevs[i].clock;
        std::uint32_t flags = 0;
        switch (rawDevs[i].devType) {
        case 1:  ct = ChipType::AY8910; clk /= 2; break;   // YM2149 z PIN26_LOW (efektywny zegar /2)
        case 2:  ct = ChipType::YM2203; break;
        case 3:  ct = ChipType::YM2612; break;
        case 4:  ct = ChipType::YM2608; break;
        case 5:  ct = ChipType::YM2151; break;
        case 6:  ct = ChipType::YM2413; break;
        case 7:  ct = ChipType::YM3526; break;
        case 8:  ct = ChipType::YM3812; break;
        case 9:  ct = ChipType::YMF262; break;
        case 15: ct = ChipType::AY8910; clk /= 2; break;   // S98Player dzieli zegar AY8910 przez 2
        case 16: ct = ChipType::SN76496; flags = (16u << 16) | 9u; break;
        default:
            return makeError(ErrorCode::UnsupportedVersion, "unsupported S98 device type", 0x20 + i * 0x10u);
        }
        if (clk < 1000u || clk > limits.maxChipClockHz)
            return makeError(ErrorCode::BadHeader, "S98 chip clock out of allowed range", 0x20 + i * 0x10u + 4u);

        const auto tidx = static_cast<std::size_t>(ct);
        const std::uint8_t inst = instCount[tidx]++;
        if (inst >= limits.maxInstancesPerChip)
            return makeError(ErrorCode::LimitExceeded, "more than 2 instances of the same chip in S98");

        if (ct == ChipType::YMF262 && i < 16) opl3InstForSlot[i] = inst;
        out.header.chips.push_back(ChipEntry{ct, inst, clk, flags, 0});
    }

    if (loopOfs != 0 && (loopOfs < dataOfs || loopOfs >= f.size())) {
        out.header.warnings.push_back({WarningCode::Other, 0x18, "invalid S98 loop offset ignored"});
        loopOfs = 0;
    }

    // Skan strumienia komend S98.
    std::uint64_t s98Ticks = 0;
    std::uint64_t loopStartTicks = 0;
    bool sawLoopPos = false;
    std::uint8_t opl3New[2] = {0, 0};

    std::size_t pos = dataOfs;
    const std::size_t streamEnd = (tagOfs > dataOfs && tagOfs < f.size()) ? tagOfs : f.size();
    // Uwaga: S98Player::DoCommand czyta do DataLoader_GetSize, ale prawidlowy strumien konczy sie 0xFD przed tagOfs.
    while (pos < f.size()) {
        if (loopOfs != 0 && pos == loopOfs) {
            loopStartTicks = s98Ticks;
            sawLoopPos = true;
        }
        if (++out.stream.commandCount > limits.maxCommands)
            return makeError(ErrorCode::LimitExceeded, "S98 command count limit exceeded", pos);

        const std::uint8_t cmd = f[pos++];
        if (cmd == 0xFF) {
            ++s98Ticks;
        } else if (cmd == 0xFE) {
            std::uint32_t val = 0;
            unsigned shift = 0;
            for (;;) {
                if (pos >= f.size())
                    return makeError(ErrorCode::Truncated, "truncated S98 varint delay", pos);
                if (shift >= 28) {
                    const std::uint8_t b = f[pos++];
                    if ((b & 0x80u) != 0 || (b & 0x7Fu) > 0x0Fu)
                        return makeError(ErrorCode::BadCommandStream, "S98 varint overflow", pos - 1);
                    val |= static_cast<std::uint32_t>(b & 0x0Fu) << 28;
                    break;
                }
                const std::uint8_t b = f[pos++];
                val |= static_cast<std::uint32_t>(b & 0x7Fu) << shift;
                if ((b & 0x80u) == 0) break;
                shift += 7;
            }
            s98Ticks += 2ull + val;
        } else if (cmd == 0xFD) {
            out.stream.hasEndCommand = true;
            break;
        } else if (cmd < 0x80) {
            if (pos + 2 > f.size())
                return makeError(ErrorCode::Truncated, "truncated S98 register write", pos - 1);
            const std::uint8_t slot = cmd >> 1;
            const std::uint8_t port = cmd & 1u;
            const std::uint8_t reg = f[pos];
            const std::uint8_t dat = f[pos + 1];
            pos += 2;
            if (slot < 16 && opl3InstForSlot[slot] < 2 && port == 1) {
                const std::uint8_t oi = opl3InstForSlot[slot];
                if (reg == 0x05) opl3New[oi] = dat & 0x01u;
                else if (reg == 0x04 && opl3New[oi]) out.stream.opl3FourOp[oi] |= static_cast<std::uint8_t>(dat & 0x3Fu);
            }
        } else {
            // Jesli po braku 0xFD weszliśmy w obszar tagow, konczymy z ostrzezeniem tylko gdy pos >= streamEnd;
            // w samym strumieniu nieznane bajty 0x80..0xFC sa bledem (S98Player potraktowalby je jako slot >= 64).
            return makeError(ErrorCode::BadCommandStream, "invalid S98 command byte", pos - 1);
        }
        (void)streamEnd;
    }

    if (!out.stream.hasEndCommand)
        out.stream.warnings.push_back({WarningCode::EndsEarly, pos, "S98 stream has no 0xFD end marker"});

    out.stream.totalSamples = s98TicksToVgmSamples(s98Ticks, tickMult, tickDiv);
    if (out.stream.totalSamples > limits.maxTotalSamples)
        return makeError(ErrorCode::LimitExceeded, "S98 duration exceeds maximum limit");

    if (loopOfs != 0 && sawLoopPos && loopStartTicks < s98Ticks) {
        out.stream.loopStartSample = s98TicksToVgmSamples(loopStartTicks, tickMult, tickDiv);
        if (out.stream.loopStartSample < out.stream.totalSamples) {
            const std::uint64_t loopTicks = out.stream.totalSamples - out.stream.loopStartSample;
            out.header.loopOffset = loopOfs;
            out.header.loopSamples = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(loopTicks, (std::numeric_limits<std::uint32_t>::max)()));
        }
    }

    // Tagi S98 (niekrytyczne).
    if (tagOfs > 0 && tagOfs < f.size()) {
        const char* start = reinterpret_cast<const char*>(&f[tagOfs]);
        const std::size_t rem = f.size() - tagOfs;
        const auto* nul = static_cast<const char*>(std::memchr(start, '\0', rem));
        const std::size_t len = nul ? static_cast<std::size_t>(nul - start) : rem;
        std::string_view tagRaw(start, len);
        if (ver < 3) {
            setTagField(out.tags.trackEn, out.tags, tagRaw, 932u, limits.maxTagFieldBytes);
        } else if (tagRaw.size() >= 5 &&
                   (tagRaw.substr(0, 5) == "[S98]" || tagRaw.substr(0, 5) == "[s98]")) {
            tagRaw.remove_prefix(5);
            bool isUtf8 = false;
            if (tagRaw.size() >= 3 &&
                static_cast<std::uint8_t>(tagRaw[0]) == 0xEF &&
                static_cast<std::uint8_t>(tagRaw[1]) == 0xBB &&
                static_cast<std::uint8_t>(tagRaw[2]) == 0xBF) {
                tagRaw.remove_prefix(3);
                isUtf8 = true;
            }
            const std::uint32_t cp = isUtf8 ? 65001u : 932u;
            while (!tagRaw.empty()) {
                const std::size_t nl = tagRaw.find('\n');
                std::string_view line = nl == std::string_view::npos ? tagRaw : tagRaw.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                const std::size_t eq = line.find('=');
                if (eq != std::string_view::npos) {
                    const std::string key = lowerAsciiKey(line.substr(0, eq));
                    const std::string_view val = line.substr(eq + 1);
                    if (key == "title") setTagField(out.tags.trackEn, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "artist") setTagField(out.tags.authorEn, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "game") setTagField(out.tags.gameEn, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "year") setTagField(out.tags.releaseDate, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "system") setTagField(out.tags.systemEn, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "s98by") setTagField(out.tags.converter, out.tags, val, cp, limits.maxTagFieldBytes);
                    else if (key == "comment") setTagField(out.tags.notes, out.tags, val, cp, limits.maxTagFieldBytes, true);
                }
                if (nl == std::string_view::npos) break;
                tagRaw.remove_prefix(nl + 1);
            }
        }
        out.tags.present = !out.tags.trackEn.empty() || !out.tags.authorEn.empty() ||
                           !out.tags.gameEn.empty() || !out.tags.systemEn.empty() ||
                           !out.tags.releaseDate.empty() || !out.tags.converter.empty() ||
                           !out.tags.notes.empty();
        if (out.tags.truncated)
            out.header.warnings.push_back({WarningCode::TagTruncated, tagOfs, "S98 tag truncated"});
        if (out.tags.sanitized)
            out.header.warnings.push_back({WarningCode::TagSanitized, tagOfs, "S98 tag sanitized"});
    }

    return out;
}

// ---- DRO ----------------------------------------------------------------------------------------

Result<LibvgmExtraInfo> parseDro(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() < 0x11)
        return makeError(ErrorCode::Truncated, "DRO file shorter than minimal header", 0);
    if (std::memcmp(f.data(), "DBRAWOPL", 8) != 0)
        return makeError(ErrorCode::BadSignature, "missing DBRAWOPL signature", 0);

    std::uint16_t verMajor = 0;
    std::uint16_t verMinor = 0;
    const std::uint32_t tempLng = detail::rd32(&f[0x08]);
    if ((tempLng & 0xFF00FF00u) != 0) {
        verMajor = 0;
        verMinor = 0;
    } else if ((tempLng & 0x0000FFFFu) == 0) {
        verMinor = detail::rd16(&f[0x08]);
        verMajor = detail::rd16(&f[0x0A]);
    } else {
        verMajor = detail::rd16(&f[0x08]);
        verMinor = detail::rd16(&f[0x0A]);
    }
    if (verMajor > 2)
        return makeError(ErrorCode::UnsupportedVersion, "unsupported DRO version", 0x08);

    std::uint32_t lengthMs = 0;
    std::uint8_t hwType = 0;
    std::uint8_t cmdDlyShort = 0;
    std::uint8_t cmdDlyLong = 1;
    std::uint8_t regCmdCnt = 0;
    std::uint8_t regCmdMap[0x80] = {};
    std::size_t dataOfs = 0;

    if (verMajor == 0) {
        lengthMs = detail::rd32(&f[0x08]);
        hwType = f[0x10];
        dataOfs = 0x11;
        if (hwType == 1) hwType = 2;
        else if (hwType == 2) hwType = 1;
    } else if (verMajor == 1) {
        if (f.size() < 0x18)
            return makeError(ErrorCode::Truncated, "DRO v1 header truncated", 0);
        lengthMs = detail::rd32(&f[0x0C]);
        const std::uint32_t hw32 = detail::rd32(&f[0x14]);
        if (hw32 > 2) return makeError(ErrorCode::BadHeader, "invalid DRO v1 hardware type", 0x14);
        hwType = static_cast<std::uint8_t>(hw32);
        if (hwType == 1) hwType = 2;
        else if (hwType == 2) hwType = 1;
        dataOfs = 0x18;
    } else {
        if (f.size() < 0x1A)
            return makeError(ErrorCode::Truncated, "DRO v2 header truncated", 0);
        lengthMs = detail::rd32(&f[0x10]);
        hwType = f[0x14];
        const std::uint8_t dataFmt = f[0x15];
        const std::uint8_t compr = f[0x16];
        cmdDlyShort = f[0x17];
        cmdDlyLong = f[0x18];
        regCmdCnt = f[0x19];
        if (hwType > 2) return makeError(ErrorCode::BadHeader, "invalid DRO v2 hardware type", 0x14);
        if (dataFmt != 0 || compr != 0)
            return makeError(ErrorCode::UnsupportedVersion, "unsupported DRO v2 format or compression", 0x15);
        if (regCmdCnt > 0x80)
            return makeError(ErrorCode::BadHeader, "DRO v2 register map exceeds 128 entries", 0x19);
        dataOfs = 0x1A + static_cast<std::size_t>(regCmdCnt);
        if (dataOfs > f.size())
            return makeError(ErrorCode::Truncated, "DRO v2 register codemap truncated", 0x1A);
        if (regCmdCnt > 0) std::memcpy(regCmdMap, &f[0x1A], regCmdCnt);
    }
    if (hwType > 2)
        return makeError(ErrorCode::BadHeader, "invalid DRO hardware type");

    // Replikacja ScanInitBlock z DROPlayer (wykrywanie OPL3 dla DualOPL2 w v2 + koniec bloku init w v1).
    bool initReg105Set = false;
    std::uint8_t initOpl3Enable = 0;
    std::size_t initBlkEndOfs = dataOfs;
    if (verMajor < 2) {
        std::size_t p = dataOfs;
        std::uint8_t selPort = 0;
        std::uint16_t lastReg = 0;
        while (p < f.size()) {
            const std::uint8_t c = f[p];
            if (c == 0x02 || c == 0x03) { selPort = c & 1u; ++p; continue; }
            if (p + 2 > f.size()) break;
            const std::uint16_t curReg = static_cast<std::uint16_t>((selPort << 8) | c);
            if (curReg < lastReg) break;
            if (curReg == 0x105) { initReg105Set = true; initOpl3Enable = f[p + 1]; }
            lastReg = curReg;
            p += 2;
        }
        while (p < f.size()) {
            const std::uint8_t c = f[p];
            if (c == 0x00 || c == 0x01) break;
            if (c == 0x02 || c == 0x03) { selPort = c & 1u; ++p; continue; }
            if (p + 2 > f.size()) break;
            if (c == 0x04 && f[p + 1] < 0x08) break;
            const std::uint16_t curReg = static_cast<std::uint16_t>((selPort << 8) | c);
            if (curReg == 0x105) { initReg105Set = true; initOpl3Enable = f[p + 1]; }
            p += 2;
        }
        initBlkEndOfs = p;
    } else {
        std::size_t p = dataOfs;
        while (p + 2 <= f.size()) {
            const std::uint8_t c = f[p];
            if (c == cmdDlyShort || c == cmdDlyLong) break;
            if ((c & 0x7Fu) >= regCmdCnt) break;
            const std::uint16_t curReg =
                static_cast<std::uint16_t>(((c & 0x80u) << 1) | regCmdMap[c & 0x7Fu]);
            if (curReg == 0x105) { initReg105Set = true; initOpl3Enable = f[p + 1]; }
            p += 2;
        }
        initBlkEndOfs = p;
    }

    std::uint8_t realHwType = hwType;
    if (verMajor >= 2 && realHwType == 1 /*DUALOPL2*/ && initReg105Set && (initOpl3Enable & 1u))
        realHwType = 2 /*OPL3*/;

    LibvgmExtraInfo out;
    out.format = TrackFormat::Dro;
    out.header.versionBcd = (static_cast<std::uint32_t>(verMajor & 0xFFu) << 8) | (verMinor & 0xFFu);
    out.header.dataOffset = dataOfs;
    out.header.dataEnd = f.size();
    out.header.eofOffset = f.size();
    out.header.fileSize = f.size();

    if (realHwType == 0) {
        out.header.chips.push_back(ChipEntry{ChipType::YM3812, 0, 3579545u, 0, 0});
    } else if (realHwType == 1) {
        out.header.chips.push_back(ChipEntry{ChipType::YM3812, 0, 3579545u, 0, 0});
        out.header.chips.push_back(ChipEntry{ChipType::YM3812, 1, 3579545u, 0, 0});
    } else {
        out.header.chips.push_back(ChipEntry{ChipType::YMF262, 0, 14318180u, 0, 0});
    }

    out.tags.systemEn = "MS-DOS (OPL)";
    out.tags.present = true;

    std::uint64_t totalMs = 0;
    std::uint8_t opl3New = (realHwType == 2 && (initOpl3Enable & 1u)) ? 1u : 0u;

    if (verMajor < 2) {
        std::size_t pos = dataOfs;
        std::uint8_t selPort = 0;
        while (pos < f.size()) {
            if (++out.stream.commandCount > limits.maxCommands)
                return makeError(ErrorCode::LimitExceeded, "DRO command count limit exceeded", pos);
            const std::size_t cmdStart = pos;
            std::uint8_t cmd = f[pos++];
            if (cmd == 0x00) {
                if (pos >= f.size())
                    return makeError(ErrorCode::Truncated, "truncated DRO v1 short delay", cmdStart);
                totalMs += 1ull + f[pos++];
                continue;
            }
            if (cmd == 0x01) {
                bool isDelay = pos > initBlkEndOfs;
                if (isDelay) {
                    if (pos + 2 > f.size())
                        return makeError(ErrorCode::Truncated, "truncated DRO v1 long delay", cmdStart);
                    if (!(f[pos] & ~0x20u) && (f[pos + 1] == 0x08 || f[pos + 1] >= 0x20))
                        isDelay = false;
                }
                if (isDelay) {
                    totalMs += 1ull + detail::rd16(&f[pos]);
                    pos += 2;
                    continue;
                }
            } else if (cmd == 0x02 || cmd == 0x03) {
                selPort = cmd & 1u;
                continue;
            } else if (cmd == 0x04) {
                if (pos >= f.size())
                    return makeError(ErrorCode::Truncated, "truncated DRO v1 escape", cmdStart);
                if (f[pos] < 0x08 && pos > initBlkEndOfs) {
                    cmd = f[pos++];
                }
            }
            if (pos >= f.size())
                return makeError(ErrorCode::Truncated, "truncated DRO v1 register value", cmdStart);
            const std::uint8_t val = f[pos++];
            if (realHwType == 2 && selPort == 1) {
                if (cmd == 0x05) opl3New = val & 1u;
                else if (cmd == 0x04 && opl3New) out.stream.opl3FourOp[0] |= static_cast<std::uint8_t>(val & 0x3Fu);
            }
        }
    } else {
        if (((f.size() - dataOfs) & 1u) != 0)
            return makeError(ErrorCode::Truncated, "DRO v2 stream has odd byte length", f.size() - 1);
        for (std::size_t pos = dataOfs; pos + 2 <= f.size(); pos += 2) {
            if (++out.stream.commandCount > limits.maxCommands)
                return makeError(ErrorCode::LimitExceeded, "DRO v2 command count limit exceeded", pos);
            const std::uint8_t code = f[pos];
            const std::uint8_t val = f[pos + 1];
            if (code == cmdDlyShort) {
                totalMs += 1ull + val;
            } else if (code == cmdDlyLong) {
                totalMs += static_cast<std::uint64_t>(1u + val) << 8;
            } else {
                const std::uint8_t port = (code & 0x80u) >> 7;
                const std::uint8_t idx = code & 0x7Fu;
                if (idx < regCmdCnt) {
                    const std::uint8_t reg = regCmdMap[idx];
                    if (realHwType == 2 && port == 1) {
                        if (reg == 0x05) opl3New = val & 1u;
                        else if (reg == 0x04 && opl3New) out.stream.opl3FourOp[0] |= static_cast<std::uint8_t>(val & 0x3Fu);
                    }
                }
            }
        }
    }

    const std::uint64_t effectiveMs = totalMs > 0 ? totalMs : static_cast<std::uint64_t>(lengthMs);
    const std::uint64_t vgmSamples =
        (effectiveMs / 1000ull) * kVgmSampleRate + (effectiveMs % 1000ull) * kVgmSampleRate / 1000ull;
    if (vgmSamples > limits.maxTotalSamples)
        return makeError(ErrorCode::LimitExceeded, "DRO duration exceeds maximum limit");

    out.stream.totalSamples = vgmSamples;
    out.stream.hasEndCommand = true;
    return out;
}

// ---- GYM ----------------------------------------------------------------------------------------

Result<ByteBuffer> inflateGymPayload(std::span<const std::uint8_t> compr, const Limits& limits)
{
    z_stream zs{};
    if (inflateInit2(&zs, 15 | 32) != Z_OK)
        return makeError(ErrorCode::DecompressionFailed, "zlib inflateInit2 failed for GYMX");

    ByteBuffer out;
    std::uint8_t chunk[32768];
    zs.next_in = const_cast<Bytef*>(compr.data());
    zs.avail_in = static_cast<uInt>(std::min<std::size_t>(compr.size(), (std::numeric_limits<uInt>::max)()));
    std::size_t inOffset = zs.avail_in;

    int rc = Z_OK;
    while (rc == Z_OK) {
        if (zs.avail_in == 0 && inOffset < compr.size()) {
            const std::size_t step = std::min<std::size_t>(compr.size() - inOffset, (std::numeric_limits<uInt>::max)());
            zs.next_in = const_cast<Bytef*>(compr.data() + inOffset);
            zs.avail_in = static_cast<uInt>(step);
            inOffset += step;
        }
        zs.next_out = chunk;
        zs.avail_out = sizeof(chunk);
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            inflateEnd(&zs);
            return makeError(ErrorCode::DecompressionFailed, "corrupted zlib stream in GYMX");
        }
        const std::size_t got = sizeof(chunk) - zs.avail_out;
        if (got > 0) {
            if (out.size() + got > limits.maxDecompressedBytes - 0x1ACu) {
                inflateEnd(&zs);
                return makeError(ErrorCode::TooLarge, "decompressed GYMX exceeds size limit");
            }
            if (out.size() + got > (1u << 20) && !compr.empty() &&
                (out.size() + got) / compr.size() > limits.maxDecompressRatio) {
                inflateEnd(&zs);
                return makeError(ErrorCode::TooLarge, "GYMX decompression ratio exceeded");
            }
            out.insert(out.end(), chunk, chunk + got);
        }
        if (rc == Z_STREAM_END) break;
        if (zs.avail_in == 0 && got == 0) {
            inflateEnd(&zs);
            return makeError(ErrorCode::Truncated, "truncated zlib stream in GYMX");
        }
    }
    inflateEnd(&zs);
    return out;
}

Result<LibvgmExtraInfo> parseGym(std::span<const std::uint8_t> f, const Limits& limits)
{
    const bool hasGymx = f.size() >= 4 && std::memcmp(f.data(), "GYMX", 4) == 0;
    if (!hasGymx && !detail::probeRawGymFormat(f))
        return makeError(ErrorCode::BadSignature, "missing GYMX signature", 0);

    LibvgmExtraInfo out;
    out.format = TrackFormat::Gym;

    std::span<const std::uint8_t> active = f;
    std::size_t dataOfs = 0;
    std::uint32_t loopFrame = 0;

    if (hasGymx) {
        if (f.size() < 0x1AC)
            return makeError(ErrorCode::Truncated, "GYMX header shorter than 428 bytes", 0);
        loopFrame = detail::rd32(&f[0x1A4]);
        const std::uint32_t uncomprSize = detail::rd32(&f[0x1A8]);
        dataOfs = 0x1AC;

        auto readFixedTag = [&](std::size_t ofs, std::size_t maxLen) -> std::string_view {
            const char* p = reinterpret_cast<const char*>(&f[ofs]);
            const auto* nul = static_cast<const char*>(std::memchr(p, '\0', maxLen));
            return std::string_view(p, nul ? static_cast<std::size_t>(nul - p) : maxLen);
        };
        setTagField(out.tags.trackEn, out.tags, readFixedTag(0x04, 0x20), 1252u, limits.maxTagFieldBytes);
        setTagField(out.tags.gameEn, out.tags, readFixedTag(0x24, 0x20), 1252u, limits.maxTagFieldBytes);
        setTagField(out.tags.authorEn, out.tags, readFixedTag(0x44, 0x20), 1252u, limits.maxTagFieldBytes);
        setTagField(out.tags.converter, out.tags, readFixedTag(0x84, 0x20), 1252u, limits.maxTagFieldBytes);
        setTagField(out.tags.notes, out.tags, readFixedTag(0xA4, 0x100), 1252u, limits.maxTagFieldBytes, true);

        if (uncomprSize != 0) {
            auto inf = inflateGymPayload(f.subspan(0x1AC), limits);
            if (!inf) return inf.error();
            out.unpackedGym.resize(0x1AC + inf.value().size());
            std::memcpy(out.unpackedGym.data(), f.data(), 0x1AC);
            // Wyzeruj uncomprSize, by GYMPlayer nie wywolywal wlasnej, niezabezpieczonej dekompresji.
            std::memset(&out.unpackedGym[0x1A8], 0, 4);
            if (!inf.value().empty())
                std::memcpy(&out.unpackedGym[0x1AC], inf.value().data(), inf.value().size());
            active = out.unpackedGym;
        }
    }

    out.tags.systemEn = "Sega Mega Drive / Genesis";
    out.tags.present = true;

    out.header.dataOffset = dataOfs;
    out.header.dataEnd = active.size();
    out.header.eofOffset = active.size();
    out.header.fileSize = active.size();
    // GYMPlayer zawsze rejestruje oba uklady: YM2612 (7670454 Hz) i SN76496 (3579545 Hz).
    out.header.chips.push_back(ChipEntry{ChipType::YM2612, 0, 7670454u, 0, 0});
    out.header.chips.push_back(ChipEntry{ChipType::SN76496, 0, 3579545u, (16u << 16) | 9u, 0});

    std::uint64_t frames60Hz = 0;
    std::size_t loopByteOfs = 0;
    std::size_t pos = dataOfs;
    while (pos < active.size()) {
        if (loopFrame != 0 && frames60Hz == loopFrame && loopByteOfs == 0)
            loopByteOfs = pos;
        if (++out.stream.commandCount > limits.maxCommands)
            return makeError(ErrorCode::LimitExceeded, "GYM command count limit exceeded", pos);

        const std::uint8_t cmd = active[pos++];
        if (cmd == 0x00) {
            ++frames60Hz;
        } else if (cmd == 0x01 || cmd == 0x02) {
            if (pos + 2 > active.size())
                return makeError(ErrorCode::Truncated, "truncated GYM YM2612 write", pos - 1);
            pos += 2;
        } else if (cmd == 0x03) {
            if (pos + 1 > active.size())
                return makeError(ErrorCode::Truncated, "truncated GYM PSG write", pos - 1);
            pos += 1;
        } else {
            return makeError(ErrorCode::BadCommandStream, "invalid GYM command byte", pos - 1);
        }
    }

    out.stream.totalSamples = frames60Hz * 735ull; // 44100 / 60 = 735 tickow na klatke GYM
    if (out.stream.totalSamples > limits.maxTotalSamples)
        return makeError(ErrorCode::LimitExceeded, "GYM duration exceeds maximum limit");
    out.stream.hasEndCommand = true;

    if (loopFrame != 0 && loopByteOfs != 0 && loopFrame < frames60Hz) {
        out.stream.loopStartSample = static_cast<std::uint64_t>(loopFrame) * 735ull;
        const std::uint64_t loopSamples = out.stream.totalSamples - out.stream.loopStartSample;
        out.header.loopOffset = loopByteOfs;
        out.header.loopSamples = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(loopSamples, (std::numeric_limits<std::uint32_t>::max)()));
    }

    if (out.tags.truncated)
        out.header.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "GYMX tag truncated"});
    if (out.tags.sanitized)
        out.header.warnings.push_back({WarningCode::TagSanitized, kNoOffset, "GYMX tag sanitized"});

    return out;
}

} // namespace

namespace detail {

bool probeRawGymFormat(std::span<const std::uint8_t> raw) noexcept
{
    // Surowy GYM nie ma sygnatury: wymagamy co najmniej 16 bajtow, poprawnego strumienia do samego
    // konca pliku, co najmniej jednego oczekiwania klatki (0x00) oraz poprawnego zapisu rejestru YM/PSG.
    if (raw.size() < 16) return false;
    std::size_t pos = 0;
    while (pos < raw.size() && raw[pos] == 0x00) ++pos;
    if (pos >= raw.size()) return false;

    bool doPsgFreq2nd = false;
    std::uint32_t regWrites = 0;
    std::uint32_t waits = static_cast<std::uint32_t>(pos);
    const std::size_t scanEnd = std::min<std::size_t>(raw.size(), 4096u);

    while (pos < scanEnd) {
        const std::uint8_t cmd = raw[pos++];
        if (cmd == 0x00) {
            doPsgFreq2nd = false;
            ++waits;
        } else if (cmd == 0x01 || cmd == 0x02) {
            if (pos + 2 > raw.size()) return false;
            const std::uint8_t reg = raw[pos];
            if (reg >= 0xB8) return false;
            if (cmd == 0x01 && reg < 0x21) return false;
            if (cmd == 0x02 && reg < 0x30) return false;
            pos += 2;
            ++regWrites;
        } else if (cmd == 0x03) {
            if (pos + 1 > raw.size()) return false;
            const std::uint8_t d = raw[pos++];
            if (d & 0x80u) {
                doPsgFreq2nd = ((d & 0x10u) == 0 && d < 0xE0u);
            } else if (doPsgFreq2nd && d < 0x40u) {
                doPsgFreq2nd = false;
            } else {
                return false;
            }
            ++regWrites;
        } else {
            return false;
        }
    }
    return regWrites >= 2 && waits >= 1;
}

} // namespace detail

Result<LibvgmExtraInfo> parseLibvgmExtra(std::span<const std::uint8_t> file, const Limits& limits)
{
    try {
        if (file.size() > limits.maxDecompressedBytes)
            return makeError(ErrorCode::TooLarge, "track exceeds maximum allowed size");
        if (file.size() >= 4 && std::memcmp(file.data(), "S98", 3) == 0)
            return parseS98(file, limits);
        if (file.size() >= 8 && std::memcmp(file.data(), "DBRAWOPL", 8) == 0)
            return parseDro(file, limits);
        if ((file.size() >= 4 && std::memcmp(file.data(), "GYMX", 4) == 0) || detail::probeRawGymFormat(file))
            return parseGym(file, limits);
        return makeError(ErrorCode::BadSignature, "unrecognized S98/DRO/GYM file signature", 0);
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory parsing S98/DRO/GYM file");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in parseLibvgmExtra");
    }
}

} // namespace vgmplay::format
