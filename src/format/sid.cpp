// vgmplay - modul format: pre-walidacja naglowkow Commodore 64 SID (PSID / RSID v1..v4).
// Czysta funkcja bez I/O i bez libsidplayfp (obrona w glebi przed przekazaniem bufora do SidTune).
#include "vgmplay/format.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <string>

#include "internal.hpp"

namespace vgmplay::format {
namespace {

constexpr std::uint64_t kMaxSidFileBytes = 0x10080ull; // 64 KiB pamieci C64 + 124 B naglowka

[[nodiscard]] std::uint16_t rdBe16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

[[nodiscard]] std::uint32_t rdBe32(const std::uint8_t* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

// Tablica Windows-1252 dla zakresu 0x80..0x9F (0 = znak sterujacy C1 do usuniecia).
constexpr std::uint16_t kCp1252Map[32] = {
    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x0000, 0x017D, 0x0000,
    0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178,
};

void appendCpUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

[[nodiscard]] constexpr std::size_t cpLen(std::uint32_t cp) noexcept
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : 3;
}

detail::Utf8Result sanitizeSidField(std::span<const std::uint8_t> raw, std::uint32_t maxBytes)
{
    detail::Utf8Result r;
    std::size_t len = 0;
    while (len < raw.size() && raw[len] != 0) ++len;
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' || raw[len - 1] == '\r' || raw[len - 1] == '\n'))
        --len;
    r.text.reserve(std::min<std::size_t>(len * 2u, maxBytes));

    for (std::size_t i = 0; i < len; ++i) {
        const std::uint8_t b = raw[i];
        std::uint32_t cp = b;
        if (b >= 0x80 && b <= 0x9F) {
            cp = kCp1252Map[b - 0x80];
            if (cp == 0) {
                r.sanitized = true;
                continue;
            }
        } else if (b < 0x20 || b == 0x7F) {
            if (b == '\t' || b == '\r' || b == '\n') {
                cp = ' ';
                r.sanitized = true;
            } else {
                r.sanitized = true;
                continue;
            }
        }
        if (r.text.size() + cpLen(cp) > maxBytes) {
            r.truncated = true;
            break;
        }
        appendCpUtf8(r.text, cp);
    }
    while (!r.text.empty() && r.text.back() == ' ') r.text.pop_back();
    return r;
}

void assignSidTag(std::string& dst, Gd3Tag& tag, std::span<const std::uint8_t> raw, std::uint32_t maxBytes)
{
    auto res = sanitizeSidField(raw, maxBytes);
    if (res.sanitized) tag.sanitized = true;
    if (res.truncated) tag.truncated = true;
    if (!res.text.empty()) {
        dst = std::move(res.text);
        tag.present = true;
    }
}

} // namespace

Result<GmeHeaderInfo> parseSidHeader(std::span<const std::uint8_t> f, const Limits& limits)
{
    try {
        const std::uint64_t maxBytes = std::min<std::uint64_t>(limits.maxDecompressedBytes, kMaxSidFileBytes);
        if (f.size() > maxBytes)
            return makeError(ErrorCode::TooLarge, "SID file exceeds maximum C64 memory size");
        if (f.size() < 4)
            return makeError(ErrorCode::Truncated, "SID file shorter than 4-byte magic", 0);

        const bool isPsid = std::memcmp(f.data(), "PSID", 4) == 0;
        const bool isRsid = std::memcmp(f.data(), "RSID", 4) == 0;
        if (!isPsid && !isRsid)
            return makeError(ErrorCode::BadSignature, "missing PSID/RSID signature", 0);
        if (f.size() < 0x78)
            return makeError(ErrorCode::Truncated, "SID file shorter than v1 header", 0);

        const std::uint16_t version = rdBe16(&f[0x04]);
        if (isPsid && (version < 1 || version > 4))
            return makeError(ErrorCode::UnsupportedVersion, "unsupported PSID version", 0x04);
        if (isRsid && (version < 2 || version > 4))
            return makeError(ErrorCode::UnsupportedVersion, "unsupported RSID version", 0x04);

        const std::size_t minHeaderSize = version == 1 ? 0x76u : 0x7Cu;
        if (f.size() < minHeaderSize + 2u)
            return makeError(ErrorCode::Truncated, "SID v2+ header truncated", 0x04);

        const std::uint16_t dataOfs = rdBe16(&f[0x06]);
        const std::uint16_t loadAddr = rdBe16(&f[0x08]);
        const std::uint16_t initAddr = rdBe16(&f[0x0A]);
        const std::uint16_t playAddr = rdBe16(&f[0x0C]);
        const std::uint16_t songs = rdBe16(&f[0x0E]);
        const std::uint16_t startSong = rdBe16(&f[0x10]);
        const std::uint32_t speed = rdBe32(&f[0x12]);

        if (dataOfs < minHeaderSize || dataOfs >= f.size())
            return makeError(ErrorCode::BadHeader, "SID dataOffset out of range", 0x06);
        if (songs == 0)
            return makeError(ErrorCode::BadHeader, "SID song count is zero", 0x0E);
        if (songs > kMaxGmeSubtracks)
            return makeError(ErrorCode::LimitExceeded, "SID song count exceeds 256", 0x0E);

        std::uint16_t actualLoad = loadAddr;
        std::size_t payloadOfs = dataOfs;
        if (loadAddr == 0) {
            if (payloadOfs + 2u >= f.size())
                return makeError(ErrorCode::Truncated, "SID embedded load address truncated", payloadOfs);
            actualLoad = detail::rd16(&f[payloadOfs]);
            payloadOfs += 2u;
        }
        const std::size_t c64Len = f.size() - payloadOfs;
        if (c64Len == 0 || static_cast<std::uint32_t>(actualLoad) + c64Len > 0x10000u)
            return makeError(ErrorCode::BadHeader, "SID C64 payload exceeds 64 KiB address space", 0x08);

        std::uint16_t flags = 0;
        if (version >= 2) {
            flags = rdBe16(&f[0x76]);
            if (flags & 0x01u)
                return makeError(ErrorCode::UnsupportedVersion, "Compute! MUS flag in PSID is unsupported", 0x76);
        }

        if (isRsid) {
            if (loadAddr != 0 || playAddr != 0 || speed != 0)
                return makeError(ErrorCode::BadHeader, "RSID requires zero loadAddr, playAddr and speed", 0x08);
            if (actualLoad < 0x07E8u)
                return makeError(ErrorCode::BadHeader, "RSID load address below $07E8", dataOfs);
            if (flags & 0x02u)
                return makeError(ErrorCode::UnsupportedVersion, "RSID BASIC tunes require external C64 BASIC ROM", 0x76);
            if ((initAddr >= 0xA000u && initAddr <= 0xBFFFu) || initAddr >= 0xD000u)
                return makeError(ErrorCode::BadHeader, "RSID init address points into ROM/IO space", 0x0A);
        }

        GmeHeaderInfo out;
        out.format = TrackFormat::Sid;
        out.formatLabel = (isRsid ? "RSID v" : "PSID v") + std::to_string(version);
        out.trackCount = songs;
        out.defaultSubtrack = (startSong >= 1 && startSong <= songs) ? static_cast<std::uint16_t>(startSong - 1u) : 0u;

        assignSidTag(out.tags.trackEn, out.tags, f.subspan(0x16, 32), limits.maxTagFieldBytes);
        if (songs > 1 && !out.tags.trackEn.empty())
            out.tags.gameEn = out.tags.trackEn;
        assignSidTag(out.tags.authorEn, out.tags, f.subspan(0x36, 32), limits.maxTagFieldBytes);
        assignSidTag(out.tags.releaseDate, out.tags, f.subspan(0x56, 32), limits.maxTagFieldBytes);

        const unsigned sidModelBits = (flags >> 4) & 0x03u;
        if (sidModelBits == 1u) out.tags.systemEn = "Commodore 64 (MOS 6581)";
        else if (sidModelBits == 2u) out.tags.systemEn = "Commodore 64 (CSG 8580)";
        else out.tags.systemEn = "Commodore 64";
        out.tags.present = true;

        if (out.tags.truncated)
            out.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "SID metadata truncated"});
        if (out.tags.sanitized)
            out.warnings.push_back({WarningCode::TagSanitized, kNoOffset, "SID metadata sanitized"});

        out.subtracks.resize(songs);
        for (std::uint16_t i = 0; i < songs; ++i) {
            out.subtracks[i].index = i;
            out.subtracks[i].durationMs = kDefaultGmeDurationMs;
            out.subtracks[i].introMs = kDefaultGmeDurationMs;
            out.subtracks[i].hasLength = false;
        }
        return out;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory parsing SID header");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in parseSidHeader");
    }
}

} // namespace vgmplay::format
