#include "QuickView.h"

namespace {
constexpr wchar_t kClass[] = L"NativeExplorerQuickView";
constexpr unsigned kMaxSide = 3840;
}

bool QuickView::Show(HWND owner, HINSTANCE instance, HFONT font, HFONT iconFont, const Palette* pal) {
    if (hwnd_) {
        return true;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = QuickView::WndProc;
        wc.hInstance = instance;
        wc.hIcon = LoadAppIcon(instance, false);
        wc.hIconSm = LoadAppIcon(instance, true);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    if (IsRectEmpty(&last_)) {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
        last_ = mi.rcWork;
        InflateRect(&last_, -(last_.right - last_.left) / 8, -(last_.bottom - last_.top) / 12);
    }
    owner_ = owner;
    CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN,
                    last_.left, last_.top, last_.right - last_.left, last_.bottom - last_.top, owner, nullptr, instance, this);
    if (!hwnd_) {
        return false;
    }
    preview_.SetMaxSide(kMaxSide);
    preview_.Create(hwnd_, instance, 1);
    SetFont(font, iconFont);
    SetPalette(pal);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    MoveWindow(preview_.Hwnd(), 0, 0, rc.right, rc.bottom, FALSE);
    ShowWindow(preview_.Hwnd(), SW_SHOWNA);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    return true;
}

void QuickView::Close() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
    }
}

void QuickView::ShowPath(const std::wstring& path, bool isDir) {
    if (!hwnd_) {
        return;
    }
    SetWindowTextW(hwnd_, path.empty() ? L"" : FileNameOf(path).c_str());
    if (path.empty()) {
        preview_.Clear();
    } else {
        preview_.ShowPath(path, isDir);
    }
}

void QuickView::SetFont(HFONT font, HFONT iconFont) {
    if (hwnd_) {
        preview_.SetFont(font, iconFont);
    }
}

void QuickView::SetPalette(const Palette* pal) {
    if (hwnd_ && pal) {
        theme::ApplyTitleBar(hwnd_, pal->dark);
        preview_.SetPalette(pal);
    }
}

LRESULT CALLBACK QuickView::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    QuickView* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<QuickView*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<QuickView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Handle(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT QuickView::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE:
        if (preview_.Hwnd()) {
            MoveWindow(preview_.Hwnd(), 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
        }
        return 0;
    case WM_EXITSIZEMOVE:
        GetWindowRect(hwnd_, &last_);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ACTIVATE:
        // Text and some preview handlers take the focus when clicked: the keys must go on working in the list.
        if (LOWORD(wParam) != WA_INACTIVE) {
            PostMessageW(owner_, WM_QUICK_VIEW_FOCUS, 0, 0);
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        preview_.Destroy();
        break;
    case WM_NCDESTROY: {
        const HWND hwnd = hwnd_;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        hwnd_ = nullptr;
        PostMessageW(owner_, WM_QUICK_VIEW_CLOSED, 0, 0);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}
