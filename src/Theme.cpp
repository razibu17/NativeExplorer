#include "Theme.h"

#include <utility>

namespace {

using SetPreferredAppModeFn = int(WINAPI*)(int);
using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);
using FlushMenuThemesFn = void(WINAPI*)();
using RefreshImmersiveColorPolicyStateFn = void(WINAPI*)();

SetPreferredAppModeFn g_setPreferredAppMode = nullptr;
AllowDarkModeForWindowFn g_allowDarkModeForWindow = nullptr;
FlushMenuThemesFn g_flushMenuThemes = nullptr;
RefreshImmersiveColorPolicyStateFn g_refreshPolicy = nullptr;

constexpr DWORD kDwmUseImmersiveDarkMode = 20;  // DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr UINT WM_UAHDRAWMENU = 0x0091;
constexpr UINT WM_UAHDRAWMENUITEM = 0x0092;

// Structures non documentées utilisées par la barre de menus (cf. projet win32-darkmode).
struct UAHMENU {
    HMENU hmenu;
    HDC hdc;
    DWORD dwFlags;
};
union UAHMENUITEMMETRICS {
    struct {
        DWORD cx;
        DWORD cy;
    } rgsizeBar[2];
    struct {
        DWORD cx;
        DWORD cy;
    } rgsizePopup[4];
};
struct UAHMENUPOPUPMETRICS {
    DWORD rgcx[4];
    DWORD fUpdateMaxWidths : 2;
};
struct UAHMENUITEM {
    int iPosition;
    UAHMENUITEMMETRICS umim;
    UAHMENUPOPUPMETRICS umpm;
};
struct UAHDRAWMENUITEM {
    DRAWITEMSTRUCT dis;
    UAHMENU um;
    UAHMENUITEM umi;
};

DWORD WindowsBuild() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) {
        return 0;
    }
    auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (!fn) {
        return 0;
    }
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn(&vi) != 0) {
        return 0;
    }
    return vi.dwBuildNumber;
}

const Palette kLight{false,
                     RGB(255, 255, 255),
                     RGB(243, 243, 243),
                     RGB(26, 26, 26),
                     RGB(100, 100, 100),
                     RGB(218, 218, 218),
                     RGB(229, 229, 229),
                     RGB(210, 210, 210),
                     RGB(0, 95, 184),
                     RGB(255, 255, 255),
                     RGB(255, 255, 255)};

const Palette kDark{true,
                    RGB(25, 25, 25),
                    RGB(32, 32, 32),
                    RGB(240, 240, 240),
                    RGB(160, 160, 160),
                    RGB(62, 62, 62),
                    RGB(55, 55, 55),
                    RGB(72, 72, 72),
                    RGB(76, 194, 255),
                    RGB(0, 0, 0),
                    RGB(45, 45, 45)};

}  // namespace

namespace theme {

void Init() {
    // Les ordinaux d'uxtheme ne sont stables qu'à partir de Windows 10 1903 (build 18362).
    if (WindowsBuild() < 18362) {
        return;
    }
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) {
        return;
    }
    g_refreshPolicy = reinterpret_cast<RefreshImmersiveColorPolicyStateFn>(GetProcAddress(ux, MAKEINTRESOURCEA(104)));
    g_allowDarkModeForWindow = reinterpret_cast<AllowDarkModeForWindowFn>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
    g_setPreferredAppMode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    g_flushMenuThemes = reinterpret_cast<FlushMenuThemesFn>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
}

bool SystemPrefersDark() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON)) {
        return false;
    }
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
        return false;
    }
    return value == 0;
}

bool Resolve(ThemeMode mode) {
    switch (mode) {
    case ThemeMode::Dark:
        return true;
    case ThemeMode::Light:
        return false;
    default:
        return SystemPrefersDark();
    }
}

const Palette& Get(bool dark) {
    return dark ? kDark : kLight;
}

void SetAppDark(bool dark) {
    if (g_setPreferredAppMode) {
        g_setPreferredAppMode(dark ? 2 /*ForceDark*/ : 3 /*ForceLight*/);
    }
    if (g_refreshPolicy) {
        g_refreshPolicy();
    }
    if (g_flushMenuThemes) {
        g_flushMenuThemes();
    }
}

void AllowDarkForWindow(HWND hwnd, bool dark) {
    if (g_allowDarkModeForWindow && hwnd) {
        g_allowDarkModeForWindow(hwnd, dark ? TRUE : FALSE);
    }
}

void ApplyTitleBar(HWND hwnd, bool dark) {
    AllowDarkForWindow(hwnd, dark);
    const BOOL value = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &value, sizeof(value));
}

void ApplyControl(HWND ctrl, bool dark, const wchar_t* lightClass, const wchar_t* darkClass) {
    if (!ctrl) {
        return;
    }
    AllowDarkForWindow(ctrl, dark);
    SetWindowTheme(ctrl, dark ? darkClass : lightClass, nullptr);
    SendMessageW(ctrl, WM_THEMECHANGED, 0, 0);
}

HBRUSH Brush(COLORREF color) {
    static std::vector<std::pair<COLORREF, HBRUSH>> cache;
    for (const auto& [c, b] : cache) {
        if (c == color) {
            return b;
        }
    }
    HBRUSH b = CreateSolidBrush(color);
    cache.emplace_back(color, b);
    return b;
}

bool HandleMenuBar(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, const Palette& pal, HFONT font,
                   LRESULT* result) {
    if (!pal.dark) {
        return false;
    }
    switch (msg) {
    case WM_UAHDRAWMENU: {
        auto* udm = reinterpret_cast<UAHMENU*>(lParam);
        MENUBARINFO mbi{};
        mbi.cbSize = sizeof(mbi);
        if (!GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi)) {
            return false;
        }
        RECT rcWindow{};
        GetWindowRect(hwnd, &rcWindow);
        RECT rc = mbi.rcBar;
        OffsetRect(&rc, -rcWindow.left, -rcWindow.top);
        rc.top -= 1;
        FillRect(udm->hdc, &rc, Brush(pal.chrome));
        *result = 0;
        return true;
    }
    case WM_UAHDRAWMENUITEM: {
        auto* item = reinterpret_cast<UAHDRAWMENUITEM*>(lParam);
        wchar_t text[256]{};
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_STRING;
        mii.dwTypeData = text;
        mii.cch = static_cast<UINT>(std::size(text) - 1);
        GetMenuItemInfoW(item->um.hmenu, static_cast<UINT>(item->umi.iPosition), TRUE, &mii);

        const UINT state = item->dis.itemState;
        COLORREF bg = pal.chrome;
        COLORREF fg = pal.text;
        if (state & (ODS_INACTIVE | ODS_DISABLED | ODS_GRAYED)) {
            fg = pal.subtext;
        }
        if (state & ODS_SELECTED) {
            bg = pal.pressed;
        } else if (state & ODS_HOTLIGHT) {
            bg = pal.hover;
        }
        FillRect(item->um.hdc, &item->dis.rcItem, Brush(bg));
        HGDIOBJ old = nullptr;
        if (font) {
            old = SelectObject(item->um.hdc, font);
        }
        SetBkMode(item->um.hdc, TRANSPARENT);
        SetTextColor(item->um.hdc, fg);
        UINT flags = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
        if (state & ODS_NOACCEL) {
            flags |= DT_HIDEPREFIX;
        }
        DrawTextW(item->um.hdc, text, -1, &item->dis.rcItem, flags);
        if (old) {
            SelectObject(item->um.hdc, old);
        }
        *result = 0;
        return true;
    }
    case WM_NCPAINT:
    case WM_NCACTIVATE: {
        *result = DefWindowProcW(hwnd, msg, wParam, lParam);
        // Recouvre la ligne claire que Windows dessine sous la barre de menus.
        MENUBARINFO mbi{};
        mbi.cbSize = sizeof(mbi);
        if (!GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi)) {
            return true;
        }
        RECT rcClient{};
        GetClientRect(hwnd, &rcClient);
        MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&rcClient), 2);
        RECT rcWindow{};
        GetWindowRect(hwnd, &rcWindow);
        OffsetRect(&rcClient, -rcWindow.left, -rcWindow.top);
        RECT line = rcClient;
        line.bottom = line.top;
        line.top -= 1;
        HDC hdc = GetWindowDC(hwnd);
        if (hdc) {
            FillRect(hdc, &line, Brush(pal.chrome));
            ReleaseDC(hwnd, hdc);
        }
        return true;
    }
    default:
        return false;
    }
}

}  // namespace theme
