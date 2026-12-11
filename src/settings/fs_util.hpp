// vgmplay - WEWNETRZNY naglowek pomocniczy modulow settings/playlist/library (nie jest kontraktem).
// Konwersje UTF-8 <-> UTF-16, ograniczony odczyt pliku oraz zapis atomowy (plik tymczasowy w tym
// samym katalogu + ReplaceFileW / MoveFileExW). Blokujace - tylko z watku workera.
// Trzeci modul (playlist, library) dolacza ten plik przez PRIVATE include_directories
// (../settings); to jedyne miejsce ze wspolnym kodem plikowym, zeby nie dublowac WinAPI.
#pragma once

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cwctype>
#include <cstdint>
#include <filesystem>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "vgmplay/core.hpp"

namespace vgmplay::fsutil {

#if defined(_WIN32)

// ---- kodowanie ----

// strict: niepoprawny UTF-8 -> nullopt; !strict: znaki zastepcze U+FFFD.
[[nodiscard]] inline std::optional<std::wstring> utf8ToWide(std::string_view s, bool strict = true)
{
    if (s.empty()) return std::wstring();
    if (s.size() > 0x7FFFFFFFu) return std::nullopt;
    const DWORD flags = strict ? MB_ERR_INVALID_CHARS : 0;
    const int n = ::MultiByteToWideChar(CP_UTF8, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    if (::MultiByteToWideChar(CP_UTF8, flags, s.data(), static_cast<int>(s.size()), w.data(), n) != n)
        return std::nullopt;
    return w;
}

[[nodiscard]] inline std::optional<std::wstring> acpToWide(std::string_view s)
{
    if (s.empty()) return std::wstring();
    if (s.size() > 0x7FFFFFFFu) return std::nullopt;
    const int n = ::MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    if (::MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), n) != n)
        return std::nullopt;
    return w;
}

// Niesparowane surogaty -> U+FFFD (bez WC_ERR_INVALID_CHARS), zawsze zwraca napis.
[[nodiscard]] inline std::string wideToUtf8(std::wstring_view w)
{
    if (w.empty() || w.size() > 0x7FFFFFFFu) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Strona kodowa systemu; znaki bez odpowiednika -> '?'.
[[nodiscard]] inline std::string wideToAcp(std::wstring_view w)
{
    if (w.empty() || w.size() > 0x7FFFFFFFu) return {};
    const int n = ::WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Sciezka -> UTF-8 z '/' jako separatorem (format JSON/M3U).
[[nodiscard]] inline std::string pathToUtf8(const std::filesystem::path& p)
{
    return wideToUtf8(p.generic_wstring());
}

[[nodiscard]] inline std::filesystem::path pathFromUtf8(std::string_view s)
{
    auto w = utf8ToWide(s, false);
    return w ? std::filesystem::path(*w) : std::filesystem::path();
}

// Klucz do map: lancuch zamieniony na wielkie litery (tablica systemu, jak w CompareStringOrdinal).
[[nodiscard]] inline std::wstring foldPathKey(std::wstring s)
{
    if (!s.empty()) ::CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

// Porownanie bez rozrozniania wielkosci liter (Unicode, wg tabel systemu).
[[nodiscard]] inline bool equalsIgnoreCase(std::wstring_view a, std::wstring_view b)
{
    if (a.size() != b.size()) return false;
    if (a.empty()) return true;
    return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

// ---- rozwiazywanie dowiazan ----

// Rozwiazuje istniejaca sciezke przez uchwyt (GetFinalPathNameByHandleW). false + err przy bledzie.
[[nodiscard]] inline bool finalPathOf(const std::filesystem::path& cur, std::filesystem::path& out, DWORD& err)
{
    HANDLE h = ::CreateFileW(cur.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = ::GetLastError(); return false; }
    std::wstring buf(1024, L'\0');
    DWORD n = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), VOLUME_NAME_DOS);
    if (n >= buf.size()) {
        buf.resize(static_cast<std::size_t>(n) + 1);
        n = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), VOLUME_NAME_DOS);
    }
    err = n == 0 ? ::GetLastError() : 0;
    ::CloseHandle(h);
    if (n == 0 || n >= buf.size()) return false;
    buf.resize(n);
    // "\\?\UNC\srv\sh" -> "\\srv\sh";  "\\?\C:\x" -> "C:\x"
    if (buf.rfind(LR"(\\?\UNC\)", 0) == 0) buf = L"\\\\" + buf.substr(8);
    else if (buf.rfind(LR"(\\?\)", 0) == 0) buf = buf.substr(4);
    out = std::filesystem::path(buf);
    return true;
}

// true, gdy ktorys istniejacy skladnik sciezki jest dowiazaniem symbolicznym / junction.
[[nodiscard]] inline bool hasLinkComponent(std::filesystem::path cur)
{
    while (!cur.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (::GetFileAttributesExW(cur.c_str(), GetFileExInfoStandard, &d) && (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return true;
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return false;
}

// "Slabo kanoniczna" sciezka: najglebszy ISTNIEJACY przodek jest rozwiazywany przez system
// (junctions/symlinki -> rzeczywisty cel), reszta (nieistniejaca) jest doklejana leksykalnie.
// `p` musi byc bezwzgledna i znormalizowana leksykalnie.
// Zamiennik std::filesystem::weakly_canonical, ktore w MSVC STL zawodzi ("Incorrect function")
// m.in. na dyskach `subst`. Obejscie: dysk subst jest tlumaczony na sciezke docelowa
// (QueryDosDeviceW) i rozwiazywany ponownie. Gdy to sie nie uda, a w sciezce sa dowiazania,
// zwracamy false (nie mozna zweryfikowac => odrzucamy); bez dowiazan wynik leksykalny jest poprawny.
[[nodiscard]] inline bool weaklyResolve(const std::filesystem::path& p, std::filesystem::path& out)
{
    std::filesystem::path cur = p;
    std::vector<std::filesystem::path> tail;
    while (::GetFileAttributesW(cur.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur || parent.empty()) { out = p; return true; }   // korzen nie istnieje (np. brak dysku)
        tail.push_back(cur.filename());
        cur = parent;
    }
    std::filesystem::path resolved;
    DWORD err = 0;
    bool ok = finalPathOf(cur, resolved, err);
    if (!ok && (err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED)) {
        const std::wstring& n = cur.native();
        if (n.size() >= 3 && n[1] == L':' && n[2] == L'\\') {
            wchar_t target[1024] = {};
            const wchar_t drive[3] = {n[0], L':', L'\0'};
            if (::QueryDosDeviceW(drive, target, 1024) != 0) {
                std::wstring t = target;   // dla subst: "\??\D:\katalog"
                if (t.rfind(LR"(\??\)", 0) == 0 && t.size() >= 6 && t[5] == L':') {
                    t = t.substr(4);
                    while (t.size() > 3 && t.back() == L'\\') t.pop_back();
                    ok = finalPathOf(std::filesystem::path(t + n.substr(2)), resolved, err);
                }
            }
        }
    }
    if (!ok) {
        if (err != ERROR_INVALID_FUNCTION && err != ERROR_NOT_SUPPORTED) return false;
        if (hasLinkComponent(cur)) return false;
        out = p;
        return true;
    }
    for (auto it = tail.rbegin(); it != tail.rend(); ++it) resolved /= *it;
    out = resolved.lexically_normal();
    return true;
}

// ---- bledy WinAPI ----

[[nodiscard]] inline ErrorCode errorCodeFromWin(DWORD e) noexcept
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME: return ErrorCode::NotFound;
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
    case ERROR_SHARING_VIOLATION: return ErrorCode::AccessDenied;
    default: return ErrorCode::Io;
    }
}

[[nodiscard]] inline Error winError(const char* what, DWORD e)
{
    return makeError(errorCodeFromWin(e), std::string(what) + " (win32 error " + std::to_string(e) + ")");
}

// ---- odczyt ----

// Czyta caly zwykly plik; rozmiar sprawdzany na otwartym uchwycie przed alokacja.
[[nodiscard]] inline Result<std::string> readFileLimited(const std::filesystem::path& file, std::uint64_t maxBytes)
{
    HANDLE h = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return winError("cannot open file", ::GetLastError());
    struct Closer { HANDLE h; ~Closer() { ::CloseHandle(h); } } closer{h};
    if (::GetFileType(h) != FILE_TYPE_DISK) return makeError(ErrorCode::Io, "not a regular file");
    LARGE_INTEGER sz{};
    if (!::GetFileSizeEx(h, &sz)) return winError("cannot get file size", ::GetLastError());
    if (sz.QuadPart < 0 || static_cast<std::uint64_t>(sz.QuadPart) > maxBytes)
        return makeError(ErrorCode::TooLarge, "file exceeds size limit");
    std::string data;
    try {
        data.resize(static_cast<std::size_t>(sz.QuadPart));
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory reading file");
    }
    std::size_t got = 0;
    while (got < data.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min<std::size_t>)(data.size() - got, 1u << 24));
        DWORD n = 0;
        if (!::ReadFile(h, data.data() + got, chunk, &n, nullptr)) return winError("read failed", ::GetLastError());
        if (n == 0) break;   // plik skrocony w trakcie czytania
        got += n;
    }
    data.resize(got);
    return data;
}

// ---- losowosc ----

// 128 bitow z systemowego CSPRNG (BCryptGenRandom), jako 32 znaki hex (male litery).
[[nodiscard]] inline std::wstring randomHex32()
{
    unsigned char b[16] = {};
    if (::BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        // Awaria CSPRNG jest praktycznie niemozliwa; awaryjnie mieszamy czas i PID (CREATE_NEW i tak chroni).
        LARGE_INTEGER t{};
        ::QueryPerformanceCounter(&t);
        std::uint64_t x = static_cast<std::uint64_t>(t.QuadPart) ^ (static_cast<std::uint64_t>(::GetCurrentProcessId()) << 32);
        for (int i = 0; i < 16; ++i) {
            x = x * 6364136223846793005ull + 1442695040888963407ull;
            b[i] = static_cast<unsigned char>(x >> 56);
        }
    }
    static const wchar_t kHex[] = L"0123456789abcdef";
    std::wstring s;
    for (unsigned char c : b) {
        s.push_back(kHex[c >> 4]);
        s.push_back(kHex[c & 15]);
    }
    return s;
}

// ---- zapis atomowy ----

// Czy `suffix` (to, co zostaje po "<nazwa>.tmp") ma NASZ wzorzec: 32 znaki hex albo stary "<pid>_<n>".
[[nodiscard]] inline bool isOwnTempSuffix(std::wstring_view suffix)
{
    if (suffix.size() == 32)
        return std::all_of(suffix.begin(), suffix.end(), [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'); });
    const std::size_t us = suffix.find(L'_');
    if (us == std::wstring_view::npos || us == 0 || us + 1 >= suffix.size()) return false;
    return std::all_of(suffix.begin(), suffix.end(), [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'_'; }) &&
           suffix.find(L'_', us + 1) == std::wstring_view::npos;
}

// Usuwa osierocone pliki "<nazwa>.tmp<wzorzec>" starsze niz `minAgeSeconds` (pozostale po awarii w trakcie
// zapisu). Dotyka WYLACZNIE nazw o naszym wzorcu, tylko zwyklych plikow. Zwraca liczbe usunietych.
inline int cleanupOrphanTemps(const std::filesystem::path& file, std::uint64_t minAgeSeconds = 3600) noexcept
{
    int removed = 0;
    try {
        const std::filesystem::path dir = file.parent_path();
        const std::wstring prefix = file.filename().wstring() + L".tmp";
        WIN32_FIND_DATAW fd{};
        HANDLE h = ::FindFirstFileExW((dir / (prefix + L"*")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) return 0;
        FILETIME nowFt{};
        ::GetSystemTimeAsFileTime(&nowFt);
        const auto toU64 = [](const FILETIME& f) { return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring name = fd.cFileName;
            if (name.size() <= prefix.size() || !isOwnTempSuffix(std::wstring_view(name).substr(prefix.size()))) continue;
            const std::uint64_t now = toU64(nowFt), w = toU64(fd.ftLastWriteTime);
            if (now < w || (now - w) / 10000000ull < minAgeSeconds) continue;
            if (::DeleteFileW((dir / name).c_str())) ++removed;   // dowiazanie zostaje usuniete jako dowiazanie
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
    } catch (...) {
    }
    return removed;
}

// Zapisuje `data` do nowego pliku tymczasowego obok `file` ("<file>.tmp<128 bitow hex>"): CREATE_NEW,
// bez podazania za dowiazaniem (FILE_FLAG_OPEN_REPARSE_POINT), po otwarciu weryfikowany jako zwykly plik,
// FlushFileBuffers. Zwraca sciezke w `tmp`; przy bledzie plik tymczasowy jest usuwany.
[[nodiscard]] inline Result<void> writeTempBeside(const std::filesystem::path& file, std::string_view data, std::filesystem::path& tmp)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 4 && h == INVALID_HANDLE_VALUE; ++attempt) {
        tmp = file;
        tmp += L".tmp" + randomHex32();
        h = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE && ::GetLastError() != ERROR_FILE_EXISTS && ::GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    if (h == INVALID_HANDLE_VALUE) return winError("cannot create temporary file", ::GetLastError());
    DWORD werr = 0;
    {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!::GetFileInformationByHandle(h, &info)) werr = ::GetLastError();
        else if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || ::GetFileType(h) != FILE_TYPE_DISK)
            werr = ERROR_INVALID_NAME;
    }
    std::size_t put = 0;
    while (werr == 0 && put < data.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min<std::size_t>)(data.size() - put, 1u << 24));
        DWORD n = 0;
        if (!::WriteFile(h, data.data() + put, chunk, &n, nullptr)) { werr = ::GetLastError(); break; }
        put += n;
    }
    if (werr == 0 && !::FlushFileBuffers(h)) werr = ::GetLastError();
    ::CloseHandle(h);
    if (werr != 0) {
        ::DeleteFileW(tmp.c_str());
        return winError("write failed", werr);
    }
    return Result<void>{};
}

// Zapisuje `data` do `file` tak, by odczytujacy widzial stara albo nowa tresc (nigdy polowe):
// plik tymczasowy w TYM SAMYM katalogu (nazwa z 128 bitami losowosci, CREATE_NEW, bez podazania za
// dowiazaniem, po otwarciu weryfikowany jako zwykly plik) -> FlushFileBuffers -> ReplaceFileW (gdy cel
// istnieje) albo MoveFileExW. Tworzy brakujace katalogi. Przy bledzie usuwa plik tymczasowy.
// Na poczatku sprząta osierocone, stare pliki tymczasowe tego samego pliku.
[[nodiscard]] inline Result<void> atomicWriteFile(const std::filesystem::path& file, std::string_view data)
{
    std::error_code ec;
    const std::filesystem::path dir = file.parent_path();
    if (!dir.empty()) {
        std::filesystem::create_directories(dir, ec);
        if (ec) return makeError(ErrorCode::Io, "cannot create directory: " + ec.message());
    }
    cleanupOrphanTemps(file);

    std::filesystem::path tmp;
    {
        auto w = writeTempBeside(file, data, tmp);
        if (!w.ok()) return w;
    }

    DWORD err = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {   // antywirus / indeksator moga chwilowo trzymac plik
        const bool exists = ::GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES;
        BOOL ok = FALSE;
        if (exists) {
            ok = ::ReplaceFileW(file.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr);
        } else {
            ok = ::MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }
        if (ok) return Result<void>{};
        err = ::GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) break;
        ::Sleep(20u << attempt);
    }
    ::DeleteFileW(tmp.c_str());
    return winError("cannot replace target file", err);
}

// Tworzy NOWY plik z `data` pod nazwa `wanted`, a gdy zajeta: "<nazwa> (2)<rozszerzenie>", "(3)"... do `maxTries`.
// Nigdy nie nadpisuje istniejacego pliku (ani dowiazania): tresc trafia najpierw do pliku tymczasowego
// (patrz writeTempBeside), a potem MoveFileExW BEZ MOVEFILE_REPLACE_EXISTING; ERROR_FILE_EXISTS /
// ERROR_ALREADY_EXISTS => nastepna nazwa. Nazwa jest wybierana w chwili zapisu (brak wyscigu kontrola-zapis).
// Zwraca faktycznie utworzona sciezke. NIE tworzy katalogow (katalog docelowy musi istniec). Blokujace - tylko z watku workera.
[[nodiscard]] inline Result<std::filesystem::path> createFileExclusive(const std::filesystem::path& wanted, std::string_view data,
                                                                       int maxTries = 999)
{
    const std::filesystem::path dir = wanted.parent_path();
    cleanupOrphanTemps(wanted);
    std::filesystem::path tmp;
    {
        auto w = writeTempBeside(wanted, data, tmp);
        if (!w.ok()) return w.error();
    }
    // Propozycja moze byc juz ponumerowana ("Mix (2).m3u8" z zapowiedzi przegladarki): bierzemy czysty rdzen
    // i kontynuujemy numeracje, zamiast dopisywac drugi numer ("Mix (2) (2)").
    std::wstring stem = wanted.stem().wstring();
    const std::wstring ext = wanted.extension().wstring();
    int firstN = 1;
    {
        const std::size_t open = stem.rfind(L" (");
        if (open != std::wstring::npos && stem.size() > open + 3 && stem.back() == L')') {
            const std::wstring digits = stem.substr(open + 2, stem.size() - open - 3);
            if (digits.size() <= 3 && digits.find_first_not_of(L"0123456789") == std::wstring::npos && digits[0] != L'0') {
                const int v = std::stoi(digits);
                if (v >= 2) {
                    stem.resize(open);
                    firstN = v;
                }
            }
        }
    }
    DWORD err = ERROR_ALREADY_EXISTS;
    for (int n = firstN; n <= maxTries; ++n) {
        const std::filesystem::path cand = n == firstN ? wanted : dir / (stem + L" (" + std::to_wstring(n) + L")" + ext);
        for (int attempt = 0; attempt < 5; ++attempt) {   // antywirus / indeksator moga chwilowo trzymac plik
            if (::MoveFileExW(tmp.c_str(), cand.c_str(), MOVEFILE_WRITE_THROUGH)) return cand;
            err = ::GetLastError();
            if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) break;
            ::Sleep(20u << attempt);
        }
        if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS) break;   // inny blad: nie szukamy dalej
    }
    ::DeleteFileW(tmp.c_str());
    if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) return makeError(ErrorCode::Io, "no free file name");
    return winError("cannot create target file", err);
}

// Kopiuje uszkodzony plik obok oryginalu (file + suffix, np. ".bak"). Poprzednia kopia (takze
// dowiazanie podstawione w jej miejsce) jest NAJPIERW usuwana, potem CopyFileW(bFailIfExists=TRUE):
// kopia nigdy nie zapisuje przez dowiazanie. Oryginal zostaje nietkniety. true = kopia powstala.
inline bool preserveCorruptCopy(const std::filesystem::path& file, const wchar_t* suffix) noexcept
{
    std::filesystem::path dst = file;
    dst += suffix;
    const DWORD a = ::GetFileAttributesW(dst.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) {
        if (a & FILE_ATTRIBUTE_DIRECTORY) return false;   // nie ruszamy katalogow
        if (!::DeleteFileW(dst.c_str())) return false;
    }
    return ::CopyFileW(file.c_str(), dst.c_str(), TRUE) != 0;
}

#else // !_WIN32 (Android / POSIX)

[[nodiscard]] inline std::optional<std::wstring> utf8ToWide(std::string_view s, bool strict = true)
{
    std::wstring out;
    out.reserve(s.size());
    std::size_t i = 0;
    const auto cont = [&](std::size_t k) { return k < s.size() && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80; };
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0xFFFD;
        std::size_t len = 1;
        bool ok = false;
        if (c < 0x80) { cp = c; ok = true; }
        else if (c >= 0xC2 && c <= 0xDF && cont(i + 1)) {
            cp = ((c & 0x1Fu) << 6) | (s[i + 1] & 0x3Fu);
            len = 2; ok = true;
        } else if ((c & 0xF0) == 0xE0 && cont(i + 1) && cont(i + 2)) {
            const char32_t v = ((c & 0x0Fu) << 12) | ((s[i + 1] & 0x3Fu) << 6) | (s[i + 2] & 0x3Fu);
            if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) { cp = v; len = 3; ok = true; }
        } else if ((c & 0xF8) == 0xF0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) {
            const char32_t v = ((c & 0x07u) << 18) | ((s[i + 1] & 0x3Fu) << 12) | ((s[i + 2] & 0x3Fu) << 6) | (s[i + 3] & 0x3Fu);
            if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; len = 4; ok = true; }
        }
        if (!ok && strict) return std::nullopt;
        i += len;
        out.push_back(static_cast<wchar_t>(cp));
    }
    return out;
}

[[nodiscard]] inline std::optional<std::wstring> acpToWide(std::string_view s) { return utf8ToWide(s, false); }

[[nodiscard]] inline std::string wideToUtf8(std::wstring_view w)
{
    std::string out;
    out.reserve(w.size());
    for (wchar_t wc : w) {
        const std::uint32_t cp = static_cast<std::uint32_t>(wc);
        if (cp < 0x80) out.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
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
    return out;
}

[[nodiscard]] inline std::string wideToAcp(std::wstring_view w) { return wideToUtf8(w); }

[[nodiscard]] inline std::string pathToUtf8(const std::filesystem::path& p) { return p.generic_string(); }
[[nodiscard]] inline std::filesystem::path pathFromUtf8(std::string_view s) { return std::filesystem::path(s); }

[[nodiscard]] inline std::wstring foldPathKey(std::wstring s)
{
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towupper(c));
    return s;
}

[[nodiscard]] inline bool equalsIgnoreCase(std::wstring_view a, std::wstring_view b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    return true;
}

[[nodiscard]] inline bool weaklyResolve(const std::filesystem::path& p, std::filesystem::path& out)
{
    std::error_code ec;
    out = std::filesystem::weakly_canonical(p, ec);
    if (ec) out = p.lexically_normal();
    return true;
}

[[nodiscard]] inline Result<std::string> readFileLimited(const std::filesystem::path& file, std::uint64_t maxBytes)
{
    struct stat st{};
    if (::stat(file.c_str(), &st) != 0) {
        const int e = errno;
        return makeError(e == ENOENT ? ErrorCode::NotFound : (e == EACCES ? ErrorCode::AccessDenied : ErrorCode::Io),
                         std::string("cannot open file (errno ") + std::to_string(e) + ")");
    }
    if (!S_ISREG(st.st_mode)) return makeError(ErrorCode::Io, "not a regular file");
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > maxBytes)
        return makeError(ErrorCode::TooLarge, "file exceeds size limit");
    std::ifstream in(file, std::ios::binary);
    if (!in) return makeError(ErrorCode::Io, "cannot open file");
    std::string data;
    try {
        data.resize(static_cast<std::size_t>(st.st_size));
    } catch (const std::bad_alloc&) {
        return makeError(ErrorCode::OutOfMemory, "out of memory reading file");
    }
    if (!data.empty()) {
        in.read(data.data(), static_cast<std::streamsize>(data.size()));
        data.resize(static_cast<std::size_t>(in.gcount()));
    }
    return data;
}

[[nodiscard]] inline std::string randomHex32Utf8()
{
    std::random_device rd;
    static const char kHex[] = "0123456789abcdef";
    std::string s;
    s.reserve(32);
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t v = rd();
        for (int b = 0; b < 4; ++b) {
            const unsigned char c = static_cast<unsigned char>((v >> (b * 8)) & 0xFFu);
            s.push_back(kHex[c >> 4]);
            s.push_back(kHex[c & 15]);
        }
    }
    return s;
}

[[nodiscard]] inline std::wstring randomHex32()
{
    const std::string h = randomHex32Utf8();
    return std::wstring(h.begin(), h.end());
}

inline int cleanupOrphanTemps(const std::filesystem::path&, std::uint64_t = 3600) noexcept { return 0; }

[[nodiscard]] inline Result<void> atomicWriteFile(const std::filesystem::path& file, std::string_view data)
{
    std::error_code ec;
    const std::filesystem::path dir = file.parent_path();
    if (!dir.empty()) {
        std::filesystem::create_directories(dir, ec);
        if (ec) return makeError(ErrorCode::Io, "cannot create directory: " + ec.message());
    }
    std::filesystem::path tmp = file;
    tmp += ".tmp" + randomHex32Utf8();
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return makeError(ErrorCode::Io, "cannot create temporary file");
        if (!data.empty()) out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return makeError(ErrorCode::Io, "write failed");
        }
    }
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return makeError(ErrorCode::Io, "cannot replace target file");
    }
    return Result<void>{};
}

[[nodiscard]] inline Result<std::filesystem::path> createFileExclusive(const std::filesystem::path& wanted,
                                                                       std::string_view data, int maxTries = 999)
{
    const std::filesystem::path dir = wanted.parent_path();
    const std::string stem = wanted.stem().string();
    const std::string ext = wanted.extension().string();
    for (int n = 1; n <= maxTries; ++n) {
        const std::filesystem::path cand = n == 1 ? wanted : dir / (stem + " (" + std::to_string(n) + ")" + ext);
        const int fd = ::open(cand.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            return makeError(ErrorCode::Io, "cannot create target file");
        }
        std::size_t put = 0;
        bool ok = true;
        while (put < data.size()) {
            const ssize_t w = ::write(fd, data.data() + put, data.size() - put);
            if (w <= 0) { ok = false; break; }
            put += static_cast<std::size_t>(w);
        }
        ::close(fd);
        if (!ok) {
            std::error_code ec;
            std::filesystem::remove(cand, ec);
            return makeError(ErrorCode::Io, "write failed");
        }
        return cand;
    }
    return makeError(ErrorCode::Io, "no free file name");
}

inline bool preserveCorruptCopy(const std::filesystem::path& file, const wchar_t* suffix) noexcept
{
    try {
        std::filesystem::path dst = file;
        dst += wideToUtf8(suffix ? suffix : L".bak");
        std::error_code ec;
        std::filesystem::remove(dst, ec);
        return std::filesystem::copy_file(file, dst, std::filesystem::copy_options::overwrite_existing, ec);
    } catch (...) {
        return false;
    }
}

#endif // _WIN32

// ---- walidacja nazw i sciezek (wspolna dla M3U, JSON, skanu) ----

// Nazwa urzadzenia DOS (Win32 odczytuje ja tak takze z rozszerzeniem i koncowymi spacjami):
// CON PRN AUX NUL CONIN$ CONOUT$ oraz COM0-9 / LPT0-9 i COM/LPT z indeksem gornym (U+00B9, U+00B2, U+00B3).
// Czesc po pierwszej kropce i koncowe spacje przed nia sa ignorowane ("CON .txt", "nul.tar.gz").
[[nodiscard]] inline bool isReservedDeviceName(std::wstring comp)
{
    const std::size_t dot = comp.find(L'.');
    if (dot != std::wstring::npos) comp.resize(dot);
    while (!comp.empty() && comp.back() == L' ') comp.pop_back();
    std::wstring up;
    for (wchar_t ch : comp) up.push_back(static_cast<wchar_t>(std::towupper(ch)));
    if (up == L"CON" || up == L"PRN" || up == L"AUX" || up == L"NUL" || up == L"CONIN$" || up == L"CONOUT$") return true;
    if (up.size() != 4 || (up.compare(0, 3, L"COM") != 0 && up.compare(0, 3, L"LPT") != 0)) return false;
    const wchar_t d = up[3];
    return (d >= L'0' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3;
}

// Skladnik nazwy, ktorego Win32 nie traktuje dosłownie: nazwa urzadzenia albo koncowa kropka/spacja.
// "." i ".." nie sa tu oceniane (obsluguje je normalizacja).
[[nodiscard]] inline bool isUnsafeComponentName(const std::wstring& comp)
{
    if (comp.empty() || comp == L"." || comp == L"..") return false;
    return comp.back() == L'.' || comp.back() == L' ' || isReservedDeviceName(comp);
}

// Sciezka sieciowa/urzadzenia: zaczyna sie od dwoch separatorow (UNC, \\?\, \\.\).
[[nodiscard]] inline bool startsWithDoubleSeparator(std::wstring_view s)
{
    return s.size() >= 2 && (s[0] == L'\\' || s[0] == L'/') && (s[1] == L'\\' || s[1] == L'/');
}

// Sciezka zapisana w pliku JSON (UTF-8). Odrzuca: pusta/NUL, URL (schemat://), przestrzen urzadzen
// (\\?\, \\.\), potoki (\\host\pipe\...) oraz - gdy !allowNetwork - kazda sciezke UNC.
[[nodiscard]] inline bool isUnsafeStoredPath(const std::string& s, bool allowNetwork)
{
    if (s.empty() || s.find('\0') != std::string::npos) return true;
    std::string n = s;
    for (char& c : n)
        if (c == '/') c = '\\';
    if (n.size() >= 2 && n[0] == '\\' && n[1] == '\\') {
        if (n.size() >= 3 && (n[2] == '?' || n[2] == '.')) return true;   // przestrzen urzadzen
        if (!allowNetwork) return true;
        std::string low = n;
        for (char& c : low) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
        const std::size_t hostEnd = low.find('\\', 2);
        if (hostEnd != std::string::npos && (low.compare(hostEnd + 1, 5, "pipe\\") == 0 || low.substr(hostEnd + 1) == "pipe"))
            return true;
        return false;
    }
    if (std::isalpha(static_cast<unsigned char>(n[0]))) {
        std::size_t i = 1;
        while (i < n.size() && (std::isalnum(static_cast<unsigned char>(n[i])) || n[i] == '+' || n[i] == '-' || n[i] == '.')) ++i;
        if (i + 2 < n.size() && n[i] == ':' && n[i + 1] == '\\' && n[i + 2] == '\\') return true;   // "://" po normalizacji
    }
    return false;
}

// ---- teksty ----

// Tytul z zewnetrznego pliku: usuwa znaki sterujace (TAB -> spacja), C1, znaki kierunku/niewidoczne
// (U+200B-200F, U+202A-202E, U+2066-2069), niepoprawny UTF-8 -> U+FFFD; limit `maxBytes` na granicy znaku.
[[nodiscard]] inline std::string sanitizeTitle(std::string_view in, std::size_t maxBytes = 512)
{
    std::string out;
    std::size_t i = 0;
    const auto cont = [&](std::size_t k) { return k < in.size() && (static_cast<unsigned char>(in[k]) & 0xC0) == 0x80; };
    while (i < in.size()) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        char32_t cp = 0xFFFD;
        std::size_t len = 1;
        if (c < 0x80) cp = c;
        else if (c >= 0xC2 && c <= 0xDF && cont(i + 1)) {
            cp = ((c & 0x1Fu) << 6) | (in[i + 1] & 0x3Fu);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && cont(i + 1) && cont(i + 2)) {
            const char32_t v = ((c & 0x0Fu) << 12) | ((in[i + 1] & 0x3Fu) << 6) | (in[i + 2] & 0x3Fu);
            if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) { cp = v; len = 3; }
        } else if ((c & 0xF8) == 0xF0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) {
            const char32_t v = ((c & 0x07u) << 18) | ((in[i + 1] & 0x3Fu) << 12) | ((in[i + 2] & 0x3Fu) << 6) | (in[i + 3] & 0x3Fu);
            if (v >= 0x10000 && v <= 0x10FFFF) { cp = v; len = 4; }
        }
        i += len;
        if (cp == 0x09) cp = 0x20;
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F) || (cp >= 0x200B && cp <= 0x200F) ||
            (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069))
            continue;
        char buf[4];
        std::size_t n = 0;
        if (cp < 0x80) buf[n++] = static_cast<char>(cp);
        else if (cp < 0x800) { buf[n++] = static_cast<char>(0xC0 | (cp >> 6)); buf[n++] = static_cast<char>(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            buf[n++] = static_cast<char>(0xE0 | (cp >> 12));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            buf[n++] = static_cast<char>(0xF0 | (cp >> 18));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        }
        if (out.size() + n > maxBytes) break;
        out.append(buf, n);
    }
    return out;
}

inline constexpr std::uint64_t kMaxDurationMs = 24ull * 3600 * 1000;
[[nodiscard]] inline std::uint64_t clampDurationMs(std::uint64_t v) noexcept { return v > kMaxDurationMs ? kMaxDurationMs : v; }

} // namespace vgmplay::fsutil
