#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <tuple>
#include <thread>
#include <functional>
#include "yutv_adblock.hpp"

#pragma comment(lib, "winhttp.lib")

namespace yutv {

static constexpr const char* kYuTvVersion      = "1.0.0";
static constexpr const char* kYuTvRepoUrl      = "https://github.com/Yuskay0/YuTV-GTA-VI";
static constexpr const char* kYuTvReleasesPage = "https://github.com/Yuskay0/YuTV-GTA-VI/releases/latest";

enum class UpdateCheckStatus {
    UpdateAvailable,
    UpToDate,
    Error
};

struct UpdateInfo {
    UpdateCheckStatus status = UpdateCheckStatus::Error;
    std::string version;
    std::string htmlUrl;
    bool manual = false;
};

// Read-only background GitHub Releases update checker (same safe design as VK-Music-GTA-VI).
// Never downloads or modifies binaries — only checks /releases/latest JSON and displays a
// dismissible notification banner with an "Open GitHub" link.
class UpdateChecker {
public:
    static bool ParseSemver(const std::string& raw, std::tuple<int, int, int>& out) {
        size_t i = 0;
        while (i < raw.size() && (raw[i] == ' ' || raw[i] == 'v' || raw[i] == 'V')) ++i;
        int maj = 0, min = 0, pat = 0;
        if (sscanf_s(raw.c_str() + i, "%d.%d.%d", &maj, &min, &pat) >= 1) {
            out = {maj, min, pat};
            return true;
        }
        return false;
    }

    static bool IsNewer(const std::string& remoteTag, const std::string& currentVer) {
        std::tuple<int, int, int> r{}, c{};
        if (!ParseSemver(remoteTag, r) || !ParseSemver(currentVer, c)) return false;
        return r > c;
    }

    static std::string ExtractJsonString(const std::string& json, const char* key) {
        std::string pat = std::string("\"") + key + "\"";
        size_t kpos = json.find(pat);
        if (kpos == std::string::npos) return "";
        size_t colon = json.find(':', kpos + pat.size());
        if (colon == std::string::npos) return "";
        size_t q1 = json.find('"', colon + 1);
        if (q1 == std::string::npos) return "";
        std::string res;
        for (size_t i = q1 + 1; i < json.size(); ++i) {
            if (json[i] == '\\' && i + 1 < json.size()) {
                res.push_back(json[++i]);
            } else if (json[i] == '"') {
                break;
            } else {
                res.push_back(json[i]);
            }
        }
        return res;
    }

    static bool IsTrustedGithubUrl(const std::string& url) {
        if (url.rfind("https://", 0) != 0 || url.size() > 1024) return false;
        std::string lower = url;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string host;
        return AdBlocker::ExtractHost(lower, host) && host == "github.com";
    }

    static UpdateInfo CheckLatestSync(bool manual) {
        UpdateInfo out{};
        out.manual = manual;
        out.status = UpdateCheckStatus::Error;

        HINTERNET hSession = WinHttpOpen(
            L"YuTV-GTA-VI/1.0.0",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
        if (!hSession) return out;

        WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 8000);
        HINTERNET hConn = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!hConn) { WinHttpCloseHandle(hSession); return out; }

        HINTERNET hReq = WinHttpOpenRequest(
            hConn, L"GET", L"/repos/Yuskay0/YuTV-GTA-VI/releases/latest",
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return out; }

        const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
        DWORD status = 0;
        std::string body;

        if (WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(wcslen(hdr)), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            DWORD sz = sizeof(status);
            if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX) &&
                status == 200) {
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && body.size() < 262144) {
                    size_t off = body.size();
                    DWORD chunk = avail > 32768 ? 32768 : avail;
                    body.resize(off + chunk);
                    DWORD read = 0;
                    if (!WinHttpReadData(hReq, body.data() + off, chunk, &read) || read == 0) {
                        body.resize(off);
                        break;
                    }
                    body.resize(off + read);
                }
            }
        }

        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);

        if (status == 404) {
            // Repo exists but no release published yet -> treat as up-to-date
            out.status = UpdateCheckStatus::UpToDate;
            out.version = std::string("v") + kYuTvVersion;
            out.htmlUrl = kYuTvRepoUrl;
            return out;
        }
        if (status != 200 || body.empty()) return out;

        std::string tag = ExtractJsonString(body, "tag_name");
        if (tag.empty()) return out;

        std::string htmlUrl = ExtractJsonString(body, "html_url");
        if (!IsTrustedGithubUrl(htmlUrl)) htmlUrl = kYuTvReleasesPage;

        out.version = tag;
        out.htmlUrl = htmlUrl;
        out.status  = IsNewer(tag, kYuTvVersion)
            ? UpdateCheckStatus::UpdateAvailable
            : UpdateCheckStatus::UpToDate;
        return out;
    }

    static void CheckAsync(bool manual, std::function<void(const UpdateInfo&)> onResult) {
        std::thread([manual, cb = std::move(onResult)]() {
            UpdateInfo info = CheckLatestSync(manual);
            if (!cb) return;
            if (manual || info.status == UpdateCheckStatus::UpdateAvailable) {
                cb(info);
            }
        }).detach();
    }
};

} // namespace yutv
