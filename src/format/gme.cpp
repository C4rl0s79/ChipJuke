// vgmplay - modul format: rozpoznawanie formatow i pre-walidacja kontenerow GME (bez libgme).
#include "vgmplay/format.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <new>

#include "internal.hpp"

namespace vgmplay::format {
namespace {

[[nodiscard]] std::uint16_t rdBe16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

void appendCodepointUtf8(std::string& out, std::uint32_t cp)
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

[[nodiscard]] constexpr std::size_t cpUtf8Len(std::uint32_t cp) noexcept
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
}

// Dekoduje pole 8-bitowe (UTF-8 z fallbackiem Latin-1 dla starych naglowkow NSF/SPC/SAP),
// usuwa znaki sterujace i kierunkowe Unicode oraz przycina do maxBytes.
detail::Utf8Result sanitizeBytesToUtf8(std::span<const std::uint8_t> raw, std::uint32_t maxBytes)
{
    detail::Utf8Result r;
    std::size_t n = 0;
    while (n < raw.size() && raw[n] != 0) ++n;
    // Zdejmij koncowe spacje z pol o stalej szerokosci (np. SPC ID666).
    while (n > 0 && raw[n - 1] == ' ') --n;
    r.text.reserve(std::min<std::size_t>(n, maxBytes));

    std::size_t i = 0;
    while (i < n) {
        std::uint32_t cp = 0;
        std::size_t step = 1;
        const std::uint8_t b0 = raw[i];
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < n && (raw[i + 1] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x1Fu) << 6) | (raw[i + 1] & 0x3Fu);
            if (v >= 0x80) { cp = v; step = 2; }
            else cp = b0;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n &&
                   (raw[i + 1] & 0xC0u) == 0x80u && (raw[i + 2] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x0Fu) << 12) | ((raw[i + 1] & 0x3Fu) << 6) | (raw[i + 2] & 0x3Fu);
            if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) { cp = v; step = 3; }
            else cp = b0;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n &&
                   (raw[i + 1] & 0xC0u) == 0x80u && (raw[i + 2] & 0xC0u) == 0x80u && (raw[i + 3] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x07u) << 18) | ((raw[i + 1] & 0x3Fu) << 12) |
                                    ((raw[i + 2] & 0x3Fu) << 6) | (raw[i + 3] & 0x3Fu);
            if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; step = 4; }
            else cp = b0;
        } else {
            // Pojedynczy bajt spoza UTF-8: znaki drukowalne Latin-1 (0xA0..0xFF) zachowujemy,
            // 0x80..0x9F traktujemy jako znaki sterujace C1.
            cp = b0;
        }
        i += step;

        if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
            (cp >= 0x2066 && cp <= 0x2069)) {
            r.sanitized = true;
            continue;
        }
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) {
            if (cp == '\t' || cp == '\n' || cp == '\r') {
                if (cp == '\r' && i < n && raw[i] == '\n') ++i;
                cp = ' ';
            } else {
                r.sanitized = true;
                continue;
            }
        }
        if (r.text.size() + cpUtf8Len(cp) > maxBytes) {
            r.truncated = true;
            break;
        }
        appendCodepointUtf8(r.text, cp);
    }
    return r;
}

void assignField(std::string& dst, Gd3Tag& tag, std::span<const std::uint8_t> src, std::uint32_t maxBytes)
{
    auto r = sanitizeBytesToUtf8(src, maxBytes);
    if (!r.text.empty()) {
        dst = std::move(r.text);
        tag.present = true;
    }
    tag.sanitized = tag.sanitized || r.sanitized;
    tag.truncated = tag.truncated || r.truncated;
}

void finalizeTagPresence(Gd3Tag& tag) noexcept
{
    tag.present = !tag.trackEn.empty() || !tag.trackJp.empty() || !tag.gameEn.empty() || !tag.gameJp.empty() ||
                  !tag.systemEn.empty() || !tag.systemJp.empty() || !tag.authorEn.empty() || !tag.authorJp.empty() ||
                  !tag.releaseDate.empty() || !tag.converter.empty() || !tag.notes.empty();
}

void initDefaultSubtracks(GmeHeaderInfo& out)
{
    out.subtracks.resize(out.trackCount);
    for (std::uint16_t i = 0; i < out.trackCount; ++i) out.subtracks[i].index = i;
}

// ---- NSF ----
Result<GmeHeaderInfo> parseNsf(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() <= 0x80) return makeError(ErrorCode::Truncated, "NSF file shorter than header + ROM data", f.size());
    GmeHeaderInfo out;
    out.format = TrackFormat::Nsf;
    const std::uint8_t tracks = f[0x06];
    if (tracks == 0) return makeError(ErrorCode::BadHeader, "NSF track_count is zero", 0x06);
    out.trackCount = tracks;
    const std::uint8_t first = f[0x07];
    out.defaultSubtrack = (first >= 1 && first <= tracks) ? static_cast<std::uint16_t>(first - 1) : 0;

    const std::uint16_t loadAddr = detail::rd16(&f[0x08]);
    const std::uint16_t initAddr = detail::rd16(&f[0x0A]);
    if ((loadAddr != 0 && loadAddr < 0x6000) || (initAddr != 0 && initAddr < 0x6000))
        return makeError(ErrorCode::BadHeader, "NSF load/init address below 0x6000", 0x08);

    if (f[0x05] != 1)
        out.warnings.push_back({WarningCode::UnknownVersion, 0x05, "unknown NSF version"});
    const std::uint8_t chipFlags = f[0x7B];
    if (chipFlags & ~0x3Fu)
        out.warnings.push_back({WarningCode::Other, 0x7B, "NSF uses unsupported expansion audio flags"});

    assignField(out.tags.gameEn, out.tags, f.subspan(0x0E, 32), limits.maxTagFieldBytes);
    assignField(out.tags.authorEn, out.tags, f.subspan(0x2E, 32), limits.maxTagFieldBytes);
    assignField(out.tags.releaseDate, out.tags, f.subspan(0x4E, 32), limits.maxTagFieldBytes);
    out.tags.systemEn = chipFlags ? "Famicom" : "Nintendo NES";
    finalizeTagPresence(out.tags);
    initDefaultSubtracks(out);
    return out;
}

// Rozbija blok NUL-zakonczonych napisow NSFE (auth, tlbl).
std::vector<std::span<const std::uint8_t>> splitNullStrings(std::span<const std::uint8_t> block)
{
    std::vector<std::span<const std::uint8_t>> out;
    std::size_t i = 0;
    while (i < block.size()) {
        std::size_t end = i;
        while (end < block.size() && block[end] != 0) ++end;
        out.push_back(block.subspan(i, end - i));
        i = end + 1;
    }
    return out;
}

// ---- NSFE ----
Result<GmeHeaderInfo> parseNsfe(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() < 12) return makeError(ErrorCode::Truncated, "NSFE file too short", f.size());
    GmeHeaderInfo out;
    out.format = TrackFormat::Nsfe;
    out.tags.systemEn = "Nintendo NES";

    int phase = 0; // 0 = przed INFO, 1 = po INFO, 2 = po DATA, 3 = po NEND
    std::uint16_t actualTracks = 0;
    std::vector<std::uint8_t> playlist;
    std::vector<std::int32_t> times;
    std::vector<std::int32_t> fades;
    std::vector<std::span<const std::uint8_t>> labels;

    std::uint64_t pos = 4;
    std::uint32_t chunkCount = 0;
    while (phase != 3) {
        if (pos + 8 > f.size()) return makeError(ErrorCode::Truncated, "NSFE truncated before NEND", pos);
        if (++chunkCount > 4096) return makeError(ErrorCode::LimitExceeded, "too many NSFE chunks", pos);

        const std::uint32_t sz = detail::rd32(&f[static_cast<std::size_t>(pos)]);
        const std::uint8_t* tag = &f[static_cast<std::size_t>(pos + 4)];
        if (sz > 0x7FFFFFFFu) return makeError(ErrorCode::BadDataBlock, "negative NSFE chunk size", pos);
        const std::uint64_t dataPos = pos + 8;
        if (dataPos + sz > f.size()) return makeError(ErrorCode::Truncated, "NSFE chunk exceeds file size", pos);
        const std::span<const std::uint8_t> body(&f[static_cast<std::size_t>(dataPos)], sz);

        if (std::memcmp(tag, "INFO", 4) == 0) {
            if (phase != 0) return makeError(ErrorCode::BadHeader, "duplicate or misplaced NSFE INFO chunk", pos);
            if (sz < 8) return makeError(ErrorCode::BadHeader, "NSFE INFO chunk shorter than 8 bytes", pos);
            const std::uint16_t loadAddr = detail::rd16(&body[0]);
            const std::uint16_t initAddr = detail::rd16(&body[2]);
            if ((loadAddr != 0 && loadAddr < 0x6000) || (initAddr != 0 && initAddr < 0x6000))
                return makeError(ErrorCode::BadHeader, "NSFE load/init address below 0x6000", dataPos);
            const std::uint8_t chipFlags = body[7];
            if (chipFlags) out.tags.systemEn = "Famicom";
            if (chipFlags & ~0x3Fu)
                out.warnings.push_back({WarningCode::Other, dataPos + 7, "NSFE uses unsupported expansion audio flags"});
            actualTracks = sz >= 9 ? body[8] : 1u;
            if (actualTracks == 0) return makeError(ErrorCode::BadHeader, "NSFE track_count is zero", dataPos + 8);
            const std::uint8_t first = sz >= 10 ? body[9] : 0u;
            out.defaultSubtrack = first < actualTracks ? first : 0u;
            phase = 1;
        } else if (std::memcmp(tag, "BANK", 4) == 0) {
            if (sz == 0 || sz > 8)
                return makeError(ErrorCode::BadHeader, "NSFE BANK chunk must be 1..8 bytes", pos);
        } else if (std::memcmp(tag, "DATA", 4) == 0) {
            if (phase != 1) return makeError(ErrorCode::BadHeader, "NSFE DATA chunk before INFO or duplicated", pos);
            if (sz == 0) return makeError(ErrorCode::BadDataBlock, "NSFE DATA chunk is empty", pos);
            phase = 2;
        } else if (std::memcmp(tag, "NEND", 4) == 0) {
            if (phase != 2) return makeError(ErrorCode::BadHeader, "NSFE NEND chunk before DATA", pos);
            phase = 3;
        } else if (std::memcmp(tag, "auth", 4) == 0) {
            if (sz == 0) return makeError(ErrorCode::BadHeader, "empty NSFE auth chunk", pos);
            const auto s = splitNullStrings(body);
            if (s.size() > 0) assignField(out.tags.gameEn, out.tags, s[0], limits.maxTagFieldBytes);
            if (s.size() > 1) assignField(out.tags.authorEn, out.tags, s[1], limits.maxTagFieldBytes);
            if (s.size() > 2) assignField(out.tags.releaseDate, out.tags, s[2], limits.maxTagFieldBytes);
            if (s.size() > 3) assignField(out.tags.converter, out.tags, s[3], limits.maxTagFieldBytes);
        } else if (std::memcmp(tag, "tlbl", 4) == 0) {
            if (sz == 0) return makeError(ErrorCode::BadHeader, "empty NSFE tlbl chunk", pos);
            labels = splitNullStrings(body);
        } else if (std::memcmp(tag, "time", 4) == 0) {
            if (sz == 0 || (sz % 4u) != 0)
                return makeError(ErrorCode::BadHeader, "NSFE time chunk size must be a positive multiple of 4", pos);
            const std::size_t cnt = body.size() / 4;
            times.resize(cnt);
            for (std::size_t i = 0; i < cnt; ++i)
                times[i] = static_cast<std::int32_t>(detail::rd32(&body[i * 4]));
        } else if (std::memcmp(tag, "fade", 4) == 0) {
            const std::size_t cnt = body.size() / 4;
            fades.resize(cnt);
            for (std::size_t i = 0; i < cnt; ++i)
                fades[i] = static_cast<std::int32_t>(detail::rd32(&body[i * 4]));
        } else if (std::memcmp(tag, "plst", 4) == 0) {
            if (sz == 0) return makeError(ErrorCode::BadHeader, "empty NSFE plst chunk", pos);
            playlist.assign(body.begin(), body.end());
        } else if (std::memcmp(tag, "text", 4) == 0) {
            const auto s = splitNullStrings(body);
            if (!s.empty()) assignField(out.tags.notes, out.tags, s[0], limits.maxTagFieldBytes);
        } else {
            // Zgodnie ze specyfikacja NSFE nieznany chunk z wielka pierwsza litera jest krytyczny.
            if (tag[0] >= 'A' && tag[0] <= 'Z')
                return makeError(ErrorCode::BadHeader, "unknown mandatory NSFE chunk", pos + 4);
        }
        pos = dataPos + sz;
    }

    if (!playlist.empty()) {
        for (std::uint8_t idx : playlist) {
            if (idx >= actualTracks)
                return makeError(ErrorCode::BadHeader, "NSFE plst entry exceeds track_count");
        }
        if (playlist.size() > kMaxGmeSubtracks) playlist.resize(kMaxGmeSubtracks);
        out.trackCount = static_cast<std::uint16_t>(playlist.size());
        out.defaultSubtrack = 0;
    } else {
        out.trackCount = actualTracks;
    }

    initDefaultSubtracks(out);
    for (std::uint16_t i = 0; i < out.trackCount; ++i) {
        const std::size_t rawIdx = !playlist.empty() ? playlist[i] : i;
        GmeSubtrackInfo& st = out.subtracks[i];
        if (rawIdx < labels.size()) {
            auto r = sanitizeBytesToUtf8(labels[rawIdx], limits.maxTagFieldBytes);
            st.title = std::move(r.text);
            out.tags.sanitized = out.tags.sanitized || r.sanitized;
            out.tags.truncated = out.tags.truncated || r.truncated;
        }
        if (rawIdx < times.size() && times[rawIdx] > 0) {
            st.durationMs = static_cast<std::uint64_t>(times[rawIdx]);
            st.introMs = st.durationMs;
            st.hasLength = true;
        }
        if (rawIdx < fades.size() && fades[rawIdx] > 0) {
            st.fadeMs = static_cast<std::uint32_t>(std::min<std::int32_t>(fades[rawIdx], 60000));
        }
    }
    if (!out.subtracks.empty() && !out.subtracks[0].title.empty()) out.tags.trackEn = out.subtracks[0].title;
    finalizeTagPresence(out.tags);
    return out;
}

std::uint64_t parseAsciiUint(std::span<const std::uint8_t> s) noexcept
{
    std::uint64_t v = 0;
    bool any = false;
    for (std::uint8_t b : s) {
        if (b == 0 || b == ' ') break;
        if (b < '0' || b > '9') return 0;
        v = v * 10 + (b - '0');
        any = true;
        if (v > 86400000ull) return 86400000ull;
    }
    return any ? v : 0;
}

// Odroznia tekstowy i binarny wariant tagu ID666 w naglowku SPC (0x9E..0xD2).
// W wariancie binarnym (np. ZSNES): 0x9E..0xA1 to 32-bitowa data, 0xA9..0xAB to 24-bitowa dlugosc LE (s),
// 0xAC..0xAF to 32-bitowy fade LE (ms), 0xB0..0xCF to autor (32 B), 0xD1 to id emulatora (0..9), 0xD2 == 0.
// W wariancie tekstowym: 0x9E..0xA8 to data ASCII, 0xA9..0xAB (3 B) i 0xAC..0xB0 (5 B) to cyfry ASCII/spacje/zera,
// 0xB1..0xD0 to autor (32 B), a 0xD2 to znak ASCII id emulatora ('0'..'9').
bool isSpcTextId666(std::span<const std::uint8_t> f) noexcept
{
    auto isDigitOrPad = [](std::uint8_t c) noexcept {
        return c == 0 || c == ' ' || (c >= '0' && c <= '9');
    };
    // W wariancie tekstowym caly obszar 0xA9..0xB0 (czas + 5-znakowy fade; 0xB0 to 1. znak autora w binarnym!)
    // musi skladac sie wylacznie z cyfr ASCII, spacji lub zer.
    for (std::size_t k = 0xA9; k <= 0xB0; ++k) {
        if (!isDigitOrPad(f[k])) return false;
    }
    // Pole daty 0x9E..0xA8 w wariancie tekstowym nie moze zawierac bajtow sterujacych ani >= 0x7F.
    bool hasDateText = false;
    for (std::size_t k = 0x9E; k <= 0xA8; ++k) {
        const std::uint8_t c = f[k];
        if (c != 0 && (c < 0x20 || c >= 0x7F)) return false;
        if (c == '/' || c == '-' || c == '.') hasDateText = true;
    }
    // Binarny id emulatora pod 0xD1 (np. 1 = ZSNES, 2 = Snes9x) przy 0xD2 == 0 bez cyfr fade wskazuje format binarny.
    bool hasFadeDigit = false;
    for (std::size_t k = 0xAC; k <= 0xB0; ++k) {
        if (f[k] >= '0' && f[k] <= '9') { hasFadeDigit = true; break; }
    }
    if (!hasFadeDigit && f[0xD1] >= 1 && f[0xD1] <= 9 && f[0xD2] == 0) return false;

    // Niejednoznacznosc dla dlugosci binarnych 32 s ({0x20,0,0}) oraz 48..57 s ({'0'..'9',0,0}):
    // pojedynczy znak w 0xA9 przy zerach w 0xAA..0xAB uznajemy za tekst TYLKO wtedy, gdy w naglowku widac
    // inne cechy ukladu tekstowego (cyfry fade, tekstowa data, autor od 0xB1 po NUL w 0xB0 lub ASCII w 0xD2).
    if (f[0xAA] == 0 && f[0xAB] == 0 && f[0xA9] != 0) {
        const bool authorAtB1 = (f[0xB0] == 0 && f[0xB1] > ' ');
        const bool emuAscii = (f[0xD2] >= '0' && f[0xD2] <= '9');
        if (!hasFadeDigit && !hasDateText && !authorAtB1 && !emuAscii) return false;
    }
    return true;
}

// ---- SPC ----
Result<GmeHeaderInfo> parseSpc(std::span<const std::uint8_t> f, const Limits& limits)
{
    // Snes_Spc::spc_min_file_size w libgme wynosi 0x10180 (0x100 naglowek + 64 KiB RAM + 128 B rejestrow S-DSP).
    if (f.size() < 0x10180) return makeError(ErrorCode::Truncated, "SPC file shorter than 0x10180 bytes", f.size());
    GmeHeaderInfo out;
    out.format = TrackFormat::Spc;
    out.trackCount = 1;
    out.defaultSubtrack = 0;
    out.tags.systemEn = "Super Nintendo";
    initDefaultSubtracks(out);

    // ID666 w naglowku (0x2E..0xFD), gdy flaga 0x23 == 26 (0x1A).
    if (f[0x23] == 26) {
        assignField(out.tags.trackEn, out.tags, f.subspan(0x2E, 32), limits.maxTagFieldBytes);
        assignField(out.tags.gameEn, out.tags, f.subspan(0x4E, 32), limits.maxTagFieldBytes);
        assignField(out.tags.converter, out.tags, f.subspan(0x6E, 16), limits.maxTagFieldBytes);
        assignField(out.tags.notes, out.tags, f.subspan(0x7E, 32), limits.maxTagFieldBytes);

        const bool textFmt = isSpcTextId666(f);
        std::uint64_t sec = 0;
        std::uint32_t fade = 0;
        if (textFmt) {
            assignField(out.tags.releaseDate, out.tags, f.subspan(0x9E, 11), limits.maxTagFieldBytes);
            sec = parseAsciiUint(f.subspan(0xA9, 3));
            fade = static_cast<std::uint32_t>(parseAsciiUint(f.subspan(0xAC, 5)));
            assignField(out.tags.authorEn, out.tags, f.subspan(0xB1, 32), limits.maxTagFieldBytes);
        } else {
            sec = static_cast<std::uint64_t>(f[0xA9]) | (static_cast<std::uint64_t>(f[0xAA]) << 8) |
                  (static_cast<std::uint64_t>(f[0xAB]) << 16);
            fade = detail::rd32(&f[0xAC]);
            assignField(out.tags.authorEn, out.tags, f.subspan(0xB0, 32), limits.maxTagFieldBytes);
        }
        if (sec > 0 && sec <= 86400) {
            out.subtracks[0].durationMs = sec * 1000;
            out.subtracks[0].introMs = out.subtracks[0].durationMs;
            out.subtracks[0].hasLength = true;
        }
        if (fade > 0 && fade <= 60000) out.subtracks[0].fadeMs = fade;
    }

    // Rozszerzone tagi xid6 w trailerze (od 0x10200, lub 0x10180 w libgme Spc_Emu::spc_size == 0x10200).
    constexpr std::size_t kSpcTrailerOfs = 0x10200;
    if (f.size() >= kSpcTrailerOfs + 8 && std::memcmp(&f[kSpcTrailerOfs], "xid6", 4) == 0) {
        const std::uint32_t declSize = detail::rd32(&f[kSpcTrailerOfs + 4]);
        const std::uint64_t end = std::min<std::uint64_t>(f.size(), kSpcTrailerOfs + 8ull + declSize);
        std::uint64_t pos = kSpcTrailerOfs + 8;
        while (pos + 4 <= end) {
            const std::uint8_t id = f[static_cast<std::size_t>(pos)];
            const std::uint8_t type = f[static_cast<std::size_t>(pos + 1)];
            const std::uint16_t data = detail::rd16(&f[static_cast<std::size_t>(pos + 2)]);
            pos += 4;
            const std::uint64_t len = type != 0 ? data : 0u;
            if (pos + len > end) break;
            const std::span<const std::uint8_t> val(&f[static_cast<std::size_t>(pos)], static_cast<std::size_t>(len));
            if (type == 1) { // string
                switch (id) {
                case 0x01: assignField(out.tags.trackEn, out.tags, val, limits.maxTagFieldBytes); break;
                case 0x02: assignField(out.tags.gameEn, out.tags, val, limits.maxTagFieldBytes); break;
                case 0x03: assignField(out.tags.authorEn, out.tags, val, limits.maxTagFieldBytes); break;
                case 0x04: assignField(out.tags.converter, out.tags, val, limits.maxTagFieldBytes); break;
                case 0x07: assignField(out.tags.notes, out.tags, val, limits.maxTagFieldBytes); break;
                default: break;
                }
            } else if (type == 4 && len == 4) { // 32-bit ticks (1/64000 s)
                const std::uint32_t ticks = detail::rd32(val.data());
                const std::uint64_t ms = static_cast<std::uint64_t>(ticks) / 64u;
                if (id == 0x31 && ms > 0) { // loop length
                    out.subtracks[0].loopMs = ms;
                } else if (id == 0x30) { // intro length
                    out.subtracks[0].introMs = ms;
                } else if (id == 0x33 && ms <= 60000) { // fade length
                    out.subtracks[0].fadeMs = static_cast<std::uint32_t>(ms);
                }
            }
            // xid6 wyrownuje bloki danych do 4 bajtow.
            pos += (len + 3ull) & ~3ull;
        }
        if (out.subtracks[0].loopMs > 0) {
            out.subtracks[0].durationMs = out.subtracks[0].introMs + out.subtracks[0].loopMs;
            out.subtracks[0].hasLength = true;
        }
    }

    out.subtracks[0].title = out.tags.trackEn;
    finalizeTagPresence(out.tags);
    return out;
}

// ---- GBS ----
Result<GmeHeaderInfo> parseGbs(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() <= 0x70) return makeError(ErrorCode::Truncated, "GBS file shorter than header + ROM data", f.size());
    if (f[3] != 1) return makeError(ErrorCode::UnsupportedVersion, "unsupported GBS version", 3);
    GmeHeaderInfo out;
    out.format = TrackFormat::Gbs;
    const std::uint8_t tracks = f[0x04];
    if (tracks == 0) return makeError(ErrorCode::BadHeader, "GBS track_count is zero", 0x04);
    out.trackCount = tracks;
    const std::uint8_t first = f[0x05];
    out.defaultSubtrack = (first >= 1 && first <= tracks) ? static_cast<std::uint16_t>(first - 1) : 0;

    const std::uint16_t loadAddr = detail::rd16(&f[0x06]);
    if (loadAddr < 0x0400 || (f[0x07] | f[0x09] | f[0x0B]) > 0x7Fu)
        out.warnings.push_back({WarningCode::Other, 0x06, "GBS has unusual load/init/play address"});

    assignField(out.tags.gameEn, out.tags, f.subspan(0x10, 32), limits.maxTagFieldBytes);
    assignField(out.tags.authorEn, out.tags, f.subspan(0x30, 32), limits.maxTagFieldBytes);
    assignField(out.tags.releaseDate, out.tags, f.subspan(0x50, 32), limits.maxTagFieldBytes);
    out.tags.systemEn = "Game Boy";
    finalizeTagPresence(out.tags);
    initDefaultSubtracks(out);
    return out;
}

// ---- HES ----
const std::uint8_t* readHesField(const std::uint8_t* p, const std::uint8_t* end, std::string& dst,
                                 Gd3Tag& tag, std::uint32_t maxBytes)
{
    if (!p || p >= end) return nullptr;
    std::size_t len = 0x20;
    if (end - p >= 0x30 && p[0x1F] != 0 && p[0x2F] == 0) len = 0x30;
    if (static_cast<std::size_t>(end - p) < len) return nullptr;
    std::size_t i = 0;
    for (; i < len && p[i] != 0; ++i) {
        if (p[i] < 0x20 || p[i] == 0xFF) return nullptr;
    }
    for (std::size_t k = i; k < len; ++k) {
        if (p[k] != 0) return nullptr;
    }
    assignField(dst, tag, std::span<const std::uint8_t>(p, i), maxBytes);
    return p + len;
}

Result<GmeHeaderInfo> parseHes(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() <= 0x20) return makeError(ErrorCode::Truncated, "HES file shorter than header + data", f.size());
    GmeHeaderInfo out;
    out.format = TrackFormat::Hes;
    out.trackCount = kMaxGmeSubtracks;
    out.fixedTrackCount = true;
    out.defaultSubtrack = f[0x05];
    out.tags.systemEn = "PC Engine";

    if (f.size() >= 0x40 + 0x20 && f[0x40] >= 0x20 && f[0x40] != 0xFF) {
        const std::uint8_t* p = &f[0x40];
        const std::uint8_t* end = f.data() + f.size();
        p = readHesField(p, end, out.tags.gameEn, out.tags, limits.maxTagFieldBytes);
        p = readHesField(p, end, out.tags.authorEn, out.tags, limits.maxTagFieldBytes);
        (void)readHesField(p, end, out.tags.releaseDate, out.tags, limits.maxTagFieldBytes);
    }
    finalizeTagPresence(out.tags);
    initDefaultSubtracks(out);
    return out;
}

// ---- AY ----
const std::uint8_t* resolveAyPtr(std::span<const std::uint8_t> f, std::size_t ptrOfs, std::size_t minBytes) noexcept
{
    if (ptrOfs + 2 > f.size()) return nullptr;
    const auto rel = static_cast<std::int16_t>(rdBe16(&f[ptrOfs]));
    if (rel == 0) return nullptr;
    const std::int64_t target = static_cast<std::int64_t>(ptrOfs) + rel;
    if (target < 0 || static_cast<std::uint64_t>(target) + minBytes > f.size()) return nullptr;
    return &f[static_cast<std::size_t>(target)];
}

void assignAyCString(std::string& dst, Gd3Tag& tag, std::span<const std::uint8_t> f, std::size_t ptrOfs,
                     std::uint32_t maxBytes)
{
    const std::uint8_t* p = resolveAyPtr(f, ptrOfs, 1);
    if (!p) return;
    const std::size_t avail = static_cast<std::size_t>((f.data() + f.size()) - p);
    // Ay_Emu czyta napis przez strlen -> upewniamy sie, ze w buforze jest bajt NUL!
    std::size_t n = 0;
    while (n < avail && p[n] != 0) ++n;
    assignField(dst, tag, std::span<const std::uint8_t>(p, n), maxBytes);
}

bool ayStringTerminated(std::span<const std::uint8_t> f, std::size_t ptrOfs) noexcept
{
    if (ptrOfs + 2 > f.size()) return false;
    const auto rel = static_cast<std::int16_t>(rdBe16(&f[ptrOfs]));
    if (rel == 0) return true; // brak wskaznika = OK
    const std::int64_t target = static_cast<std::int64_t>(ptrOfs) + rel;
    if (target < 0 || static_cast<std::uint64_t>(target) >= f.size()) return false;
    for (std::size_t i = static_cast<std::size_t>(target); i < f.size(); ++i)
        if (f[i] == 0) return true;
    return false;
}

Result<GmeHeaderInfo> parseAy(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() < 0x14) return makeError(ErrorCode::Truncated, "AY file shorter than 20-byte header", f.size());
    // Ostatni bajt bufora lub wszystkie wskazniki tekstowe musza miec NUL (Ay_Emu::copy_ay_fields robi strlen).
    if (!ayStringTerminated(f, 0x0C) || !ayStringTerminated(f, 0x0E))
        return makeError(ErrorCode::BadHeader, "unterminated string in AY header", 0x0C);

    const std::uint16_t count = static_cast<std::uint16_t>(f[0x10]) + 1u;
    const std::uint8_t* tracks = resolveAyPtr(f, 0x12, static_cast<std::size_t>(count) * 4u);
    if (!tracks) return makeError(ErrorCode::BadHeader, "AY track table missing or out of bounds", 0x12);
    const std::size_t tracksOfs = static_cast<std::size_t>(tracks - f.data());

    GmeHeaderInfo out;
    out.format = TrackFormat::Ay;
    out.trackCount = count;
    out.defaultSubtrack = f[0x11] < count ? f[0x11] : 0u;
    out.tags.systemEn = "ZX Spectrum";
    assignAyCString(out.tags.authorEn, out.tags, f, 0x0C, limits.maxTagFieldBytes);
    assignAyCString(out.tags.notes, out.tags, f, 0x0E, limits.maxTagFieldBytes);

    initDefaultSubtracks(out);
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::size_t entryOfs = tracksOfs + static_cast<std::size_t>(i) * 4u;
        if (!ayStringTerminated(f, entryOfs))
            return makeError(ErrorCode::BadHeader, "unterminated track title in AY file", entryOfs);
        assignAyCString(out.subtracks[i].title, out.tags, f, entryOfs, limits.maxTagFieldBytes);
        if (const std::uint8_t* ti = resolveAyPtr(f, entryOfs + 2, 6)) {
            const std::uint16_t frames50Hz = rdBe16(ti + 4);
            if (frames50Hz > 0) {
                out.subtracks[i].durationMs = static_cast<std::uint64_t>(frames50Hz) * 20ull;
                out.subtracks[i].introMs = out.subtracks[i].durationMs;
                out.subtracks[i].hasLength = true;
            }
        }
    }
    if (!out.subtracks.empty() && !out.subtracks[0].title.empty()) out.tags.trackEn = out.subtracks[0].title;
    finalizeTagPresence(out.tags);
    return out;
}

// ---- KSS ----
Result<GmeHeaderInfo> parseKss(std::span<const std::uint8_t> f, const Limits&)
{
    if (f.size() <= 0x10) return makeError(ErrorCode::Truncated, "KSS file shorter than header + data", f.size());
    GmeHeaderInfo out;
    out.format = TrackFormat::Kss;
    const bool isKssx = f[3] == 'X';
    const std::uint8_t extra = f[0x0E];
    const std::uint8_t devFlags = f[0x0F];

    if (isKssx && extra != 0) {
        if (extra != 0x10) return makeError(ErrorCode::BadHeader, "unsupported KSSX extra header size", 0x0E);
        if (f.size() <= 0x20) return makeError(ErrorCode::Truncated, "KSSX file shorter than extended header + data", f.size());
        const std::uint16_t first = detail::rd16(&f[0x18]);
        const std::uint16_t last = detail::rd16(&f[0x1A]);
        const std::uint32_t rawCount = static_cast<std::uint32_t>(last) + 1u;
        out.trackCount = static_cast<std::uint16_t>(std::clamp<std::uint32_t>(rawCount, 1u, kMaxGmeSubtracks));
        out.defaultSubtrack = first < out.trackCount ? first : 0u;
        out.fixedTrackCount = false;
    } else {
        out.trackCount = kMaxGmeSubtracks;
        out.defaultSubtrack = 0;
        out.fixedTrackCount = true;
    }

    if (devFlags & 0x02u) {
        if (devFlags & 0x01u) out.tags.systemEn = "Sega Mega Drive";
        else if (devFlags & 0x04u) out.tags.systemEn = "Game Gear";
        else out.tags.systemEn = "Sega Master System";
    } else {
        out.tags.systemEn = "MSX";
    }
    if (devFlags & 0x09u)
        out.warnings.push_back({WarningCode::Other, 0x0F, "KSS FM audio is not emulated by libgme"});
    finalizeTagPresence(out.tags);
    initDefaultSubtracks(out);
    return out;
}

int hexDigit(std::uint8_t c) noexcept
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int parseHex16(std::span<const std::uint8_t> s) noexcept
{
    if (s.size() < 4) return -1;
    int v = 0;
    for (int i = 0; i < 4; ++i) {
        const int d = hexDigit(s[static_cast<std::size_t>(i)]);
        if (d < 0) return -1;
        v = (v << 4) | d;
    }
    return v;
}

int parseDecInt(std::span<const std::uint8_t> s) noexcept
{
    if (s.empty()) return -1;
    int v = 0;
    for (std::uint8_t c : s) {
        if (c < '0' || c > '9') return -1;
        if (v > 100000) return -1;
        v = v * 10 + (c - '0');
    }
    return v;
}

std::span<const std::uint8_t> unquoteSap(std::span<const std::uint8_t> s) noexcept
{
    if (!s.empty() && s.front() == '"') {
        s = s.subspan(1);
        std::size_t end = 0;
        while (end < s.size() && s[end] != '"') ++end;
        return s.subspan(0, end);
    }
    return s;
}

// ---- SAP ----
Result<GmeHeaderInfo> parseSap(std::span<const std::uint8_t> f, const Limits& limits)
{
    if (f.size() < 16 || std::memcmp(f.data(), "SAP\x0D\x0A", 5) != 0)
        return makeError(ErrorCode::BadSignature, "missing SAPCRLF header", 0);

    GmeHeaderInfo out;
    out.format = TrackFormat::Sap;
    out.trackCount = 1;
    out.defaultSubtrack = 0;
    out.tags.systemEn = "Atari XL/XE";

    char playerType = 'B';
    int initAddr = -1, playAddr = -1, musicAddr = -1, fastplay = 312;

    const std::size_t hdrLimit = f.size() - 5;
    std::size_t pos = 5;
    std::uint32_t lines = 0;
    while (pos < hdrLimit && !(f[pos] == 0xFF && f[pos + 1] == 0xFF)) {
        if (++lines > 1024) return makeError(ErrorCode::LimitExceeded, "too many SAP header lines", pos);
        std::size_t lineEnd = pos;
        while (lineEnd < hdrLimit && f[lineEnd] != 0x0D) ++lineEnd;
        if (lineEnd >= hdrLimit || f[lineEnd + 1] != 0x0A)
            return makeError(ErrorCode::BadHeader, "malformed SAP header line ending", pos);

        std::size_t cur = pos;
        while (cur < lineEnd && f[cur] > ' ') ++cur;
        const std::span<const std::uint8_t> tag(&f[pos], cur - pos);
        while (cur < lineEnd && f[cur] <= ' ') ++cur;
        const std::span<const std::uint8_t> arg(&f[cur], lineEnd - cur);

        auto isTag = [&](const char* name) {
            const std::size_t n = std::strlen(name);
            return tag.size() == n && std::memcmp(tag.data(), name, n) == 0;
        };

        if (isTag("AUTHOR")) {
            assignField(out.tags.authorEn, out.tags, unquoteSap(arg), limits.maxTagFieldBytes);
        } else if (isTag("NAME")) {
            assignField(out.tags.gameEn, out.tags, unquoteSap(arg), limits.maxTagFieldBytes);
        } else if (isTag("DATE")) {
            assignField(out.tags.releaseDate, out.tags, unquoteSap(arg), limits.maxTagFieldBytes);
        } else if (isTag("SONGS")) {
            const int n = parseDecInt(arg);
            if (n <= 0 || n > kMaxGmeSubtracks)
                return makeError(ErrorCode::BadHeader, "invalid SAP SONGS count", pos);
            out.trackCount = static_cast<std::uint16_t>(n);
        } else if (isTag("DEFSONG")) {
            const int d = parseDecInt(arg);
            if (d >= 0 && d < kMaxGmeSubtracks) out.defaultSubtrack = static_cast<std::uint16_t>(d);
        } else if (isTag("TYPE")) {
            if (arg.empty() || (arg[0] != 'B' && arg[0] != 'C'))
                return makeError(ErrorCode::UnsupportedVersion, "unsupported SAP player TYPE", pos);
            playerType = static_cast<char>(arg[0]);
        } else if (isTag("INIT")) {
            initAddr = parseHex16(arg);
            if (initAddr < 0) return makeError(ErrorCode::BadHeader, "invalid SAP INIT address", pos);
        } else if (isTag("PLAYER")) {
            playAddr = parseHex16(arg);
            if (playAddr < 0) return makeError(ErrorCode::BadHeader, "invalid SAP PLAYER address", pos);
        } else if (isTag("MUSIC")) {
            musicAddr = parseHex16(arg);
            if (musicAddr < 0) return makeError(ErrorCode::BadHeader, "invalid SAP MUSIC address", pos);
        } else if (isTag("FASTPLAY")) {
            fastplay = parseDecInt(arg);
            if (fastplay <= 0 || fastplay > 32767)
                return makeError(ErrorCode::BadHeader, "invalid SAP FASTPLAY value", pos);
        }
        pos = lineEnd + 2;
    }

    if (pos + 2 > f.size() || f[pos] != 0xFF || f[pos + 1] != 0xFF)
        return makeError(ErrorCode::BadHeader, "missing 0xFFFF binary marker in SAP file", pos);

    // Ochrona przed skokiem CPU pod adres -1 w Sap_Emu::call_init / run_play:
    if (playerType == 'B' && initAddr < 0)
        return makeError(ErrorCode::BadHeader, "SAP TYPE B requires INIT address");
    if (playerType == 'C' && (playAddr < 0 || playAddr > 0xFFF9 || musicAddr < 0))
        return makeError(ErrorCode::BadHeader, "SAP TYPE C requires valid PLAYER and MUSIC addresses");

    // Sprawdz segmenty binarne Atari DOS po znaczniku 0xFFFF.
    pos += 2;
    std::uint32_t blocks = 0;
    while (pos + 5 <= f.size()) {
        const std::uint16_t start = detail::rd16(&f[pos]);
        const std::uint16_t end = detail::rd16(&f[pos + 2]);
        pos += 4;
        if (end < start) return makeError(ErrorCode::BadDataBlock, "SAP block end < start", pos - 4);
        const std::size_t len = static_cast<std::size_t>(end) - start + 1u;
        if (len > f.size() - pos) return makeError(ErrorCode::Truncated, "SAP binary block truncated", pos - 4);
        pos += len;
        ++blocks;
        if (pos + 2 <= f.size() && f[pos] == 0xFF && f[pos + 1] == 0xFF) pos += 2;
    }
    if (blocks == 0) return makeError(ErrorCode::BadDataBlock, "SAP file contains no binary blocks");

    if (out.defaultSubtrack >= out.trackCount) out.defaultSubtrack = 0;
    finalizeTagPresence(out.tags);
    initDefaultSubtracks(out);
    return out;
}

bool endsWithWideNoCase(const std::wstring& s, std::wstring_view suf) noexcept
{
    if (s.size() < suf.size()) return false;
    const std::size_t off = s.size() - suf.size();
    for (std::size_t i = 0; i < suf.size(); ++i) {
        if (std::towlower(s[off + i]) != std::towlower(suf[i])) return false;
    }
    return true;
}

} // namespace

std::string_view trackFormatName(TrackFormat fmt) noexcept
{
    switch (fmt) {
    case TrackFormat::Vgm:    return "VGM";
    case TrackFormat::Ay:     return "AY";
    case TrackFormat::Gbs:    return "GBS";
    case TrackFormat::Hes:    return "HES";
    case TrackFormat::Kss:    return "KSS";
    case TrackFormat::Nsf:    return "NSF";
    case TrackFormat::Nsfe:   return "NSFE";
    case TrackFormat::Sap:    return "SAP";
    case TrackFormat::Spc:    return "SPC";
    case TrackFormat::Module: return "MOD";
    case TrackFormat::S98:    return "S98";
    case TrackFormat::Dro:    return "DRO";
    case TrackFormat::Gym:    return "GYM";
    case TrackFormat::Sid:    return "SID";
    case TrackFormat::Psf:    return "PSF";
    }
    return "Unknown";
}

const std::vector<std::string>& supportedExtensions()
{
    static const std::vector<std::string> kExts{
        ".vgm", ".vgz", ".vgm.gz",
        ".s98", ".s98.gz", ".dro", ".dro.gz", ".gym", ".gym.gz",
        ".sid", ".psid", ".rsid", ".sid.gz", ".psid.gz", ".rsid.gz",
        ".psf", ".minipsf", ".psf.gz", ".minipsf.gz",
        ".nsf", ".nsfe", ".spc", ".gbs", ".hes", ".ay", ".kss", ".sap",
        ".nsf.gz", ".nsfe.gz", ".spc.gz", ".gbs.gz", ".hes.gz", ".ay.gz", ".kss.gz", ".sap.gz",
        ".mod", ".xm", ".s3m", ".it", ".mptm", ".stm", ".stx", ".mtm", ".med", ".okt",
        ".669", ".ult", ".far", ".mdl", ".ams", ".dbm", ".digi", ".dmf", ".dsm", ".dtm",
        ".gdm", ".j2b", ".m15", ".mo3", ".mt2", ".nst", ".oxm", ".plm", ".psm", ".pt36",
        ".ptm", ".sfx", ".stk", ".stp", ".umx", ".wow", ".mdz", ".s3z", ".xmz", ".itz", ".mptmz",
        ".mod.gz", ".xm.gz", ".s3m.gz", ".it.gz", ".mptm.gz"
    };
    return kExts;
}

bool isSupportedExtension(const std::filesystem::path& path) noexcept
{
    try {
        const std::wstring name = path.filename().wstring();
        static constexpr std::wstring_view kWideExts[] = {
            L".vgm", L".vgz", L".vgm.gz",
            L".s98", L".s98.gz", L".dro", L".dro.gz", L".gym", L".gym.gz",
            L".sid", L".psid", L".rsid", L".sid.gz", L".psid.gz", L".rsid.gz",
            L".psf", L".minipsf", L".psf.gz", L".minipsf.gz",
            L".nsf", L".nsfe", L".spc", L".gbs", L".hes", L".ay", L".kss", L".sap",
            L".nsf.gz", L".nsfe.gz", L".spc.gz", L".gbs.gz", L".hes.gz", L".ay.gz", L".kss.gz", L".sap.gz",
            L".mod", L".xm", L".s3m", L".it", L".mptm", L".stm", L".stx", L".mtm", L".med", L".okt",
            L".669", L".ult", L".far", L".mdl", L".ams", L".dbm", L".digi", L".dmf", L".dsm", L".dtm",
            L".gdm", L".j2b", L".m15", L".mo3", L".mt2", L".nst", L".oxm", L".plm", L".psm", L".pt36",
            L".ptm", L".sfx", L".stk", L".stp", L".umx", L".wow", L".mdz", L".s3z", L".xmz", L".itz", L".mptmz",
            L".mod.gz", L".xm.gz", L".s3m.gz", L".it.gz", L".mptm.gz"
        };
        for (std::wstring_view ext : kWideExts) {
            // Sama koncowka bez nazwy (np. plik ".vgm") nie pasuje.
            if (name.size() > ext.size() && endsWithWideNoCase(name, ext)) return true;
        }
        return false;
    } catch (...) {
        return false;
    }
}

std::optional<TrackFormat> identifyTrackFormat(std::span<const std::uint8_t> raw) noexcept
{
    if (raw.size() < 4) return std::nullopt;
    if (std::memcmp(raw.data(), "Vgm ", 4) == 0) return TrackFormat::Vgm;
    if (std::memcmp(raw.data(), "S98", 3) == 0 && raw[3] >= '0' && raw[3] <= '3') return TrackFormat::S98;
    if (raw.size() >= 8 && std::memcmp(raw.data(), "DBRAWOPL", 8) == 0) return TrackFormat::Dro;
    if (std::memcmp(raw.data(), "GYMX", 4) == 0) return TrackFormat::Gym;
    if (raw.size() >= 5 && std::memcmp(raw.data(), "NESM\x1A", 5) == 0) return TrackFormat::Nsf;
    if (std::memcmp(raw.data(), "NSFE", 4) == 0) return TrackFormat::Nsfe;
    if (raw.size() >= 27 && std::memcmp(raw.data(), "SNES-SPC700 Sound File Data", 27) == 0) return TrackFormat::Spc;
    if (std::memcmp(raw.data(), "GBS\x01", 4) == 0) return TrackFormat::Gbs;
    if (std::memcmp(raw.data(), "HESM", 4) == 0) return TrackFormat::Hes;
    if (raw.size() >= 8 && std::memcmp(raw.data(), "ZXAYEMUL", 8) == 0) return TrackFormat::Ay;
    if (std::memcmp(raw.data(), "KSCC", 4) == 0 || std::memcmp(raw.data(), "KSSX", 4) == 0) return TrackFormat::Kss;
    if (raw.size() >= 5 && std::memcmp(raw.data(), "SAP\x0D\x0A", 5) == 0) return TrackFormat::Sap;
    if (std::memcmp(raw.data(), "PSID", 4) == 0 || std::memcmp(raw.data(), "RSID", 4) == 0) return TrackFormat::Sid;
    if (std::memcmp(raw.data(), "PSF\x01", 4) == 0) return TrackFormat::Psf;
    if (detail::probeRawGymFormat(raw)) return TrackFormat::Gym;
    if (detail::probeModuleFormat(raw)) return TrackFormat::Module;
    return std::nullopt;
}

Result<GmeHeaderInfo> parseGmeHeader(std::span<const std::uint8_t> file, const Limits& limits)
{
    try {
        const std::uint64_t maxBytes = std::min(limits.maxDecompressedBytes, kMaxGmeBytes);
        if (file.size() > maxBytes)
            return makeError(ErrorCode::TooLarge, "GME track exceeds maximum allowed size");
        const auto fmt = identifyTrackFormat(file);
        if (!fmt || !isGmeFormat(*fmt))
            return makeError(ErrorCode::BadSignature, "unrecognized GME file signature", 0);

        Result<GmeHeaderInfo> res = makeError(ErrorCode::BadSignature, "unsupported format");
        switch (*fmt) {
        case TrackFormat::Nsf:  res = parseNsf(file, limits); break;
        case TrackFormat::Nsfe: res = parseNsfe(file, limits); break;
        case TrackFormat::Spc:  res = parseSpc(file, limits); break;
        case TrackFormat::Gbs:  res = parseGbs(file, limits); break;
        case TrackFormat::Hes:  res = parseHes(file, limits); break;
        case TrackFormat::Ay:   res = parseAy(file, limits); break;
        case TrackFormat::Kss:  res = parseKss(file, limits); break;
        case TrackFormat::Sap:  res = parseSap(file, limits); break;
        case TrackFormat::Vgm:
        case TrackFormat::Module:
        case TrackFormat::S98:
        case TrackFormat::Dro:
        case TrackFormat::Gym:
        case TrackFormat::Sid:
        case TrackFormat::Psf: break;
        }
        if (!res.ok()) return res;
        GmeHeaderInfo& info = res.value();
        if (info.tags.truncated)
            info.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "metadata field truncated to the length limit"});
        if (info.tags.sanitized)
            info.warnings.push_back({WarningCode::TagSanitized, kNoOffset, "metadata text sanitized (control / directional characters)"});
        return res;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while parsing GME header");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in parseGmeHeader");
    }
}

} // namespace vgmplay::format
