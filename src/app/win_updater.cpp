#include "win_updater.h"

#if defined(_WIN32)

#include "vgmplay/version.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

namespace vgmplay::app {
namespace {

struct WinUpdaterState {
    std::mutex mtx;
    std::atomic<bool> busy{false};
    std::atomic<bool> wantsQuit{false};
    std::string status;

    void setStatus(std::string s)
    {
        std::lock_guard<std::mutex> lk(mtx);
        status = std::move(s);
    }
    std::string getStatus()
    {
        std::lock_guard<std::mutex> lk(mtx);
        return status;
    }
};

WinUpdaterState& state() noexcept
{
    static WinUpdaterState s;
    return s;
}

std::wstring utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool parseSemver(const std::string& tag, int& maj, int& min, int& pat)
{
    const char* p = tag.c_str();
    if (*p == 'v' || *p == 'V') ++p;
    maj = min = pat = 0;
    return std::sscanf(p, "%d.%d.%d", &maj, &min, &pat) == 3;
}

// Prosty parser pol JSON z odpowiedzi GitHub Releases API (bez dodatkowych zaleznosci linkowania).
std::string extractJsonString(const std::string& json, const std::string& key, std::size_t from = 0)
{
    const std::string pat = "\"" + key + "\"";
    std::size_t pos = json.find(pat, from);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            if (json[pos] == 'n') out += '\n';
            else out += json[pos];
        } else {
            out += json[pos];
        }
        ++pos;
    }
    return out;
}

bool findWin64ZipAsset(const std::string& json, std::string& outUrl, std::uint64_t& outSize)
{
    std::size_t pos = json.find("\"assets\"");
    if (pos == std::string::npos) return false;
    while (true) {
        const std::size_t namePos = json.find("\"name\"", pos);
        if (namePos == std::string::npos) return false;
        const std::string name = extractJsonString(json, "name", namePos);
        pos = namePos + 6;
        if (name.size() >= 10 && name.compare(name.size() - 10, 10, "-win64.zip") == 0) {
            outUrl = extractJsonString(json, "browser_download_url", namePos);
            outSize = 0;
            const std::size_t szPos = json.find("\"size\"", namePos);
            if (szPos != std::string::npos && szPos < namePos + 1024) {
                const std::size_t colon = json.find(':', szPos + 6);
                if (colon != std::string::npos) {
                    outSize = std::strtoull(json.c_str() + colon + 1, nullptr, 10);
                }
            }
            return !outUrl.empty();
        }
    }
}

bool httpGetToString(const std::wstring& url, std::string& body, DWORD& httpStatus)
{
    httpStatus = 0;
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;

    HINTERNET hSession = WinHttpOpen(L"ChipJuke-Windows/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    HINTERNET hReq = hConn ? WinHttpOpenRequest(hConn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                           : nullptr;
    bool ok = false;
    if (hReq) {
        const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
        if (WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            DWORD sz = sizeof httpStatus;
            WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &httpStatus, &sz, WINHTTP_NO_HEADER_INDEX);
            if (httpStatus == 200) {
                char buf[16384];
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    DWORD toRead = (std::min<DWORD>)(avail, sizeof buf);
                    DWORD read = 0;
                    if (!WinHttpReadData(hReq, buf, toRead, &read) || read == 0) break;
                    body.append(buf, read);
                }
                ok = true;
            }
        }
        WinHttpCloseHandle(hReq);
    }
    if (hConn) WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return ok;
}

bool httpDownloadFile(const std::wstring& url, const std::filesystem::path& dst,
                      std::uint64_t expectedBytes, const std::string& tag, DWORD& httpStatus)
{
    httpStatus = 0;
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;

    HINTERNET hSession = WinHttpOpen(L"ChipJuke-Windows/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    HINTERNET hReq = hConn ? WinHttpOpenRequest(hConn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                           : nullptr;
    bool ok = false;
    if (hReq && WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD sz = sizeof httpStatus;
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &httpStatus, &sz, WINHTTP_NO_HEADER_INDEX);
        if (httpStatus == 200) {
            std::ofstream out(dst, std::ios::binary | std::ios::trunc);
            if (out) {
                char buf[32768];
                std::uint64_t done = 0;
                int lastPct = -1;
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    DWORD toRead = (std::min<DWORD>)(avail, sizeof buf);
                    DWORD read = 0;
                    if (!WinHttpReadData(hReq, buf, toRead, &read) || read == 0) break;
                    out.write(buf, static_cast<std::streamsize>(read));
                    done += read;
                    if (expectedBytes > 0) {
                        const int pct = static_cast<int>((done * 100ull) / expectedBytes);
                        if (pct != lastPct) {
                            lastPct = pct;
                            char msg[128];
                            std::snprintf(msg, sizeof msg, "Pobieranie %s: %d%% (%.1f / %.1f MB)",
                                          tag.c_str(), pct, done / 1048576.0, expectedBytes / 1048576.0);
                            state().setStatus(msg);
                        }
                    }
                }
                out.flush();
                ok = out.good() && done > 0;
            }
        }
    }
    if (hReq) WinHttpCloseHandle(hReq);
    if (hConn) WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return ok;
}

void runUpdateThread()
{
    state().setStatus("Sprawdzanie aktualizacji na GitHub...");
    std::string json;
    DWORD code = 0;
    if (!httpGetToString(L"https://api.github.com/repos/C4rl0s79/ChipJuke/releases/latest", json, code)) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "Blad polaczenia z GitHub (HTTP %lu)", static_cast<unsigned long>(code));
        state().setStatus(buf);
        state().busy.store(false, std::memory_order_release);
        return;
    }

    const std::string tag = extractJsonString(json, "tag_name");
    int rMaj = 0, rMin = 0, rPat = 0;
    if (!parseSemver(tag, rMaj, rMin, rPat)) {
        state().setStatus("Nie udalo sie odczytac wersji z GitHub");
        state().busy.store(false, std::memory_order_release);
        return;
    }

    const int curMaj = vgmplay::kVersionMajor;
    const int curMin = vgmplay::kVersionMinor;
    const int curPat = vgmplay::kVersionPatch;
    const bool newer = (rMaj > curMaj) ||
                       (rMaj == curMaj && rMin > curMin) ||
                       (rMaj == curMaj && rMin == curMin && rPat > curPat);
    if (!newer) {
        state().setStatus(std::string("Masz najnowsza wersje (v") + vgmplay::kVersionFull + ")");
        state().busy.store(false, std::memory_order_release);
        return;
    }

    std::string dlUrl;
    std::uint64_t expectedBytes = 0;
    if (!findWin64ZipAsset(json, dlUrl, expectedBytes)) {
        state().setStatus("Brak paczki win64.zip w wydaniu " + tag);
        state().busy.store(false, std::memory_order_release);
        return;
    }

    std::error_code ec;
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path(ec);
    const std::filesystem::path zipPath = tmpDir / "chipjuke_update.zip";
    const std::filesystem::path stageDir = tmpDir / "chipjuke_update_stage";
    const std::filesystem::path ps1Path = tmpDir / "chipjuke_apply_update.ps1";

    state().setStatus("Pobieranie " + tag + "...");
    if (!httpDownloadFile(utf8ToWide(dlUrl), zipPath, expectedBytes, tag, code)) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "Blad pobierania ZIP (HTTP %lu)", static_cast<unsigned long>(code));
        state().setStatus(buf);
        state().busy.store(false, std::memory_order_release);
        return;
    }

    wchar_t exeBuf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    const std::filesystem::path exePath(exeBuf);
    const std::filesystem::path appDir = exePath.parent_path();
    const DWORD pid = GetCurrentProcessId();

    {
        std::ofstream ps(ps1Path, std::ios::binary | std::ios::trunc);
        if (!ps) {
            state().setStatus("Blad tworzenia skryptu aktualizacji");
            state().busy.store(false, std::memory_order_release);
            return;
        }
        auto u8 = [](const std::filesystem::path& p) {
            const auto s = p.u8string();
            return std::string(s.begin(), s.end());
        };
        ps << "$ErrorActionPreference = 'Stop'\n"
           << "try { Wait-Process -Id " << pid << " -Timeout 15 -ErrorAction SilentlyContinue } catch {}\n"
           << "Start-Sleep -Milliseconds 400\n"
           << "$zip = '" << u8(zipPath) << "'\n"
           << "$stage = '" << u8(stageDir) << "'\n"
           << "$dest = '" << u8(appDir) << "'\n"
           << "if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }\n"
           << "Expand-Archive -Path $zip -DestinationPath $stage -Force\n"
           << "$src = $stage\n"
           << "$kids = Get-ChildItem -LiteralPath $stage\n"
           << "if ($kids.Count -eq 1 -and $kids[0].PSIsContainer) { $src = $kids[0].FullName }\n"
           << "Copy-Item -Path (Join-Path $src '*') -Destination $dest -Recurse -Force\n"
           << "Start-Process -FilePath '" << u8(exePath) << "' -WorkingDirectory $dest\n"
           << "Remove-Item -Force -ErrorAction SilentlyContinue $zip\n"
           << "Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $stage\n";
    }

    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                       ps1Path.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        state().setStatus("Nie udalo sie uruchomic aktualizacji");
        state().busy.store(false, std::memory_order_release);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    state().setStatus("Instalowanie " + tag + " — restart aplikacji...");
    state().wantsQuit.store(true, std::memory_order_release);
    state().busy.store(false, std::memory_order_release);
}

} // namespace

void startWindowsUpdateCheck()
{
    bool expected = false;
    if (!state().busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
    std::thread(runUpdateThread).detach();
}

bool isWindowsUpdateBusy()
{
    return state().busy.load(std::memory_order_acquire);
}

std::string windowsUpdateStatus()
{
    return state().getStatus();
}

bool windowsUpdateWantsQuit()
{
    return state().wantsQuit.load(std::memory_order_acquire);
}

} // namespace vgmplay::app

#else

namespace vgmplay::app {
void startWindowsUpdateCheck() {}
bool isWindowsUpdateBusy() { return false; }
std::string windowsUpdateStatus() { return {}; }
bool windowsUpdateWantsQuit() { return false; }
} // namespace vgmplay::app

#endif
