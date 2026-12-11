// vgmplay - modul format: bezpieczny parser kontenera xSF / PlayStation 1 PSF (PSF\x01)
// oraz walidator obrazu PS-X EXE i tagow [TAG] bez uzycia niebezpiecznego parsera z libupse.
#include "vgmplay/format.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <string_view>

#include "internal.hpp"

namespace vgmplay::format {
namespace {

constexpr std::size_t kPsfHeaderSize = 16;
constexpr std::size_t kPsxExeHeaderSize = 0x800;
constexpr std::size_t kMaxTagSectionBytes = 256ull << 10; // 256 KiB na sekcje [TAG]

[[nodiscard]] std::uint32_t rdLe32(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

void wrLe32(std::uint8_t* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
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

// Sanityzuje wartosc pola xSF [TAG] (UTF-8 z fallbackiem Latin-1, usuwa znaki sterujace i Bidi).
detail::Utf8Result sanitizeTagText(std::string_view raw, std::uint32_t maxBytes)
{
    detail::Utf8Result r;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.data());
    std::size_t n = raw.size();
    while (n > 0 && (bytes[n - 1] == ' ' || bytes[n - 1] == '\t' || bytes[n - 1] == '\r' || bytes[n - 1] == '\n'))
        --n;
    std::size_t i = 0;
    while (i < n && (bytes[i] == ' ' || bytes[i] == '\t')) ++i;
    r.text.reserve(std::min<std::size_t>(n - i, maxBytes));

    while (i < n) {
        std::uint32_t cp = 0;
        std::size_t step = 1;
        const std::uint8_t b0 = bytes[i];
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < n && (bytes[i + 1] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x1Fu) << 6) | (bytes[i + 1] & 0x3Fu);
            if (v >= 0x80) { cp = v; step = 2; }
            else cp = b0;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n &&
                   (bytes[i + 1] & 0xC0u) == 0x80u && (bytes[i + 2] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x0Fu) << 12) | ((bytes[i + 1] & 0x3Fu) << 6) | (bytes[i + 2] & 0x3Fu);
            if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) { cp = v; step = 3; }
            else cp = b0;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n &&
                   (bytes[i + 1] & 0xC0u) == 0x80u && (bytes[i + 2] & 0xC0u) == 0x80u && (bytes[i + 3] & 0xC0u) == 0x80u) {
            const std::uint32_t v = ((b0 & 0x07u) << 18) | ((bytes[i + 1] & 0x3Fu) << 12) |
                                    ((bytes[i + 2] & 0x3Fu) << 6) | (bytes[i + 3] & 0x3Fu);
            if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; step = 4; }
            else cp = b0;
        } else {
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
                if (cp == '\r' && i < n && bytes[i] == '\n') ++i;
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

[[nodiscard]] std::string toLowerAscii(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(c);
    }
    return out;
}

[[nodiscard]] std::string_view trimAscii(std::string_view s) noexcept
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

// Parsuje czas xSF: [[hh:]mm:]ss[.ddd] lub [,ddd] -> milisekundy.
[[nodiscard]] std::optional<std::uint64_t> parseXsfTimeMs(std::string_view raw) noexcept
{
    raw = trimAscii(raw);
    if (raw.empty()) return std::nullopt;

    std::uint64_t parts[3] = {0, 0, 0};
    int partCount = 0;
    std::uint64_t fracMs = 0;
    bool inFrac = false;
    int fracDigits = 0;
    bool sawDigit = false;

    for (char c : raw) {
        if (c >= '0' && c <= '9') {
            sawDigit = true;
            const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
            if (!inFrac) {
                if (parts[partCount] > 10'000'000ull) return std::nullopt;
                parts[partCount] = parts[partCount] * 10ull + d;
            } else {
                if (fracDigits == 0) fracMs += d * 100ull;
                else if (fracDigits == 1) fracMs += d * 10ull;
                else if (fracDigits == 2) fracMs += d;
                ++fracDigits;
            }
        } else if (c == ':' && !inFrac && partCount < 2) {
            ++partCount;
        } else if ((c == '.' || c == ',') && !inFrac) {
            inFrac = true;
        } else {
            return std::nullopt;
        }
    }
    if (!sawDigit) return std::nullopt;

    std::uint64_t totalSec = 0;
    if (partCount == 0) totalSec = parts[0];
    else if (partCount == 1) totalSec = parts[0] * 60ull + parts[1];
    else totalSec = parts[0] * 3600ull + parts[1] * 60ull + parts[2];

    if (totalSec > 24ull * 3600ull) totalSec = 24ull * 3600ull;
    return totalSec * 1000ull + fracMs;
}

// Dekompresuje pojedynczy strumien zlib (bez gzip wrappera) z twardym limitem rozmiaru wyjsciowego.
Result<ByteBuffer> inflateZlibBounded(std::span<const std::uint8_t> compressed,
                                      std::uint64_t maxOutBytes,
                                      std::uint32_t maxRatio)
{
    if (compressed.empty())
        return makeError(ErrorCode::Truncated, "PSF compressed program section is empty", kPsfHeaderSize);

    z_stream zs{};
    if (inflateInit(&zs) != Z_OK)
        return makeError(ErrorCode::DecompressionFailed, "zlib inflateInit failed for PSF");

    struct Guard {
        z_stream* s;
        ~Guard() { inflateEnd(s); }
    } guard{&zs};

    ByteBuffer out;
    out.reserve(std::min<std::size_t>(compressed.size() * 4, 65536));
    std::array<std::uint8_t, 32768> chunk{};

    std::size_t inPos = 0;
    constexpr std::size_t kMaxChunkIn = 1u << 20;
    while (true) {
        if (zs.avail_in == 0 && inPos < compressed.size()) {
            const std::size_t take = std::min(compressed.size() - inPos, kMaxChunkIn);
            zs.next_in = const_cast<Bytef*>(compressed.data() + inPos);
            zs.avail_in = static_cast<uInt>(take);
            inPos += take;
        }
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());

        const int rc = inflate(&zs, Z_NO_FLUSH);
        const std::size_t produced = chunk.size() - zs.avail_out;
        if (produced > 0) {
            if (out.size() + produced > maxOutBytes)
                return makeError(ErrorCode::TooLarge, "PSF decompressed PS-X EXE exceeds size limit");
            out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
            if (maxRatio > 0 && out.size() > (1ull << 20) &&
                out.size() > static_cast<std::uint64_t>(compressed.size()) * maxRatio) {
                return makeError(ErrorCode::TooLarge, "PSF decompression ratio exceeds safety limit");
            }
        }
        if (rc == Z_STREAM_END) break;
        if (rc == Z_BUF_ERROR && zs.avail_in == 0 && inPos >= compressed.size())
            return makeError(ErrorCode::DecompressionFailed, "PSF zlib stream truncated before Z_STREAM_END");
        if (rc != Z_OK)
            return makeError(ErrorCode::DecompressionFailed, "PSF zlib stream corrupted");
    }
    return out;
}

void appendField(std::string& dst, Gd3Tag& tag, std::string_view raw, std::uint32_t maxBytes)
{
    auto r = sanitizeTagText(raw, maxBytes);
    if (!r.text.empty()) {
        if (dst.empty()) {
            dst = std::move(r.text);
        } else if (dst.size() + 1 + r.text.size() <= maxBytes) {
            dst.push_back(' ');
            dst += r.text;
        } else {
            r.truncated = true;
        }
        tag.present = true;
    }
    tag.sanitized = tag.sanitized || r.sanitized;
    tag.truncated = tag.truncated || r.truncated;
}

void parseTagSection(std::span<const std::uint8_t> tagBytes, const Limits& limits, PsfContainer& out)
{
    if (tagBytes.size() < 5 || std::memcmp(tagBytes.data(), "[TAG]", 5) != 0)
        return;

    const std::size_t usable = std::min<std::size_t>(tagBytes.size() - 5, kMaxTagSectionBytes);
    if (tagBytes.size() - 5 > kMaxTagSectionBytes)
        out.info.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "PSF [TAG] section truncated to 256 KiB"});

    const std::string_view text(reinterpret_cast<const char*>(tagBytes.data() + 5), usable);
    std::array<std::string, 8> auxSlots;

    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        pos = (nl < text.size()) ? nl + 1 : text.size();

        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;

        const std::string key = toLowerAscii(trimAscii(line.substr(0, eq)));
        const std::string_view val = trimAscii(line.substr(eq + 1));
        if (key.empty() || val.empty()) continue;

        if (key == "_lib") {
            out.primaryLib = std::string(val);
            continue;
        }
        if (key.size() == 5 && key.rfind("_lib", 0) == 0 && key[4] >= '2' && key[4] <= '9') {
            auxSlots[static_cast<std::size_t>(key[4] - '2')] = std::string(val);
            continue;
        }

        // Zachowaj wszystkie tagi poza _lib* w sanitizedTagsRaw do ewentualnego przepakowania scalonego PSF.
        if (out.sanitizedTagsRaw.size() + key.size() + val.size() + 2 <= kMaxTagSectionBytes) {
            out.sanitizedTagsRaw += key;
            out.sanitizedTagsRaw.push_back('=');
            out.sanitizedTagsRaw.append(val.data(), val.size());
            out.sanitizedTagsRaw.push_back('\n');
        }

        if (key == "title") {
            appendField(out.info.tags.trackEn, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "artist") {
            appendField(out.info.tags.authorEn, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "game") {
            appendField(out.info.tags.gameEn, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "year") {
            appendField(out.info.tags.releaseDate, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "psfby" || key == "xerby" || key == "ripper") {
            appendField(out.info.tags.converter, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "comment" || key == "copyright" || key == "genre") {
            appendField(out.info.tags.notes, out.info.tags, val, limits.maxTagFieldBytes);
        } else if (key == "length") {
            if (auto ms = parseXsfTimeMs(val); ms && *ms > 0) {
                out.info.subtracks[0].durationMs = *ms;
                out.info.subtracks[0].hasLength = true;
            }
        } else if (key == "fade") {
            if (auto ms = parseXsfTimeMs(val)) {
                out.info.subtracks[0].fadeMs = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(*ms, 60'000ull));
            }
        } else if (key == "volume") {
            const std::string vs(val);
            char* endp = nullptr;
            const float v = std::strtof(vs.c_str(), &endp);
            if (endp && endp != vs.c_str() && std::isfinite(v) && v > 0.0f) {
                out.volume = std::clamp(v, 0.01f, 8.0f);
            }
        } else if (key == "_refresh") {
            int hz = 0;
            const auto res = std::from_chars(val.data(), val.data() + val.size(), hz);
            if (res.ec == std::errc{} && (hz == 50 || hz == 60)) {
                out.refreshHz = static_cast<std::uint32_t>(hz);
                out.hasExplicitRefresh = true;
            }
        }
    }

    for (std::string& slot : auxSlots) {
        if (!slot.empty()) out.auxLibs.push_back(std::move(slot));
    }
}

[[nodiscard]] bool exeRegionLooksPal(std::span<const std::uint8_t> exe) noexcept
{
    if (exe.size() < kPsxExeHeaderSize) return false;
    const std::string_view hdr(reinterpret_cast<const char*>(exe.data() + 0x4C), kPsxExeHeaderSize - 0x4C);
    return hdr.find("Europe area") != std::string_view::npos;
}

[[nodiscard]] bool isMappedPs1Pc(std::uint32_t addr) noexcept
{
    if ((addr & 3u) != 0) return false;
    const std::uint32_t page = addr >> 16;
    return page < 0x0080u || (page >= 0x8000u && page < 0x8080u) ||
           (page >= 0xA000u && page < 0xA080u) || (page >= 0xBFC0u && page < 0xBFC8u);
}

} // namespace

Result<PsfContainer> parsePsfContainer(std::span<const std::uint8_t> file, const Limits& limits)
{
    try {
        const std::uint64_t maxIn = std::min(limits.maxDecompressedBytes, kMaxGmeBytes);
        if (file.size() > maxIn)
            return makeError(ErrorCode::TooLarge, "PSF file exceeds maximum allowed size");
        if (file.size() < kPsfHeaderSize)
            return makeError(ErrorCode::Truncated, "PSF file shorter than 16-byte xSF header", file.size());
        if (std::memcmp(file.data(), "PSF", 3) != 0)
            return makeError(ErrorCode::BadSignature, "missing PSF signature", 0);
        if (file[3] != 0x01)
            return makeError(ErrorCode::BadHeader, "unsupported xSF version (only PlayStation 1 PSF 0x01 is supported)", 3);

        const std::uint32_t reservedSize = rdLe32(file.data() + 4);
        const std::uint32_t compressedSize = rdLe32(file.data() + 8);
        const std::uint32_t expectedCrc = rdLe32(file.data() + 12);

        const std::uint64_t compStart = static_cast<std::uint64_t>(kPsfHeaderSize) + reservedSize;
        const std::uint64_t compEnd = compStart + compressedSize;
        if (compStart > file.size() || compEnd > file.size())
            return makeError(ErrorCode::Truncated, "PSF reserved/compressed section extends past EOF", kPsfHeaderSize);

        if (compressedSize == 0)
            return makeError(ErrorCode::BadHeader, "PSF compressed program section is empty", 8);

        const std::span<const std::uint8_t> compSpan = file.subspan(
            static_cast<std::size_t>(compStart), static_cast<std::size_t>(compressedSize));

        const std::uint32_t actualCrc = static_cast<std::uint32_t>(
            crc32(0L, compSpan.data(), static_cast<uInt>(compSpan.size())));
        if (actualCrc != expectedCrc)
            return makeError(ErrorCode::BadHeader, "PSF compressed program CRC32 mismatch", 12);

        const std::uint64_t maxExe = std::min(limits.maxDecompressedBytes, kMaxPsfExeBytes);
        auto exeRes = inflateZlibBounded(compSpan, maxExe, limits.maxDecompressRatio);
        if (!exeRes) return exeRes.error();
        ByteBuffer exe = std::move(exeRes).value();

        if (exe.size() < kPsxExeHeaderSize)
            return makeError(ErrorCode::Truncated, "PSF decompressed PS-X EXE shorter than 0x800-byte header");
        if (std::memcmp(exe.data(), "PS-X EXE", 8) != 0)
            return makeError(ErrorCode::BadHeader, "PSF decompressed payload is not a valid PS-X EXE");

        PsfContainer out;
        out.pc0 = rdLe32(exe.data() + 0x10);
        out.gp0 = rdLe32(exe.data() + 0x14);
        out.textAddr = rdLe32(exe.data() + 0x18);
        const std::uint32_t hdrTextSize = rdLe32(exe.data() + 0x1C);
        const std::uint32_t payloadAvail = static_cast<std::uint32_t>(exe.size() - kPsxExeHeaderSize);
        out.textSize = (hdrTextSize != 0 && hdrTextSize <= payloadAvail) ? hdrTextSize : payloadAvail;
        if (out.textSize > 0x00200000u)
            return makeError(ErrorCode::BadHeader, "PS-X EXE text section exceeds 2 MiB PS1 RAM");

        out.sp0 = rdLe32(exe.data() + 0x30);
        if (out.sp0 == 0) out.sp0 = 0x801FFF00u;

        out.refreshHz = exeRegionLooksPal(exe) ? 50u : 60u;

        out.info.format = TrackFormat::Psf;
        out.info.formatLabel = "PSF";
        out.info.trackCount = 1;
        out.info.defaultSubtrack = 0;
        out.info.tags.systemEn = "PlayStation";
        out.info.tags.present = true;
        out.info.subtracks.resize(1);
        out.info.subtracks[0].index = 0;

        if (compEnd < file.size()) {
            parseTagSection(file.subspan(static_cast<std::size_t>(compEnd)), limits, out);
        }

        // Walidacja pc0: niezmapowany adres wywolalby dereferencje NULL w libupse (PSXM == NULL).
        // pc0 == 0 dopuszczamy wylacznie dla .minipsf z _lib (punkt startowy dziedziczony z .psflib).
        if (out.pc0 == 0) {
            if (out.primaryLib.empty())
                return makeError(ErrorCode::BadHeader, "PS-X EXE entry point pc0 is zero without _lib");
        } else if (!isMappedPs1Pc(out.pc0)) {
            return makeError(ErrorCode::BadHeader, "PS-X EXE entry point pc0 outside mapped PS1 memory");
        }

        if (!out.info.tags.trackEn.empty())
            out.info.subtracks[0].title = out.info.tags.trackEn;
        if (out.info.tags.truncated)
            out.info.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "metadata field truncated to the length limit"});
        if (out.info.tags.sanitized)
            out.info.warnings.push_back({WarningCode::TagSanitized, kNoOffset, "metadata text sanitized (control / directional characters)"});

        out.exeBytes = std::move(exe);
        return out;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while parsing PSF container");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in parsePsfContainer");
    }
}

Result<GmeHeaderInfo> parsePsfHeader(std::span<const std::uint8_t> file, const Limits& limits)
{
    auto res = parsePsfContainer(file, limits);
    if (!res) return res.error();
    return std::move(res.value().info);
}

Result<ByteBuffer> packPsf1(std::span<const std::uint8_t> exeBytes, std::string_view tagsBlock)
{
    try {
        if (exeBytes.size() < kPsxExeHeaderSize || std::memcmp(exeBytes.data(), "PS-X EXE", 8) != 0)
            return makeError(ErrorCode::InvalidArgument, "packPsf1 requires a valid PS-X EXE buffer");
        if (exeBytes.size() > kMaxPsfExeBytes)
            return makeError(ErrorCode::TooLarge, "PS-X EXE buffer too large to pack");

        uLongf compBound = compressBound(static_cast<uLong>(exeBytes.size()));
        ByteBuffer out;
        out.resize(kPsfHeaderSize + compBound);

        uLongf compLen = compBound;
        const int rc = compress2(out.data() + kPsfHeaderSize, &compLen,
                                 exeBytes.data(), static_cast<uLong>(exeBytes.size()),
                                 Z_BEST_SPEED);
        if (rc != Z_OK)
            return makeError(ErrorCode::Internal, "zlib compress2 failed while packing PSF1");

        out.resize(kPsfHeaderSize + compLen);
        out[0] = 'P';
        out[1] = 'S';
        out[2] = 'F';
        out[3] = 0x01;
        wrLe32(out.data() + 4, 0);
        wrLe32(out.data() + 8, static_cast<std::uint32_t>(compLen));
        const std::uint32_t crc = static_cast<std::uint32_t>(
            crc32(0L, out.data() + kPsfHeaderSize, static_cast<uInt>(compLen)));
        wrLe32(out.data() + 12, crc);

        if (!tagsBlock.empty()) {
            const std::size_t prev = out.size();
            out.resize(prev + 5 + tagsBlock.size());
            std::memcpy(out.data() + prev, "[TAG]", 5);
            std::memcpy(out.data() + prev + 5, tagsBlock.data(), tagsBlock.size());
        }
        return out;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while packing PSF1");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in packPsf1");
    }
}

} // namespace vgmplay::format
