// vgmplay - modul loader: loadTrackFromFile / loadTrackFromMemory (ADR 0002 pkt 8).
// Watek: blokujace; wolac z workera. Bez wyjatkow na zewnatrz (bad_alloc -> OutOfMemory).
#include "vgmplay/loader.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fstream>
#endif

namespace vgmplay::loader {
namespace {

[[nodiscard]] Error cancelled()
{
    return makeError(ErrorCode::Cancelled, "loading cancelled");
}

[[nodiscard]] bool isGzipMagic(std::span<const std::uint8_t> d) noexcept
{
    return d.size() >= 2 && d[0] == 0x1F && d[1] == 0x8B;
}

// Sciezki w stylu URL ("http://...", "file://...") odrzucamy jawnie - loader czyta tylko pliki lokalne.
[[nodiscard]] bool looksLikeUrl(const std::filesystem::path& p)
{
    const std::wstring s = p.generic_wstring();
    const std::size_t pos = s.find(L"://");
    if (pos == std::wstring::npos || pos < 2) return false;   // pos 1 = litera dysku "C://"
    for (std::size_t i = 0; i < pos; ++i) {
        const wchar_t c = s[i];
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
                        c == L'+' || c == L'-' || c == L'.';
        if (!ok) return false;
    }
    return true;
}

[[nodiscard]] std::uint64_t msToVgmTicks(std::uint64_t ms) noexcept
{
    return (ms / 1000ull) * format::kVgmSampleRate + (ms % 1000ull) * format::kVgmSampleRate / 1000ull;
}

Result<ByteBuffer> readFile(const std::filesystem::path& path, const format::Limits& limits,
                            const CancelToken& cancel, bool rejectReparsePoint = false);

[[nodiscard]] bool isSafeSiblingFilename(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 255) return false;
    if (name == "." || name == "..") return false;
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':') return false;
    }
    return true;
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

[[nodiscard]] std::filesystem::path utf8FilenameToPath(std::string_view name)
{
#if defined(_WIN32)
    if (name.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                           static_cast<int>(name.size()), nullptr, 0);
    if (needed > 0) {
        std::wstring w(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                            static_cast<int>(name.size()), w.data(), needed);
        return std::filesystem::path(std::move(w));
    }
    // Fallback Latin-1 dla starych plikow PSF ze znakami 0x80..0xFF.
    std::wstring w;
    w.reserve(name.size());
    for (unsigned char c : name) w.push_back(static_cast<wchar_t>(c));
    return std::filesystem::path(std::move(w));
#else
    return std::filesystem::path(std::string(name));
#endif
}

struct PsfRamOverlay {
    static constexpr std::size_t kRamSize = 0x00200000u; // 2 MiB PS1 RAM
    ByteBuffer ram;
    std::uint32_t minOff = 0x00200000u;
    std::uint32_t maxEnd = 0;

    PsfRamOverlay() : ram(kRamSize, 0) {}

    void applyExe(const format::PsfContainer& c) noexcept
    {
        if (c.exeBytes.size() <= 0x800u || c.textSize == 0) return;
        const std::size_t avail = std::min<std::size_t>(c.textSize, c.exeBytes.size() - 0x800u);
        std::uint32_t addr = c.textAddr & 0x001FFFFFu;
        const std::uint8_t* src = c.exeBytes.data() + 0x800u;
        std::size_t rem = avail;
        while (rem > 0) {
            const std::size_t chunk = std::min<std::size_t>(rem, kRamSize - addr);
            std::memcpy(ram.data() + addr, src, chunk);
            if (addr < minOff) minOff = addr;
            if (addr + static_cast<std::uint32_t>(chunk) > maxEnd)
                maxEnd = addr + static_cast<std::uint32_t>(chunk);
            src += chunk;
            rem -= chunk;
            addr = 0; // ewentualne zawiniecie 2 MiB
        }
    }
};

constexpr int kMaxPsfLibDepth = 4;
constexpr std::size_t kMaxPsfLibs = 16;

struct PsfInheritedMeta {
    std::uint32_t pc0 = 0;
    std::uint32_t gp0 = 0;
    std::uint32_t sp0 = 0;
    std::uint32_t refreshHz = 60;
    bool hasRefresh = false;
};

[[nodiscard]] std::uint32_t readLe32(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

[[nodiscard]] std::string pathFilenameUtf8(const std::filesystem::path& p)
{
    const auto u8 = p.filename().u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

Result<void> loadPsfLibRecursive(const std::filesystem::path& dir, std::string_view libName,
                                 int depth, bool isPrimaryChain, std::set<std::string>& visited,
                                 std::size_t& loadedLibCount, std::uint64_t& totalBytes,
                                 const format::Limits& limits, const CancelToken& cancel,
                                 PsfRamOverlay& overlay, PsfInheritedMeta& inherited)
{
    if (cancel.isCancelled()) return cancelled();
    if (depth > kMaxPsfLibDepth)
        return makeError(ErrorCode::BadHeader, "PSF _lib nesting depth exceeds maximum (4)");
    if (++loadedLibCount > kMaxPsfLibs)
        return makeError(ErrorCode::LimitExceeded, "too many PSF _lib references (limit 16)");
    if (!isSafeSiblingFilename(libName))
        return makeError(ErrorCode::PathRejected, "unsafe PSF _lib filename (must be a plain filename in the same directory)");

    const std::string key = toLowerAscii(libName);
    if (!visited.insert(key).second)
        return makeError(ErrorCode::BadHeader, "circular PSF _lib reference detected");

    const std::filesystem::path libPath = dir / utf8FilenameToPath(libName);
    auto rawRes = readFile(libPath, limits, cancel, /*rejectReparsePoint=*/true);
    if (!rawRes) return rawRes.error();
    ByteBuffer raw = std::move(rawRes).value();
    if (isGzipMagic(raw)) {
        auto decRes = format::decompressIfGzip(raw, limits);
        if (!decRes) return decRes.error();
        raw = std::move(decRes.value().bytes);
    }
    auto contRes = format::parsePsfContainer(raw, limits);
    if (!contRes) return contRes.error();
    const format::PsfContainer& libCont = contRes.value();

    totalBytes += libCont.exeBytes.size();
    if (totalBytes > limits.maxDecompressedBytes)
        return makeError(ErrorCode::TooLarge, "combined PSF + _lib decompressed size exceeds limit");

    if (libCont.hasExplicitRefresh && !inherited.hasRefresh) {
        inherited.refreshHz = libCont.refreshHz;
        inherited.hasRefresh = true;
    }

    // Kolejnosc jak w specyfikacji xSF / upse_loader_psf1: najpierw _lib bazy, potem obecna biblioteka, potem _lib2..9.
    if (!libCont.primaryLib.empty()) {
        auto r = loadPsfLibRecursive(dir, libCont.primaryLib, depth + 1, isPrimaryChain, visited,
                                     loadedLibCount, totalBytes, limits, cancel, overlay, inherited);
        if (!r) return r.error();
    }
    if (isPrimaryChain) {
        if (libCont.pc0 != 0) inherited.pc0 = libCont.pc0;
        if (libCont.gp0 != 0) inherited.gp0 = libCont.gp0;
        if (libCont.exeBytes.size() >= 0x34u) {
            const std::uint32_t rawSp = readLe32(libCont.exeBytes.data() + 0x30u);
            if (rawSp != 0) inherited.sp0 = rawSp;
        }
    }
    overlay.applyExe(libCont);
    for (const std::string& aux : libCont.auxLibs) {
        auto r = loadPsfLibRecursive(dir, aux, depth + 1, /*isPrimaryChain=*/false, visited,
                                     loadedLibCount, totalBytes, limits, cancel, overlay, inherited);
        if (!r) return r.error();
    }
    visited.erase(key);
    return {};
}

void writeLe32(std::uint8_t* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

// Scala .minipsf + .psflib w jeden samowystarczalny kontener PSF\x01 w pamieci.
Result<ByteBuffer> mergePsfWithLibs(const format::PsfContainer& root, const std::filesystem::path& path,
                                    const format::Limits& limits, const CancelToken& cancel)
{
    const std::filesystem::path dir = path.parent_path();
    PsfRamOverlay overlay;
    std::set<std::string> visited;
    if (!path.filename().empty()) {
        visited.insert(toLowerAscii(pathFilenameUtf8(path)));
    }
    std::size_t loadedLibCount = 0;
    std::uint64_t totalBytes = root.exeBytes.size();
    PsfInheritedMeta inherited;
    inherited.refreshHz = root.refreshHz;
    inherited.hasRefresh = root.hasExplicitRefresh;

    if (!root.primaryLib.empty()) {
        auto r = loadPsfLibRecursive(dir, root.primaryLib, 1, /*isPrimaryChain=*/true, visited,
                                     loadedLibCount, totalBytes, limits, cancel, overlay, inherited);
        if (!r) return r.error();
    }
    overlay.applyExe(root);
    for (const std::string& aux : root.auxLibs) {
        auto r = loadPsfLibRecursive(dir, aux, 1, /*isPrimaryChain=*/false, visited,
                                     loadedLibCount, totalBytes, limits, cancel, overlay, inherited);
        if (!r) return r.error();
    }

    const std::uint32_t finalPc0 = root.pc0 != 0 ? root.pc0 : inherited.pc0;
    const std::uint32_t finalGp0 = root.gp0 != 0 ? root.gp0 : inherited.gp0;
    const std::uint32_t rootRawSp = root.exeBytes.size() >= 0x34u ? readLe32(root.exeBytes.data() + 0x30u) : 0u;
    const std::uint32_t finalSp0 = rootRawSp != 0 ? rootRawSp : (inherited.sp0 != 0 ? inherited.sp0 : 0x801FFF00u);
    if (finalPc0 == 0)
        return makeError(ErrorCode::BadHeader, "merged PSF + _lib has no valid entry point (pc0 == 0)");

    const std::uint32_t segStart = (overlay.maxEnd > overlay.minOff) ? overlay.minOff : (root.textAddr & 0x001FFFFFu);
    const std::uint32_t segSize = (overlay.maxEnd > overlay.minOff) ? (overlay.maxEnd - overlay.minOff) : 0u;

    ByteBuffer mergedExe(0x800u + segSize, 0);
    std::memcpy(mergedExe.data(), root.exeBytes.data(), 0x800u);
    writeLe32(mergedExe.data() + 0x10, finalPc0);
    writeLe32(mergedExe.data() + 0x14, finalGp0);
    writeLe32(mergedExe.data() + 0x18, 0x80000000u | segStart);
    writeLe32(mergedExe.data() + 0x1C, segSize);
    writeLe32(mergedExe.data() + 0x30, finalSp0);
    if (segSize > 0) {
        std::memcpy(mergedExe.data() + 0x800u, overlay.ram.data() + segStart, segSize);
    }

    std::string tags = root.sanitizedTagsRaw;
    if (!root.hasExplicitRefresh && inherited.hasRefresh) {
        tags += "_refresh=" + std::to_string(inherited.refreshHz) + "\n";
    }
    return format::packPsf1(mergedExe, tags);
}

// Wspolna czesc: dane (juz w pamieci) -> LoadedTrack. `owned` (jesli nie null) jest przejmowany bez kopii.
Result<LoadedTrack> loadImpl(std::span<const std::uint8_t> input, ByteBuffer* owned,
                             const std::filesystem::path& path, const format::Limits& limits,
                             const CancelToken& cancel, std::uint16_t subtrack, bool allowDiskLibs)
{
    if (cancel.isCancelled()) return cancelled();

    format::Decompressed dec;
    if (isGzipMagic(input)) {
        auto r = format::decompressIfGzip(input, limits);
        if (!r) return r.error();
        dec = std::move(r).value();
    } else {
        if (input.size() > limits.maxInputBytes)
            return makeError(ErrorCode::TooLarge, "input exceeds size limit");
        if (owned) dec.bytes = std::move(*owned);
        else dec.bytes.assign(input.begin(), input.end());
        dec.wasGzip = false;
    }
    if (cancel.isCancelled()) return cancelled();

    // Podwojny gzip (1F 8B wewnatrz gzip) odrzucamy od razu z kodem BadSignature (zgodnie z kontraktem format.hpp).
    if (isGzipMagic(dec.bytes))
        return makeError(ErrorCode::BadSignature, "nested gzip is not supported", 0);

    const auto fmt = format::identifyTrackFormat(dec.bytes);
    if (fmt && format::isPsfFormat(*fmt)) {
        if (subtrack == kDefaultSubtrack) subtrack = 0;
        if (subtrack != 0)
            return makeError(ErrorCode::InvalidArgument, "PSF tracks do not have subtracks");
        auto contRes = format::parsePsfContainer(dec.bytes, limits);
        if (!contRes) return contRes.error();
        if (cancel.isCancelled()) return cancelled();
        format::PsfContainer cont = std::move(contRes).value();

        const bool hasLibs = !cont.primaryLib.empty() || !cont.auxLibs.empty();
        if (hasLibs && allowDiskLibs && !path.empty()) {
            auto mergedRes = mergePsfWithLibs(cont, path, limits, cancel);
            if (!mergedRes) return mergedRes.error();
            dec.bytes = std::move(mergedRes).value();
        }

        LoadedTrack track;
        track.formatKind = format::TrackFormat::Psf;
        track.subtrack = 0;
        track.subtrackCount = 1;
        track.header.fileSize = dec.bytes.size();
        track.gd3 = cont.info.tags;
        const format::GmeSubtrackInfo& st = cont.info.subtracks[0];
        const std::uint64_t durMs = st.hasLength ? st.durationMs : format::kDefaultGmeDurationMs;
        track.stream.totalSamples = msToVgmTicks(durMs);
        track.stream.hasEndCommand = st.hasLength;
        track.warnings = cont.info.warnings;
        track.gme = std::move(cont.info);

        const std::size_t rawSize = dec.bytes.size();
        dec.bytes.resize(rawSize + format::kParserPadding, 0);
        track.bytes = std::make_shared<const ByteBuffer>(std::move(dec.bytes));
        track.path = path;
        track.wasGzip = dec.wasGzip;
        return track;
    }

    if (fmt && (format::isGmeFormat(*fmt) || format::isModuleFormat(*fmt) || format::isSidFormat(*fmt))) {
        auto gh = format::isModuleFormat(*fmt) ? format::parseModuleHeader(dec.bytes, limits)
                  : format::isSidFormat(*fmt)  ? format::parseSidHeader(dec.bytes, limits)
                                               : format::parseGmeHeader(dec.bytes, limits);
        if (!gh) return gh.error();
        if (cancel.isCancelled()) return cancelled();
        format::GmeHeaderInfo ginfo = std::move(gh).value();
        if (subtrack == kDefaultSubtrack)
            subtrack = ginfo.defaultSubtrack < ginfo.trackCount ? ginfo.defaultSubtrack : 0;
        if (subtrack >= ginfo.trackCount)
            return makeError(ErrorCode::InvalidArgument, "subtrack index out of range");

        LoadedTrack track;
        track.formatKind = ginfo.format;
        track.subtrack = subtrack;
        track.subtrackCount = ginfo.trackCount;
        track.header.fileSize = dec.bytes.size();
        track.gd3 = ginfo.tags;
        const format::GmeSubtrackInfo& st = ginfo.subtracks[subtrack];
        if (!st.title.empty()) {
            track.gd3.trackEn = st.title;
            track.gd3.present = true;
        } else if (ginfo.trackCount > 1 && !track.gd3.gameEn.empty()) {
            track.gd3.trackEn = track.gd3.gameEn + " #" + std::to_string(static_cast<unsigned>(subtrack) + 1u);
            track.gd3.present = true;
        } else if (ginfo.trackCount > 1 && !track.gd3.trackEn.empty()) {
            track.gd3.trackEn = track.gd3.trackEn + " #" + std::to_string(static_cast<unsigned>(subtrack) + 1u);
            track.gd3.present = true;
        }
        const std::uint64_t durMs = st.hasLength ? st.durationMs : format::kDefaultGmeDurationMs;
        track.stream.totalSamples = msToVgmTicks(durMs);
        track.stream.hasEndCommand = st.hasLength && st.loopMs == 0;
        if (st.loopMs > 0) {
            track.stream.loopStartSample = msToVgmTicks(st.introMs);
            const std::uint64_t loopTicks = msToVgmTicks(st.loopMs);
            track.header.loopSamples = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(loopTicks, (std::numeric_limits<std::uint32_t>::max)()));
            track.header.loopOffset = 1; // niezerowy znacznik aktywnej petli dla hasLoop()
        }
        track.warnings = ginfo.warnings;
        track.gme = std::move(ginfo);

        const std::size_t rawSize = dec.bytes.size();
        dec.bytes.resize(rawSize + format::kParserPadding, 0);
        track.bytes = std::make_shared<const ByteBuffer>(std::move(dec.bytes));
        track.path = path;
        track.wasGzip = dec.wasGzip;
        return track;
    }

    if (fmt && format::isLibvgmExtraFormat(*fmt)) {
        if (subtrack == kDefaultSubtrack) subtrack = 0;
        if (subtrack != 0)
            return makeError(ErrorCode::InvalidArgument, "S98/DRO/GYM tracks do not have subtracks");
        auto ex = format::parseLibvgmExtra(dec.bytes, limits);
        if (!ex) return ex.error();
        if (cancel.isCancelled()) return cancelled();
        format::LibvgmExtraInfo info = std::move(ex).value();

        LoadedTrack track;
        track.formatKind = info.format;
        track.subtrack = 0;
        track.subtrackCount = 1;
        track.header = std::move(info.header);
        track.stream = std::move(info.stream);
        track.gd3 = std::move(info.tags);
        track.warnings = track.header.warnings;
        track.warnings.insert(track.warnings.end(), track.stream.warnings.begin(), track.stream.warnings.end());

        ByteBuffer finalBytes = !info.unpackedGym.empty() ? std::move(info.unpackedGym) : std::move(dec.bytes);
        const std::size_t rawSize = finalBytes.size();
        track.header.fileSize = rawSize;
        finalBytes.resize(rawSize + format::kParserPadding, 0);
        track.bytes = std::make_shared<const ByteBuffer>(std::move(finalBytes));
        track.path = path;
        track.wasGzip = dec.wasGzip;
        return track;
    }

    if (subtrack == kDefaultSubtrack) subtrack = 0;
    if (subtrack != 0)
        return makeError(ErrorCode::InvalidArgument, "VGM tracks do not have subtracks");

    LoadedTrack track;
    {
        auto h = format::parseVgmHeader(dec.bytes, limits);
        if (!h) return h.error();
        track.header = std::move(h).value();
    }
    if (cancel.isCancelled()) return cancelled();

    {
        auto s = format::validateCommandStream(dec.bytes, track.header, limits);
        if (!s) return s.error();
        track.stream = std::move(s).value();
    }
    if (cancel.isCancelled()) return cancelled();

    track.warnings = track.header.warnings;
    track.warnings.insert(track.warnings.end(), track.stream.warnings.begin(), track.stream.warnings.end());

    // GD3 jest niekrytyczny: blad -> ostrzezenie Gd3Invalid i puste tagi.
    {
        auto g = format::parseGd3(dec.bytes, track.header, limits);
        if (g) {
            track.gd3 = std::move(g).value();
            if (track.gd3.truncated)
                track.warnings.push_back({WarningCode::TagTruncated, track.header.gd3Offset, "GD3 field truncated to the length limit"});
            if (track.gd3.sanitized)
                track.warnings.push_back({WarningCode::TagSanitized, track.header.gd3Offset, "GD3 text sanitized (control characters / unpaired surrogates)"});
        } else {
            track.warnings.push_back({WarningCode::Gd3Invalid, g.error().byteOffset, "GD3 tag invalid: " + g.error().message});
        }
    }

    // Dopelnienie zerami (pkt 8.7): resize wartosciuje nowe bajty zerami.
    const std::size_t rawSize = dec.bytes.size();
    // Lacki dla libvgm (eofOfs, petla wylaczona przez pre-skan) - wspolne z VgmDecoder::open.
    format::applyLibvgmPatches(dec.bytes, track.header, track.stream);
    if (track.stream.loopDisabled) {
        track.header.loopOffset = 0;
        track.header.loopSamples = 0;
    }
    dec.bytes.resize(rawSize + format::kParserPadding);
    track.bytes = std::make_shared<const ByteBuffer>(std::move(dec.bytes));
    track.path = path;
    track.wasGzip = dec.wasGzip;
    return track;
}

template <class F>
Result<LoadedTrack> guarded(F&& f) noexcept
{
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory while loading track");
    } catch (...) {
        return makeError(ErrorCode::Internal, "unexpected exception while loading track");
    }
}

#if defined(_WIN32)

[[nodiscard]] Error winError(DWORD code, const char* what)
{
    ErrorCode ec = ErrorCode::Io;
    switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME: ec = ErrorCode::NotFound; break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: ec = ErrorCode::AccessDenied; break;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: ec = ErrorCode::OutOfMemory; break;
    default: break;
    }
    return makeError(ec, std::string(what) + " (Win32 error " + std::to_string(code) + ")");
}

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle()
    {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

// Przestrzen nazw urzadzen Win32 (\.\pipe\..., \.\COM1, \.\PhysicalDrive0), \?\pipe\ i \?\GLOBALROOT:
// samo OTWARCIE (nawet z dwDesiredAccess = 0) laczy klienta z potokiem nazwanym, wiec odrzucamy je po nazwie,
// zanim dotkniemy systemu plikow. Zwykle sciezki \?\C:\... pozostaja dozwolone.
[[nodiscard]] bool isDeviceNamespacePath(const std::filesystem::path& p)
{
    std::wstring s = p.native();
    for (wchar_t& c : s) {
        if (c == L'/') c = static_cast<wchar_t>(0x5C);   // '\\'
        else if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    auto starts = [&](const wchar_t* pre) { return s.rfind(pre, 0) == 0; };
    const std::wstring bs(1, static_cast<wchar_t>(0x5C));
    const std::wstring dev = bs + bs + L"." + bs;                 // prefiks urzadzen Win32
    const std::wstring ext = bs + bs + L"?" + bs;                 // prefiks "extended-length"
    // Potok pod hostem: UNC (bs bs host bs pipe bs ...) oraz rozszerzone (ext UNC bs host bs pipe bs ...).
    auto pipeUnderHost = [&](std::size_t hostStart) {
        const std::size_t hostEnd = s.find(static_cast<wchar_t>(0x5C), hostStart);
        if (hostEnd == std::wstring::npos) return false;
        const std::wstring rest = s.substr(hostEnd + 1);
        return rest == L"pipe" || rest.rfind(L"pipe" + bs, 0) == 0;
    };
    const std::wstring extUnc = ext + L"unc" + bs;
    if (starts(extUnc.c_str()) && pipeUnderHost(extUnc.size())) return true;
    if (starts((bs + bs).c_str()) && !starts(dev.c_str()) && !starts(ext.c_str()) && pipeUnderHost(2)) return true;
    return starts(dev.c_str()) || starts((ext + L"pipe" + bs).c_str()) || starts((ext + L"global" + bs).c_str()) ||
           starts((ext + L"globalroot").c_str()) || starts((bs + L"??" + bs).c_str());
}

Result<ByteBuffer> readFile(const std::filesystem::path& path, const format::Limits& limits,
                            const CancelToken& cancel, bool rejectReparsePoint)
{
    if (isDeviceNamespacePath(path))
        return makeError(ErrorCode::PathRejected, "device namespace path (pipe, COM, physical drive)");
    constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD reparseFlag = rejectReparsePoint ? FILE_FLAG_OPEN_REPARSE_POINT : 0u;
    auto openError = [&](DWORD e) -> Error {
        if (e == ERROR_ACCESS_DENIED) {
            const DWORD attr = GetFileAttributesW(path.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
                return makeError(ErrorCode::InvalidArgument, "path is a directory");
        }
        return winError(e, "cannot open file");
    };

    // Krok 1: otwarcie BEZ prawa dostepu (dwDesiredAccess = 0: tylko metadane) i sprawdzenie typu. Wlasciwe
    // otwarcie z GENERIC_READ moze miec skutki uboczne dla urzadzen (np. polaczenie z potokiem nazwanym,
    // otwarcie portu/tasmy), wiec zwykly plik na dysku (FILE_TYPE_DISK) musi byc potwierdzony wczesniej.
    BY_HANDLE_FILE_INFORMATION probeInfo{};
    {
        Handle probe;
        probe.h = CreateFileW(path.c_str(), 0, kShareAll, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | reparseFlag, nullptr);
        if (probe.h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            // Urzadzenia konsolowe (CON, CONIN$...) nie daja sie otworzyc bez prawa dostepu: ERROR_INVALID_PARAMETER.
            if (e == ERROR_INVALID_PARAMETER)
                return makeError(ErrorCode::PathRejected, "not a regular file (device cannot be opened for query)");
            return openError(e);
        }
        if (GetFileType(probe.h) != FILE_TYPE_DISK)
            return makeError(ErrorCode::PathRejected, "not a regular file (device or pipe)");
        if (!GetFileInformationByHandle(probe.h, &probeInfo))
            return winError(GetLastError(), "cannot query file information");
        if (rejectReparsePoint && (probeInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return makeError(ErrorCode::PathRejected, "symlink/reparse point rejected");
        if (probeInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            return makeError(ErrorCode::InvalidArgument, "path is a directory");
    }

    // Krok 2: wlasciwe otwarcie. Sciezka mogla sie zmienic miedzy krokami (TOCTOU), wiec typ sprawdzamy
    // ponownie na nowym uchwycie i porownujemy tozsamosc pliku (wolumin + indeks) z uchwytem z kroku 1.
    Handle f;
    f.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | reparseFlag, nullptr);
    if (f.h == INVALID_HANDLE_VALUE) return openError(GetLastError());
    // Tylko zwykly plik na dysku: odrzuca urzadzenia znakowe (CON, NUL, COMx) i potoki.
    if (GetFileType(f.h) != FILE_TYPE_DISK)
        return makeError(ErrorCode::PathRejected, "not a regular file (device or pipe)");
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(f.h, &info)) return winError(GetLastError(), "cannot query file information");
    if (rejectReparsePoint && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return makeError(ErrorCode::PathRejected, "symlink/reparse point rejected");
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return makeError(ErrorCode::InvalidArgument, "path is a directory");
    if (info.dwVolumeSerialNumber != probeInfo.dwVolumeSerialNumber || info.nFileIndexHigh != probeInfo.nFileIndexHigh ||
        info.nFileIndexLow != probeInfo.nFileIndexLow)
        return makeError(ErrorCode::PathRejected, "file changed between the type check and opening");

    // Rozmiar z otwartego uchwytu (bez TOCTOU), PRZED alokacja.
    const std::uint64_t size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (size > limits.maxInputBytes) return makeError(ErrorCode::TooLarge, "file exceeds size limit");

    ByteBuffer buf(static_cast<std::size_t>(size));
    constexpr DWORD kChunk = 1u << 20;
    std::size_t done = 0;
    while (done < buf.size()) {
        if (cancel.isCancelled()) return cancelled();
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(kChunk, buf.size() - done));
        DWORD got = 0;
        if (!ReadFile(f.h, buf.data() + done, want, &got, nullptr)) return winError(GetLastError(), "read error");
        if (got == 0) break;    // plik skrocony w trakcie czytania
        done += got;
    }
    if (done != buf.size()) return makeError(ErrorCode::Io, "file shrank while reading");
    return buf;
}

#else  // przenosny wariant zapasowy (projekt celuje w Windows)

Result<ByteBuffer> readFile(const std::filesystem::path& path, const format::Limits& limits,
                            const CancelToken& cancel, bool rejectReparsePoint)
{
    std::error_code ec;
    if (rejectReparsePoint && std::filesystem::is_symlink(path, ec))
        return makeError(ErrorCode::PathRejected, "symlink rejected");
    if (!std::filesystem::is_regular_file(path, ec))
        return makeError(ec ? ErrorCode::NotFound : ErrorCode::PathRejected, "not a regular file");
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return makeError(ErrorCode::Io, "cannot open file");
    const std::streamoff size = in.tellg();
    if (size < 0) return makeError(ErrorCode::Io, "cannot determine file size");
    if (static_cast<std::uint64_t>(size) > limits.maxInputBytes)
        return makeError(ErrorCode::TooLarge, "file exceeds size limit");
    in.seekg(0);
    ByteBuffer buf(static_cast<std::size_t>(size));
    if (cancel.isCancelled()) return cancelled();
    if (!buf.empty() && !in.read(reinterpret_cast<char*>(buf.data()), size)) return makeError(ErrorCode::Io, "read error");
    return buf;
}

#endif

} // namespace

Result<LoadedTrack> loadTrackFromFile(const std::filesystem::path& path, const format::Limits& limits,
                                      const CancelToken& cancel, std::uint16_t subtrack)
{
    return guarded([&]() -> Result<LoadedTrack> {
        if (path.empty()) return makeError(ErrorCode::InvalidArgument, "empty path");
        if (looksLikeUrl(path)) return makeError(ErrorCode::PathRejected, "URLs are not supported");
        if (cancel.isCancelled()) return cancelled();
        auto data = readFile(path, limits, cancel);
        if (!data) return data.error();
        ByteBuffer buf = std::move(data).value();
        return loadImpl(buf, &buf, path, limits, cancel, subtrack, /*allowDiskLibs=*/true);
    });
}

Result<LoadedTrack> loadTrackFromMemory(std::span<const std::uint8_t> input, const std::filesystem::path& path,
                                        const format::Limits& limits, const CancelToken& cancel,
                                        std::uint16_t subtrack)
{
    return guarded([&]() -> Result<LoadedTrack> {
        return loadImpl(input, nullptr, path, limits, cancel, subtrack, /*allowDiskLibs=*/false);
    });
}

} // namespace vgmplay::loader
