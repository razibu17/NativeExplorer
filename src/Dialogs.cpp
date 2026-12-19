#include "Dialogs.h"

#include <vssym32.h>

namespace {
constexpr wchar_t kDialogProp[] = L"NativeExplorerDialog";

// The header sends its drawing notifications to the list: light text in dark mode.
LRESULT CALLBACK DarkListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR text) {
    if (m == WM_NOTIFY && reinterpret_cast<NMHDR*>(l)->code == NM_CUSTOMDRAW) {
        const auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(l);
        if (cd->dwDrawStage == CDDS_PREPAINT) {
            return CDRF_NOTIFYITEMDRAW;
        }
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
            SetTextColor(cd->hdc, static_cast<COLORREF>(text));
            return CDRF_DODEFAULT;
        }
    } else if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(h, DarkListProc, id);
    }
    return DefSubclassProc(h, m, w, l);
}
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

void ThemeDialogList(HWND list, const Palette& pal) {
    theme::ApplyControl(ListView_GetHeader(list), pal.dark, L"ItemsView", L"DarkMode_ItemsView");
    ListView_SetBkColor(list, pal.window);
    ListView_SetTextBkColor(list, pal.window);
    ListView_SetTextColor(list, pal.text);
    if (pal.dark) {
        SetWindowSubclass(list, DarkListProc, 1, pal.text);
    }
}

LRESULT DrawDialogCheckBox(const NMCUSTOMDRAW* cd, const Palette& pal, HFONT font) {
    if (!pal.dark || cd->dwDrawStage != CDDS_PREPAINT) {
        return CDRF_DODEFAULT;
    }
    HWND h = cd->hdr.hwndFrom;
    RECT rc = cd->rc;
    FillRect(cd->hdc, &rc, theme::Brush(pal.chrome));
    const bool checked = Button_GetCheck(h) == BST_CHECKED;
    const bool disabled = !IsWindowEnabled(h);
    const int box = FontLineHeight(h, font) * 4 / 5;
    RECT mark{rc.left, rc.top + (rc.bottom - rc.top - box) / 2, rc.left + box, 0};
    mark.bottom = mark.top + box;
    if (HTHEME theme = OpenThemeData(h, L"Button")) {
        const int base = checked ? CBS_CHECKEDNORMAL : CBS_UNCHECKEDNORMAL;
        const int state = base + (disabled ? 3 : (cd->uItemState & CDIS_SELECTED) ? 2 : (cd->uItemState & CDIS_HOT) ? 1 : 0);
        DrawThemeBackground(theme, cd->hdc, BP_CHECKBOX, state, &mark, nullptr);
        CloseThemeData(theme);
    }
    wchar_t text[200]{};
    GetWindowTextW(h, text, 200);
    rc.left = mark.right + box / 3;
    HGDIOBJ old = SelectObject(cd->hdc, font);
    SetBkMode(cd->hdc, TRANSPARENT);
    SetTextColor(cd->hdc, disabled ? pal.subtext : pal.text);
    DrawTextW(cd->hdc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (cd->uItemState & CDIS_FOCUS) {
        DrawFocusRect(cd->hdc, &rc);
    }
    SelectObject(cd->hdc, old);
    return CDRF_SKIPDEFAULT;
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
