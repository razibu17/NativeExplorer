#include "Dialogs.h"

namespace {
constexpr wchar_t kDialogProp[] = L"NativeExplorerDialog";
}

void MarkAsDialog(HWND hwnd) {
    SetPropW(hwnd, kDialogProp, reinterpret_cast<HANDLE>(1));
}

bool IsMarkedDialog(HWND hwnd) {
    return hwnd && GetPropW(hwnd, kDialogProp) != nullptr;
}

void ThemeDialog(HWND hwnd, const Palette& pal) {
    theme::ApplyTitleBar(hwnd, pal.dark);
    EnumChildWindows(
        hwnd,
        [](HWND child, LPARAM dark) -> BOOL {
            wchar_t cls[32]{};
            GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
            const bool edit = _wcsicmp(cls, L"Edit") == 0 && !(GetWindowLongW(child, GWL_STYLE) & ES_MULTILINE);
            theme::ApplyControl(child, dark != 0, L"Explorer", edit ? L"DarkMode_CFD" : L"DarkMode_Explorer");
            return TRUE;
        },
        pal.dark ? 1 : 0);
}

LRESULT DialogColors(UINT msg, WPARAM wParam, const Palette& pal) {
    if (msg != WM_CTLCOLORDLG && msg != WM_CTLCOLORSTATIC && msg != WM_CTLCOLOREDIT && msg != WM_CTLCOLORBTN) {
        return 0;
    }
    const COLORREF back = msg == WM_CTLCOLOREDIT ? pal.edit : pal.chrome;
    HDC hdc = reinterpret_cast<HDC>(wParam);
    SetTextColor(hdc, pal.text);
    SetBkColor(hdc, back);
    return reinterpret_cast<LRESULT>(theme::Brush(back));
}

void CenterOnOwner(HWND hwnd, HWND owner, int width, int height) {
    RECT o{};
    GetWindowRect(owner, &o);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& w = mi.rcWork;
    width = std::min(width, static_cast<int>(w.right - w.left));
    height = std::min(height, static_cast<int>(w.bottom - w.top));
    const int x = std::clamp(static_cast<int>(o.left + o.right - width) / 2, static_cast<int>(w.left),
                             static_cast<int>(w.right) - width);
    const int y = std::clamp(static_cast<int>(o.top + o.bottom - height) / 2, static_cast<int>(w.top),
                             static_cast<int>(w.bottom) - height);
    SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}
