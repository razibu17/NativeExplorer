#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

#include "Lang.h"
#include "resource.h"

inline int DpiScale(HWND hwnd, int value) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 0;
    if (dpi == 0) {
        dpi = 96;
    }
    return MulDiv(value, static_cast<int>(dpi), 96);
}

// The program icon at the size Windows uses on a screen of this dpi (0: the main screen): big (Alt+Tab, taskbar)
// or small (title bar). To be destroyed by the caller, except for window classes, which keep theirs.
inline HICON LoadAppIcon(HINSTANCE instance, bool smallIcon, UINT dpi = 0) {
    const int which = smallIcon ? SM_CXSMICON : SM_CXICON;
    const int side = dpi ? GetSystemMetricsForDpi(which, dpi) : GetSystemMetrics(which);
    // The icon holds an image drawn for each usual size; LoadImageW takes the closest one.
    HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, side, side, 0));
    return icon ? icon : LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
}

// Line height of a font, in pixels of the window's monitor.
inline int FontLineHeight(HWND hwnd, HFONT font) {
    HDC hdc = GetDC(hwnd);
    HGDIOBJ old = font ? SelectObject(hdc, font) : nullptr;
    TEXTMETRICW tm{};
    GetTextMetricsW(hdc, &tm);
    if (old) {
        SelectObject(hdc, old);
    }
    ReleaseDC(hwnd, hdc);
    return tm.tmHeight;
}

// Small COM smart pointer (avoids leaks on error paths).
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != &o) {
            Reset();
            p_ = o.p_;
            o.p_ = nullptr;
        }
        return *this;
    }
    void Reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }
    T* Get() const { return p_; }
    T** Put() {
        Reset();
        return &p_;
    }
    void** PutVoid() { return reinterpret_cast<void**>(Put()); }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T* Detach() {
        T* p = p_;
        p_ = nullptr;
        return p;
    }

private:
    T* p_ = nullptr;
};

// "\\server\share" (with or without a trailing backslash) is a UNC root.
inline bool IsUncRoot(const std::wstring& path) {
    if (path.size() < 5 || path[0] != L'\\' || path[1] != L'\\' || path[2] == L'?' || path[2] == L'.') {
        return false;
    }
    std::wstring p = path;
    while (!p.empty() && p.back() == L'\\') {
        p.pop_back();
    }
    const size_t serverEnd = p.find(L'\\', 2);
    if (serverEnd == std::wstring::npos || serverEnd == 2) {
        return false;
    }
    return p.find(L'\\', serverEnd + 1) == std::wstring::npos && serverEnd + 1 < p.size();
}

inline std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L'\\' + name;
}

inline std::wstring ParentPath(const std::wstring& path) {
    if (path.size() >= 2 && path[1] == L':' && path.size() <= 3) {
        return {};
    }
    if (IsUncRoot(path)) {
        return {};
    }
    std::wstring p = path;
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) {
        p.pop_back();
    }
    const size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    if (slash == 2 && p[1] == L':') {
        return p.substr(0, 3);
    }
    return p.substr(0, slash);
}

inline std::wstring NormalizePath(const std::wstring& path) {
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buf)), buf, nullptr);
    if (n == 0 || n >= std::size(buf)) {
        return path;
    }
    std::wstring out = buf;
    if (out.size() == 2 && out[1] == L':') {
        out += L'\\';
    }
    return out;
}

inline std::wstring StripTrailingSlash(const std::wstring& path) {
    std::wstring p = path;
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) {
        p.pop_back();
    }
    return p;
}

inline bool EqualsPath(const std::wstring& a, const std::wstring& b) {
    const std::wstring x = StripTrailingSlash(a);
    const std::wstring y = StripTrailingSlash(b);
    return CompareStringOrdinal(x.c_str(), -1, y.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// True if "child" equals "parent" or is inside it.
inline bool IsSameOrInside(const std::wstring& parent, const std::wstring& child) {
    const std::wstring p = StripTrailingSlash(parent);
    const std::wstring c = StripTrailingSlash(child);
    if (c.size() < p.size()) {
        return false;
    }
    if (CompareStringOrdinal(c.c_str(), static_cast<int>(p.size()), p.c_str(), static_cast<int>(p.size()), TRUE) !=
        CSTR_EQUAL) {
        return false;
    }
    return c.size() == p.size() || c[p.size()] == L'\\' || p.back() == L'\\';
}

inline std::wstring FileNameOf(const std::wstring& path) {
    const std::wstring p = StripTrailingSlash(path);
    const size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash + 1 >= p.size()) {
        return p;
    }
    return p.substr(slash + 1);
}

// Validates a file name typed by the user (no separator => no hidden move).
inline bool IsValidFileName(const std::wstring& name) {
    if (name.empty() || name.size() > 255 || name == L"." || name == L"..") {
        return false;
    }
    if (name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        return false;
    }
    for (wchar_t c : name) {
        if (c < 32) {
            return false;
        }
    }
    if (name.back() == L' ' || name.back() == L'.') {
        return false;
    }
    // Reserved device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9, also with an extension such as
    // "NUL.txt"): Windows maps them to devices instead of files, so Explorer refuses them too.
    std::wstring stem = name.substr(0, name.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') {
        stem.pop_back();
    }
    for (auto& c : stem) {
        c = static_cast<wchar_t>(std::towupper(c));
    }
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" || stem == L"CONIN$" ||
        stem == L"CONOUT$") {
        return false;
    }
    if (stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0) &&
        ((stem[3] >= L'1' && stem[3] <= L'9') || stem[3] == L'\u00B9' || stem[3] == L'\u00B2' || stem[3] == L'\u00B3')) {
        return false;
    }
    return true;
}

inline std::wstring FormatSize(std::uint64_t bytes) {
    std::wstring s;
    if (bytes < 1024) {
        s = Fmt(S::SizeBytesFmt, static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ull * 1024) {
        s = Fmt(S::SizeKBFmt, bytes / 1024.0);
    } else if (bytes < 1024ull * 1024 * 1024) {
        s = Fmt(S::SizeMBFmt, bytes / (1024.0 * 1024.0));
    } else {
        s = Fmt(S::SizeGBFmt, bytes / (1024.0 * 1024.0 * 1024.0));
    }
    // Decimal separator of the GUI language, whatever the C runtime locale: "3.4 KB" / "3,4 Ko".
    if (CurrentLang() == Lang::Fr) {
        std::replace(s.begin(), s.end(), L'.', L',');
    } else {
        std::replace(s.begin(), s.end(), L',', L'.');
    }
    return s;
}

inline std::wstring FormatFileTime(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) {
        return {};
    }
    FILETIME local{};
    FileTimeToLocalFileTime(&ft, &local);
    SYSTEMTIME st{};
    FileTimeToSystemTime(&local, &st);
    wchar_t date[64];
    wchar_t time[64];
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time, 64);
    return std::wstring(date) + L"  " + time;
}

struct FileItem {
    std::wstring name;
    std::wstring path;
    bool isDir = false;
    DWORD attributes = 0;
    std::uint64_t size = 0;
    FILETIME modified{};
    FILETIME created{};
    std::string sortKey;   // see NameSortKey; empty = not computed yet
    bool ownIcon = false;  // iconIndex is the one of the file type: the file has its own (see IconLoader)
    int iconIndex = 0;
    std::wstring typeName;
    std::wstring location;
    // Folder size computed on demand: 0 unknown, 1 computing, 2 known, 3 partial (access denied).
    int dirSizeState = 0;
    // Pictures, videos and music, read on demand (see MediaInfo.h). 0 = unknown.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t durationMs = 0;
};
