#include "UpdateCheck.h"

#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "version.lib")

namespace {

constexpr wchar_t kHost[] = L"github.com";
constexpr wchar_t kLatest[] = L"/ip7z/7zip/releases/latest";  // redirects to the page of the latest release
constexpr wchar_t kReleasePrefix[] = L"https://github.com/ip7z/7zip/releases/tag/";
constexpr int kTimeoutMs = 5000;
constexpr DWORD kDay = 24 * 60 * 60;

struct InternetHandle {
    HINTERNET h = nullptr;
    explicit InternetHandle(HINTERNET handle) : h(handle) {}
    ~InternetHandle() {
        if (h) {
            WinHttpCloseHandle(h);
        }
    }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
};

// Debug builds only: values that replace the real ones, to test the messages.
bool TestValue([[maybe_unused]] const wchar_t* name, [[maybe_unused]] std::wstring* value) {
#ifdef _DEBUG
    wchar_t buf[64]{};
    if (GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)))) {
        *value = buf;
        return true;
    }
#endif
    return false;
}

// Digits only, at most 4 of them. Moves *pos after the number.
bool ReadNumber(const std::wstring& s, size_t* pos, DWORD* value) {
    const size_t start = *pos;
    *value = 0;
    while (*pos < s.size() && s[*pos] >= L'0' && s[*pos] <= L'9') {
        if (*pos - start == 4) {
            return false;
        }
        *value = *value * 10 + static_cast<DWORD>(s[(*pos)++] - L'0');
    }
    return *pos > start;
}

// "26.06" and nothing else.
DWORD ParseVersion(const std::wstring& s) {
    size_t pos = 0;
    DWORD major = 0;
    DWORD minor = 0;
    if (!ReadNumber(s, &pos, &major) || pos >= s.size() || s[pos++] != L'.' || !ReadNumber(s, &pos, &minor) ||
        pos != s.size()) {
        return 0;
    }
    return PackVersion(major, minor);
}

}  // namespace

std::wstring VersionText(DWORD version) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"%u.%02u", static_cast<unsigned>(HIWORD(version)), static_cast<unsigned>(LOWORD(version)));
    return buf;
}

DWORD InstalledVersion(const std::wstring& file) {
    std::wstring test;
    if (TestValue(L"NE_TEST_7ZIP_VERSION", &test)) {
        return ParseVersion(test);
    }
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!size) {
        return 0;
    }
    std::vector<BYTE> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || length < sizeof(*info)) {
        return 0;
    }
    return info->dwFileVersionMS;  // same layout as PackVersion
}

DWORD LatestSevenZip() {
    std::wstring test;
    if (TestValue(L"NE_TEST_OFFLINE", &test)) {
        return 0;
    }
    // Generic client name: the server learns nothing about this application or its user.
    const InternetHandle session(WinHttpOpen(L"WinHTTP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                             WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h || !WinHttpSetTimeouts(session.h, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs)) {
        return 0;
    }
    const InternetHandle connection(WinHttpConnect(session.h, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection.h) {
        return 0;
    }
    const InternetHandle request(WinHttpOpenRequest(connection.h, L"HEAD", kLatest, nullptr, WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.h) {
        return 0;
    }
    // The redirect is the answer: it is read, never followed.
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) {
        return 0;
    }
    wchar_t location[512]{};
    DWORD size = sizeof(location) - sizeof(wchar_t);
    if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return 0;
    }
    return ParseReleaseTag(location);
}

DWORD ParseReleaseTag(const std::wstring& location) {
    const size_t prefix = std::size(kReleasePrefix) - 1;
    return location.compare(0, prefix, kReleasePrefix) == 0 ? ParseVersion(location.substr(prefix)) : 0;
}

bool IsCheckDue(DWORD now, DWORD lastSuccess, DWORD lastAttempt) {
    // A date in the future means that the clock was set back: it does not count.
    const auto within = [now](DWORD then, DWORD delay) { return then <= now && now - then < delay; };
    return !within(lastAttempt, kDay) && !within(lastSuccess, 7 * kDay);
}
