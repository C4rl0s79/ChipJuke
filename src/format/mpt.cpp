// vgmplay - modul format: rozpoznawanie i walidacja modulow trackerowych (MOD, XM, S3M, IT...)
// przez libopenmpt z pominieciem ladowania probek PCM (szybkie skanowanie folderow i obrona w glebi).
#include "vgmplay/format.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <new>
#include <ostream>
#include <streambuf>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <libopenmpt/libopenmpt.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "internal.hpp"

namespace vgmplay::format {
namespace {

class NullStreambuf final : public std::streambuf {
protected:
    int overflow(int c) override { return c; }
};

void appendCpUtf8(std::string& out, std::uint32_t cp)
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

[[nodiscard]] constexpr std::size_t cpLenUtf8(std::uint32_t cp) noexcept
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
}

[[nodiscard]] constexpr bool isBidiControl(std::uint32_t cp) noexcept
{
    return cp == 0x061C || cp == 0x200E || cp == 0x200F ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

detail::Utf8Result sanitizeUtf8Text(std::string_view src, std::uint32_t maxBytes, bool allowNewlines)
{
    detail::Utf8Result r;
    // Zdejmij koncowe biale znaki.
    while (!src.empty() && (src.back() == ' ' || src.back() == '\t' || src.back() == '\r' || src.back() == '\n'))
        src.remove_suffix(1);
    r.text.reserve(std::min<std::size_t>(src.size(), maxBytes));

    std::size_t i = 0;
    while (i < src.size()) {
        const auto b0 = static_cast<std::uint8_t>(src[i]);
        std::uint32_t cp = 0;
        std::size_t step = 1;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < src.size()) {
            const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
            if ((b1 & 0xC0) == 0x80) {
                const std::uint32_t v = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (v >= 0x80) { cp = v; step = 2; }
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < src.size()) {
            const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(src[i + 2]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                const std::uint32_t v = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (v >= 0x800 && (v < 0xD800 || v > 0xDFFF)) { cp = v; step = 3; }
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < src.size()) {
            const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(src[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(src[i + 3]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
                const std::uint32_t v =
                    ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; step = 4; }
            }
        }
        if (cp == 0 && b0 >= 0x80) {
            cp = 0xFFFD;
            r.sanitized = true;
        }
        i += step;

        if (cp == '\r') {
            if (allowNewlines) {
                if (i < src.size() && src[i] == '\n') continue;
                cp = '\n';
            } else {
                cp = ' ';
                r.sanitized = true;
            }
        } else if (cp == '\n') {
            if (!allowNewlines) {
                cp = ' ';
                r.sanitized = true;
            }
        } else if (cp == '\t') {
            cp = ' ';
        } else if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || isBidiControl(cp)) {
            r.sanitized = true;
            continue;
        }

        const std::size_t need = cpLenUtf8(cp);
        if (r.text.size() + need > maxBytes) {
            r.truncated = true;
            break;
        }
        appendCpUtf8(r.text, cp);
    }
    while (!r.text.empty() && r.text.back() == ' ') r.text.pop_back();
    return r;
}

void assignField(std::string& dst, Gd3Tag& tags, std::string_view raw, std::uint32_t maxBytes,
                 bool allowNewlines = false)
{
    if (raw.empty()) return;
    auto u = sanitizeUtf8Text(raw, maxBytes, allowNewlines);
    if (u.sanitized) tags.sanitized = true;
    if (u.truncated) tags.truncated = true;
    dst = std::move(u.text);
}

std::string upperAscii(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc >= 0x21 && uc <= 0x7E)
            out.push_back(static_cast<char>(std::toupper(uc)));
    }
    return out;
}

} // namespace

namespace detail {

bool probeModuleFormat(std::span<const std::uint8_t> raw) noexcept
{
    if (raw.size() < 4) return false;
    try {
        const std::size_t probeLen = std::min<std::size_t>(
            raw.size(), openmpt::probe_file_header_get_recommended_size());
        const int res = openmpt::probe_file_header(
            openmpt::probe_file_header_flags_default2,
            raw.data(), probeLen, static_cast<std::uint64_t>(raw.size()));
        return res == openmpt::probe_file_header_result_success;
    } catch (...) {
        return false;
    }
}

} // namespace detail

Result<GmeHeaderInfo> parseModuleHeader(std::span<const std::uint8_t> file, const Limits& limits)
{
    try {
        if (file.size() < 4)
            return makeError(ErrorCode::Truncated, "tracker module shorter than minimal header", 0);
        if (file.size() > limits.maxDecompressedBytes)
            return makeError(ErrorCode::TooLarge, "tracker module exceeds maximum allowed size");
        if (!detail::probeModuleFormat(file))
            return makeError(ErrorCode::BadSignature, "unrecognized tracker module signature", 0);

        NullStreambuf nullBuf;
        std::ostream nullLog(&nullBuf);
        const std::map<std::string, std::string> ctls{
            {"load.skip_samples", "1"},
            {"load.skip_plugins", "1"},
        };

        openmpt::module mod(file.data(), file.size(), nullLog, ctls);

        const std::int32_t numChannels = mod.get_num_channels();
        if (numChannels <= 0 || numChannels > 128)
            return makeError(ErrorCode::BadHeader, "tracker module has invalid channel count");

        GmeHeaderInfo out;
        out.format = TrackFormat::Module;
        out.formatLabel = upperAscii(mod.get_metadata("type"));
        if (out.formatLabel.empty()) out.formatLabel = "MOD";

        assignField(out.tags.trackEn, out.tags, mod.get_metadata("title"), limits.maxTagFieldBytes);
        assignField(out.tags.authorEn, out.tags, mod.get_metadata("artist"), limits.maxTagFieldBytes);
        assignField(out.tags.systemEn, out.tags, mod.get_metadata("type_long"), limits.maxTagFieldBytes);
        assignField(out.tags.releaseDate, out.tags, mod.get_metadata("date"), limits.maxTagFieldBytes);

        const std::string tracker = mod.get_metadata("tracker");
        if (!tracker.empty() && tracker != mod.get_metadata("type_long"))
            assignField(out.tags.converter, out.tags, tracker, limits.maxTagFieldBytes);

        assignField(out.tags.notes, out.tags, mod.get_metadata("message_raw"), limits.maxTagFieldBytes, true);

        out.tags.present = !out.tags.trackEn.empty() || !out.tags.authorEn.empty() ||
                           !out.tags.systemEn.empty() || !out.tags.releaseDate.empty() ||
                           !out.tags.converter.empty() || !out.tags.notes.empty();

        const std::int32_t rawSubsongs = std::max<std::int32_t>(1, mod.get_num_subsongs());
        std::uint16_t subCount = static_cast<std::uint16_t>(
            std::min<std::int32_t>(rawSubsongs, kMaxGmeSubtracks));
        if (rawSubsongs > static_cast<std::int32_t>(kMaxGmeSubtracks)) {
            out.warnings.push_back({WarningCode::Other, kNoOffset,
                "module subsong count clamped to 256"});
        }
        out.trackCount = subCount;
        out.defaultSubtrack = 0;

        const std::vector<std::string> subNames = mod.get_subsong_names();
        out.subtracks.reserve(subCount);

        constexpr double kMaxSongSeconds = 24.0 * 3600.0;
        for (std::uint16_t i = 0; i < subCount; ++i) {
            GmeSubtrackInfo st;
            st.index = i;
            if (i < subNames.size() && !subNames[i].empty()) {
                auto u = sanitizeUtf8Text(subNames[i], limits.maxTagFieldBytes, false);
                if (u.sanitized) out.tags.sanitized = true;
                if (u.truncated) out.tags.truncated = true;
                st.title = std::move(u.text);
            } else if (subCount == 1 && !out.tags.trackEn.empty()) {
                st.title = out.tags.trackEn;
            }

            mod.select_subsong(static_cast<std::int32_t>(i));
            const double durSec = mod.get_duration_seconds();
            if (std::isfinite(durSec) && durSec > 0.0) {
                const double clampedSec = std::min(durSec, kMaxSongSeconds);
                const std::uint64_t durMs = std::max<std::uint64_t>(
                    1, static_cast<std::uint64_t>(std::llround(clampedSec * 1000.0)));
                st.durationMs = durMs;
                st.introMs = durMs;
                st.hasLength = true;

                const std::int32_t numOrders = mod.get_num_orders();
                const std::int32_t restartOrder = mod.get_restart_order(static_cast<std::int32_t>(i));
                const std::int32_t restartRow = mod.get_restart_row(static_cast<std::int32_t>(i));
                if (restartOrder >= 0 && restartOrder < numOrders) {
                    const double introSec = mod.get_time_at_position(restartOrder, restartRow);
                    // Jawny skok w srodek utworu (intro + petla, np. Bxx / restartPos > 0).
                    if (std::isfinite(introSec) && introSec > 0.0 && introSec + 0.05 < clampedSec) {
                        const std::uint64_t introMs = static_cast<std::uint64_t>(std::llround(introSec * 1000.0));
                        if (introMs < durMs) {
                            st.introMs = introMs;
                            st.loopMs = durMs - introMs;
                        }
                    }
                }
            }
            out.subtracks.push_back(std::move(st));
        }

        if (out.tags.truncated)
            out.warnings.push_back({WarningCode::TagTruncated, kNoOffset, "module metadata field truncated to the length limit"});
        if (out.tags.sanitized)
            out.warnings.push_back({WarningCode::TagSanitized, kNoOffset, "module metadata text sanitized (control / directional characters)"});

        return out;
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while parsing tracker module header");
    } catch (const openmpt::exception& e) {
        return makeError(ErrorCode::BadHeader, std::string("libopenmpt rejected module: ") + e.what());
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception in parseModuleHeader");
    }
}

} // namespace vgmplay::format
