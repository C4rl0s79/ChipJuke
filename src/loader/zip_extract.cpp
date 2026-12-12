// vgmplay - modul loader: bezpieczny ekstraktor archiwow .zip (Store + Deflate via zlib).
#include "vgmplay/zip_extract.hpp"
#include "vgmplay/format.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

namespace vgmplay::loader {
namespace fs = std::filesystem;
namespace {

constexpr std::uint32_t kSigEocd = 0x06054b50u;
constexpr std::uint32_t kSigCen  = 0x02014b50u;
constexpr std::uint32_t kSigLoc  = 0x04034b50u;

constexpr std::size_t   kMaxEntries          = 4096;
constexpr std::uint64_t kMaxCentralDirBytes  = 16ull * 1024ull * 1024ull;  // 16 MiB
constexpr std::uint64_t kMaxTotalUnpacked    = 512ull * 1024ull * 1024ull; // 512 MiB
constexpr std::uint64_t kMaxSingleFileBytes  = 128ull * 1024ull * 1024ull; // 128 MiB
constexpr std::size_t   kIoBufSize           = 65536;

std::uint16_t rd16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t rd32(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string lowerAscii(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Normalizuje nazwe wpisu ZIP do bezpiecznych segmentow wzglednych. Zwraca puste vector gdy wpis jest niebezpieczny/pomijany.
std::vector<std::string> sanitizeZipEntryParts(std::string_view rawName)
{
    std::string norm(rawName);
    for (char& c : norm) {
        if (c == '\\') c = '/';
        if (static_cast<unsigned char>(c) < 0x20u) return {};
    }
    while (!norm.empty() && norm.front() == '/') norm.erase(norm.begin());
    if (norm.empty() || norm.back() == '/') return {};

    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos < norm.size()) {
        std::size_t slash = norm.find('/', pos);
        if (slash == std::string::npos) slash = norm.size();
        std::string seg = norm.substr(pos, slash - pos);
        pos = slash + 1;
        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return {}; // Zip Slip
        if (seg.find(':') != std::string::npos) return {}; // litera dysku / strumien NTFS
        for (char& c : seg) {
            if (c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') c = '_';
        }
        parts.push_back(std::move(seg));
    }
    if (parts.empty()) return {};
    // Pomijamy metadane macOS.
    if (parts.front() == "__MACOSX" || parts.back() == ".DS_Store") return {};
    return parts;
}

fs::path joinParts(const fs::path& base, const std::vector<std::string>& parts, std::size_t startIdx)
{
    fs::path p = base;
    for (std::size_t i = startIdx; i < parts.size(); ++i) {
        p /= fs::path(std::u8string(parts[i].begin(), parts[i].end()));
    }
    return p;
}

struct CenEntry {
    std::vector<std::string> parts;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint32_t compSize = 0;
    std::uint32_t uncompSize = 0;
    std::uint32_t localHeaderOffset = 0;
};

bool isCancelled(const std::atomic<bool>* cancel) noexcept
{
    return cancel && cancel->load(std::memory_order_relaxed);
}

bool unpackEntry(std::ifstream& in, const CenEntry& e, const fs::path& outPath,
                 std::uint64_t& totalUnpacked, const std::atomic<bool>* cancel, std::string& err)
{
    if (e.uncompSize > kMaxSingleFileBytes) {
        err = "Plik w archiwum przekracza limit rozmiaru";
        return false;
    }
    if (e.flags & 0x0001u) {
        // Szyfrowany wpis - pomijamy bez przerywania reszty archiwum.
        return true;
    }
    if (e.method != 0 && e.method != 8) {
        return true;
    }

    in.seekg(static_cast<std::streamoff>(e.localHeaderOffset), std::ios::beg);
    std::array<std::uint8_t, 30> loc{};
    if (!in.read(reinterpret_cast<char*>(loc.data()), static_cast<std::streamsize>(loc.size()))) {
        err = "Nie mozna odczytac naglowka pliku w ZIP";
        return false;
    }
    if (rd32(loc.data()) != kSigLoc) {
        err = "Nieprawidlowa sygnatura naglowka lokalnego ZIP";
        return false;
    }
    const std::uint16_t fnLen = rd16(loc.data() + 26);
    const std::uint16_t exLen = rd16(loc.data() + 28);
    in.seekg(static_cast<std::streamoff>(fnLen) + static_cast<std::streamoff>(exLen), std::ios::cur);
    if (!in.good()) {
        err = "Uszkodzone dane w archiwum ZIP";
        return false;
    }

    std::error_code ec;
    fs::create_directories(outPath.parent_path(), ec);
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "Nie mozna utworzyc pliku podczas rozpakowywania";
        return false;
    }

    std::vector<std::uint8_t> inBuf(kIoBufSize);
    if (e.method == 0 || (e.compSize == 0 && e.uncompSize == 0)) {
        std::uint64_t rem = e.compSize;
        while (rem > 0) {
            if (isCancelled(cancel)) return false;
            const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(rem, inBuf.size()));
            if (!in.read(reinterpret_cast<char*>(inBuf.data()), static_cast<std::streamsize>(chunk))) {
                err = "Nieoczekiwany koniec pliku ZIP";
                return false;
            }
            totalUnpacked += chunk;
            if (totalUnpacked > kMaxTotalUnpacked) {
                err = "Rozpakowane archiwum przekracza limit 512 MB";
                return false;
            }
            out.write(reinterpret_cast<const char*>(inBuf.data()), static_cast<std::streamsize>(chunk));
            if (!out) {
                err = "Blad zapisu pliku (brak miejsca na dysku?)";
                return false;
            }
            rem -= chunk;
        }
        return true;
    }

    // Method 8: raw Deflate
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        err = "Blad inicjalizacji zlib";
        return false;
    }
    std::vector<std::uint8_t> outBuf(kIoBufSize);
    std::uint64_t compRem = e.compSize;
    std::uint64_t fileWritten = 0;
    int zret = Z_OK;
    bool ok = true;

    while (zret != Z_STREAM_END) {
        if (isCancelled(cancel)) {
            ok = false;
            break;
        }
        if (zs.avail_in == 0) {
            if (compRem == 0) {
                err = "Urwany strumien Deflate w ZIP";
                ok = false;
                break;
            }
            const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(compRem, inBuf.size()));
            if (!in.read(reinterpret_cast<char*>(inBuf.data()), static_cast<std::streamsize>(chunk))) {
                err = "Nieoczekiwany koniec pliku ZIP";
                ok = false;
                break;
            }
            compRem -= chunk;
            zs.next_in = inBuf.data();
            zs.avail_in = static_cast<uInt>(chunk);
        }
        zs.next_out = outBuf.data();
        zs.avail_out = static_cast<uInt>(outBuf.size());
        zret = inflate(&zs, Z_NO_FLUSH);
        if (zret != Z_OK && zret != Z_STREAM_END) {
            err = "Blad dekompresji Deflate w archiwum ZIP";
            ok = false;
            break;
        }
        const std::size_t produced = outBuf.size() - static_cast<std::size_t>(zs.avail_out);
        if (produced > 0) {
            fileWritten += produced;
            totalUnpacked += produced;
            if (fileWritten > kMaxSingleFileBytes || totalUnpacked > kMaxTotalUnpacked) {
                err = "Rozpakowane archiwum przekracza limit rozmiaru";
                ok = false;
                break;
            }
            out.write(reinterpret_cast<const char*>(outBuf.data()), static_cast<std::streamsize>(produced));
            if (!out) {
                err = "Blad zapisu pliku (brak miejsca na dysku?)";
                ok = false;
                break;
            }
        }
    }
    inflateEnd(&zs);
    return ok;
}

} // namespace

bool isZipExtension(const fs::path& path)
{
    const auto u8 = path.extension().u8string();
    return lowerAscii(std::string(u8.begin(), u8.end())) == ".zip";
}

std::string sanitizeArchiveFolderName(const fs::path& zipPath)
{
    const auto u8 = zipPath.stem().u8string();
    std::string name(u8.begin(), u8.end());
    for (char& c : name) {
        if (static_cast<unsigned char>(c) < 0x20u || c == '<' || c == '>' || c == ':' ||
            c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            c = '_';
        }
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    if (name.empty() || name == "." || name == "..") name = "archive";
    return name;
}

void cleanupStagingDir(const fs::path& stagingDir) noexcept
{
    if (stagingDir.empty()) return;
    std::error_code ec;
    fs::remove_all(stagingDir, ec);
}

ZipExtractResult extractZipToStaging(const fs::path& zipPath,
                                     const fs::path& stagingDir,
                                     const std::atomic<bool>* cancel)
{
    ZipExtractResult res;
    res.stagingDir = stagingDir;

    std::ifstream in(zipPath, std::ios::binary | std::ios::ate);
    if (!in) {
        res.error = "Nie mozna otworzyc pliku ZIP";
        return res;
    }
    const std::streamoff fileSizeOff = in.tellg();
    if (fileSizeOff < 22) {
        res.error = "Plik jest za maly, aby byl archiwum ZIP";
        return res;
    }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(fileSizeOff);

    // Szukamy EOCD (End of Central Directory) od konca pliku (max 22 + 65535 bajtow).
    const std::size_t searchLen = static_cast<std::size_t>(std::min<std::uint64_t>(fileSize, 65557ull));
    std::vector<std::uint8_t> tail(searchLen);
    in.seekg(static_cast<std::streamoff>(fileSize - searchLen), std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(searchLen))) {
        res.error = "Blad odczytu pliku ZIP";
        return res;
    }

    std::size_t eocdPos = std::string::npos;
    for (std::size_t i = searchLen - 22; ; --i) {
        if (rd32(tail.data() + i) == kSigEocd) {
            const std::uint16_t commentLen = rd16(tail.data() + i + 20);
            if (i + 22 + commentLen == searchLen) {
                eocdPos = i;
                break;
            }
        }
        if (i == 0) break;
    }
    if (eocdPos == std::string::npos) {
        res.error = "Nieprawidlowe archiwum ZIP (brak EOCD)";
        return res;
    }

    const std::uint16_t entryCount = rd16(tail.data() + eocdPos + 10);
    const std::uint32_t cdSize     = rd32(tail.data() + eocdPos + 12);
    const std::uint32_t cdOffset   = rd32(tail.data() + eocdPos + 16);

    if (cdSize > kMaxCentralDirBytes ||
        static_cast<std::uint64_t>(cdOffset) + static_cast<std::uint64_t>(cdSize) > fileSize) {
        res.error = "Uszkodzony katalog centralny archiwum ZIP";
        return res;
    }

    std::vector<std::uint8_t> cd(cdSize);
    in.seekg(static_cast<std::streamoff>(cdOffset), std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cdSize))) {
        res.error = "Blad odczytu katalogu centralnego ZIP";
        return res;
    }

    std::vector<CenEntry> entries;
    entries.reserve(std::min<std::size_t>(entryCount, kMaxEntries));
    std::size_t p = 0;
    while (p + 46 <= cd.size() && entries.size() < kMaxEntries) {
        if (rd32(cd.data() + p) != kSigCen) break;
        const std::uint16_t flags  = rd16(cd.data() + p + 8);
        const std::uint16_t method = rd16(cd.data() + p + 10);
        const std::uint32_t compSz = rd32(cd.data() + p + 20);
        const std::uint32_t uncpSz = rd32(cd.data() + p + 24);
        const std::uint16_t fnLen  = rd16(cd.data() + p + 28);
        const std::uint16_t exLen  = rd16(cd.data() + p + 30);
        const std::uint16_t cmLen  = rd16(cd.data() + p + 32);
        const std::uint32_t locOff = rd32(cd.data() + p + 42);
        const std::size_t nextP = p + 46 + fnLen + exLen + cmLen;
        if (nextP > cd.size()) break;

        std::string_view nameView(reinterpret_cast<const char*>(cd.data() + p + 46), fnLen);
        std::vector<std::string> parts = sanitizeZipEntryParts(nameView);
        if (!parts.empty()) {
            CenEntry ce;
            ce.parts = std::move(parts);
            ce.flags = flags;
            ce.method = method;
            ce.compSize = compSz;
            ce.uncompSize = uncpSz;
            ce.localHeaderOffset = locOff;
            entries.push_back(std::move(ce));
        }
        p = nextP;
    }

    if (entries.empty()) {
        res.ok = true;
        res.musicFiles = 0;
        return res;
    }

    // Sprawdz czy wszystkie wpisy leza w jednym wspolnym katalogu glownym (wtedy splaszczamy).
    std::size_t stripPrefix = 0;
    if (entries.front().parts.size() >= 2) {
        const std::string& firstDir = entries.front().parts.front();
        bool allShare = true;
        for (const auto& ce : entries) {
            if (ce.parts.size() < 2 || ce.parts.front() != firstDir) {
                allShare = false;
                break;
            }
        }
        if (allShare) stripPrefix = 1;
    }

    // Szybki wstepny skan: jesli w calym ZIP-ie nie ma zadnego pliku muzycznego, nie wypakowujemy na dysk!
    std::size_t expectedMusic = 0;
    for (const auto& ce : entries) {
        const fs::path rel = joinParts(fs::path{}, ce.parts, stripPrefix);
        if (format::isSupportedExtension(rel)) ++expectedMusic;
    }
    if (expectedMusic == 0) {
        res.ok = true;
        res.musicFiles = 0;
        res.totalFiles = entries.size();
        return res;
    }

    cleanupStagingDir(stagingDir);
    std::error_code ec;
    fs::create_directories(stagingDir, ec);
    if (ec) {
        res.error = "Nie mozna utworzyc katalogu roboczego: " + ec.message();
        return res;
    }

    std::uint64_t totalUnpacked = 0;
    for (const auto& ce : entries) {
        if (isCancelled(cancel)) {
            res.cancelled = true;
            cleanupStagingDir(stagingDir);
            return res;
        }
        const fs::path outPath = joinParts(stagingDir, ce.parts, stripPrefix);
        std::string err;
        if (!unpackEntry(in, ce, outPath, totalUnpacked, cancel, err)) {
            if (isCancelled(cancel)) {
                res.cancelled = true;
            } else {
                res.error = err.empty() ? "Blad rozpakowywania ZIP" : err;
            }
            cleanupStagingDir(stagingDir);
            return res;
        }
        if (fs::exists(outPath, ec)) {
            ++res.totalFiles;
            if (format::isSupportedExtension(outPath)) ++res.musicFiles;
        }
    }

    if (res.musicFiles == 0) {
        cleanupStagingDir(stagingDir);
    }
    res.ok = true;
    return res;
}

bool installStagedZip(const fs::path& stagingDir, const fs::path& targetDir, std::string& error)
{
    std::error_code ec;
    if (!fs::is_directory(stagingDir, ec)) {
        error = "Brak rozpakowanych plikow do instalacji";
        return false;
    }
    fs::create_directories(targetDir.parent_path(), ec);
    if (ec) {
        error = "Nie mozna utworzyc katalogu kolekcji: " + ec.message();
        return false;
    }
    if (fs::exists(targetDir, ec)) {
        fs::remove_all(targetDir, ec);
        if (ec) {
            error = "Nie mozna zastapic istniejacego katalogu: " + ec.message();
            return false;
        }
    }
    fs::rename(stagingDir, targetDir, ec);
    if (!ec) return true;

    // Fallback miedzy roznymi systemami plikow (np. /data -> /storage/emulated/0).
    ec.clear();
    fs::create_directories(targetDir, ec);
    if (ec) {
        error = "Nie mozna utworzyc katalogu docelowego: " + ec.message();
        return false;
    }
    fs::copy(stagingDir, targetDir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "Blad kopiowania plikow do kolekcji: " + ec.message();
        return false;
    }
    cleanupStagingDir(stagingDir);
    return true;
}

} // namespace vgmplay::loader
