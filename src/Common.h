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
#include <memory>
#include <string>
#include <vector>

#include "resource.h"

inline int DpiScale(HWND hwnd, int value) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 0;
    if (dpi == 0) {
        dpi = 96;
    }
    return MulDiv(value, static_cast<int>(dpi), 96);
}

// Petit pointeur intelligent COM (évite les fuites sur les chemins d'erreur).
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

// "\\serveur\partage" (avec ou sans barre finale) est une racine UNC.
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

// Vrai si "child" est égal à "parent" ou se trouve à l'intérieur.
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

// Valide un nom de fichier saisi par l'utilisateur (pas de séparateur => pas de déplacement caché).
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
    return name.back() != L' ' && name.back() != L'.';
}

inline std::wstring FormatSize(std::uint64_t bytes) {
    wchar_t buf[64];
    if (bytes < 1024) {
        swprintf_s(buf, L"%llu o", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ull * 1024) {
        swprintf_s(buf, L"%.1f Ko", bytes / 1024.0);
    } else if (bytes < 1024ull * 1024 * 1024) {
        swprintf_s(buf, L"%.1f Mo", bytes / (1024.0 * 1024.0));
    } else {
        swprintf_s(buf, L"%.2f Go", bytes / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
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
    int iconIndex = 0;
    std::wstring typeName;
    std::wstring location;
    // Taille d'un dossier calculée à la demande : 0 inconnue, 1 en cours, 2 connue, 3 partielle (accès refusé).
    int dirSizeState = 0;
};
