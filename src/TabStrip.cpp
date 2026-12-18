#include "TabStrip.h"

namespace {
constexpr wchar_t kTabClass[] = L"NativeExplorerTabStrip";
}

bool TabStrip::Create(HWND parent, HINSTANCE instance, int id) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = TabStrip::WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kTabClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    hwnd_ = CreateWindowExW(0, kTabClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, this);
    return hwnd_ != nullptr;
}

void TabStrip::SetTabs(const std::vector<std::wstring>& titles, int active) {
    titles_ = titles;
    active_ = std::clamp(active, 0, std::max(0, static_cast<int>(titles_.size()) - 1));
    hot_ = -1;
    ComputeLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TabStrip::SetPalette(const Palette* pal) {
    pal_ = pal;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TabStrip::SetFont(HFONT font) {
    font_ = font;
    textH_ = FontLineHeight(hwnd_, font_);
    ComputeLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TabStrip::SetPaneActive(bool active) {
    if (paneActive_ != active) {
        paneActive_ = active;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

int TabStrip::PreferredHeight() const {
    return std::max(DpiScale(hwnd_, 32), textH_ + DpiScale(hwnd_, 14));
}

LRESULT CALLBACK TabStrip::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TabStrip* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<TabStrip*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TabStrip*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->Handle(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TabStrip::ComputeLayout() {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int n = static_cast<int>(titles_.size());
    rects_.assign(static_cast<size_t>(n), RECT{});
    const int newW = Scale(32);
    const int avail = std::max(0, static_cast<int>(rc.right) - newW - Scale(4));
    const int minW = Scale(90);
    const int maxW = std::max(Scale(220), textH_ * 13);
    const int closeW = Scale(28);
    const int padL = Scale(12);

    std::vector<int> widths(static_cast<size_t>(n));
    int total = 0;
    HDC hdc = GetDC(hwnd_);
    HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
    for (int i = 0; i < n; ++i) {
        SIZE sz{};
        GetTextExtentPoint32W(hdc, titles_[static_cast<size_t>(i)].c_str(),
                              static_cast<int>(titles_[static_cast<size_t>(i)].size()), &sz);
        widths[static_cast<size_t>(i)] = std::clamp(static_cast<int>(sz.cx) + padL + closeW, minW, maxW);
        total += widths[static_cast<size_t>(i)];
    }
    if (old) {
        SelectObject(hdc, old);
    }
    ReleaseDC(hwnd_, hdc);

    if (n > 0 && total > avail) {
        const int each = std::max(Scale(48), avail / n);
        std::fill(widths.begin(), widths.end(), each);
    }
    int x = Scale(4);
    for (int i = 0; i < n; ++i) {
        rects_[static_cast<size_t>(i)] = RECT{x, Scale(4), x + widths[static_cast<size_t>(i)], rc.bottom};
        x += widths[static_cast<size_t>(i)];
    }
    newRect_ = RECT{x + Scale(2), Scale(6), x + Scale(2) + newW - Scale(4), rc.bottom - Scale(2)};
}

int TabStrip::HitTab(POINT pt, bool* onClose) const {
    for (size_t i = 0; i < rects_.size(); ++i) {
        if (PtInRect(&rects_[i], pt)) {
            if (onClose) {
                RECT close = rects_[i];
                close.left = close.right - DpiScale(hwnd_, 28);
                *onClose = PtInRect(&close, pt) != FALSE && titles_.size() > 0;
            }
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool TabStrip::HitNew(POINT pt) const {
    return PtInRect(&newRect_, pt) != FALSE;
}

void TabStrip::Notify(UINT code, int index) {
    NMTABSTRIP nm{};
    nm.hdr.hwndFrom = hwnd_;
    nm.hdr.idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(hwnd_));
    nm.hdr.code = code;
    nm.index = index;
    SendMessageW(GetParent(hwnd_), WM_NOTIFY, nm.hdr.idFrom, reinterpret_cast<LPARAM>(&nm));
}

LRESULT TabStrip::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE:
        ComputeLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED_AFTERPARENT:
        ComputeLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, std::max(1L, rc.right), std::max(1L, rc.bottom));
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        Paint(mem);
        BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!tracking_) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd_;
            tracking_ = TrackMouseEvent(&tme) != FALSE;
        }
        const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        bool onClose = false;
        const int hot = HitTab(pt, &onClose);
        const bool hotNew = HitNew(pt);
        if (hot != hot_ || onClose != hotClose_ || hotNew != hotNew_) {
            hot_ = hot;
            hotClose_ = onClose;
            hotNew_ = hotNew;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        hot_ = -1;
        hotClose_ = false;
        hotNew_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        bool onClose = false;
        const int idx = HitTab(pt, &onClose);
        if (idx >= 0) {
            Notify(onClose ? TSN_CLOSE : TSN_SELECT, idx);
        } else if (HitNew(pt) || msg == WM_LBUTTONDBLCLK) {
            Notify(TSN_NEW, -1);
        }
        return 0;
    }
    case WM_MBUTTONUP: {
        const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = HitTab(pt, nullptr);
        if (idx >= 0) {
            Notify(TSN_CLOSE, idx);
        }
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void TabStrip::Paint(HDC hdc) {
    static const Palette fallback = theme::Get(false);
    const Palette& pal = pal_ ? *pal_ : fallback;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    FillRect(hdc, &rc, theme::Brush(pal.chrome));

    HGDIOBJ oldFont = font_ ? SelectObject(hdc, font_) : nullptr;
    SetBkMode(hdc, TRANSPARENT);

    // Separator line at the bottom (interrupted under the active tab).
    RECT bottom{0, rc.bottom - 1, rc.right, rc.bottom};
    FillRect(hdc, &bottom, theme::Brush(pal.border));

    for (size_t i = 0; i < rects_.size(); ++i) {
        RECT r = rects_[i];
        const bool active = static_cast<int>(i) == active_;
        const bool hot = static_cast<int>(i) == hot_;
        if (active) {
            RECT fill = r;
            fill.bottom = rc.bottom;
            FillRect(hdc, &fill, theme::Brush(pal.window));
            RECT edgeL{r.left, r.top, r.left + 1, rc.bottom};
            RECT edgeR{r.right - 1, r.top, r.right, rc.bottom};
            RECT edgeT{r.left, r.top, r.right, r.top + 1};
            FillRect(hdc, &edgeL, theme::Brush(pal.border));
            FillRect(hdc, &edgeR, theme::Brush(pal.border));
            FillRect(hdc, &edgeT, theme::Brush(pal.border));
            if (paneActive_) {
                RECT accent{r.left, r.top, r.right, r.top + Scale(2)};
                FillRect(hdc, &accent, theme::Brush(pal.accent));
            }
        } else {
            if (hot) {
                RECT fill = r;
                fill.top += Scale(2);
                fill.bottom -= Scale(3);
                FillRect(hdc, &fill, theme::Brush(pal.hover));
            } else if (i + 1 < rects_.size() && static_cast<int>(i + 1) != active_) {
                RECT sep{r.right - 1, r.top + Scale(6), r.right, r.bottom - Scale(7)};
                FillRect(hdc, &sep, theme::Brush(pal.border));
            }
        }

        RECT text = r;
        text.left += Scale(12);
        text.right -= Scale(28);
        text.bottom -= Scale(1);
        SetTextColor(hdc, active ? pal.text : pal.subtext);
        DrawTextW(hdc, titles_[i].c_str(), -1, &text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

        if (active || hot) {
            RECT close{r.right - Scale(26), r.top + (r.bottom - r.top - Scale(20)) / 2, r.right - Scale(6), 0};
            close.bottom = close.top + Scale(20);
            if (hot && hotClose_) {
                FillRect(hdc, &close, theme::Brush(pal.pressed));
            }
            SetTextColor(hdc, pal.subtext);
            DrawTextW(hdc, L"×", -1, &close, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
    }

    if (hotNew_) {
        FillRect(hdc, &newRect_, theme::Brush(pal.hover));
    }
    SetTextColor(hdc, pal.subtext);
    DrawTextW(hdc, L"+", -1, &newRect_, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

    if (oldFont) {
        SelectObject(hdc, oldFont);
    }
}
