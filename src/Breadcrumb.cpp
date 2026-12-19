#include "Breadcrumb.h"

namespace {
constexpr wchar_t kClass[] = L"NativeExplorerAddress";
}

std::vector<PathPart> SplitAddress(const std::wstring& path) {
    std::vector<PathPart> parts;
    for (std::wstring p = path; !p.empty();) {
        const std::wstring parent = ParentPath(p);
        if (parent.size() >= p.size()) {
            break;
        }
        // The root keeps its whole name: "C:" or "\\server\share".
        std::wstring name = parent.empty() ? p : FileNameOf(p);
        while (name.size() > 1 && name.back() == L'\\') {
            name.pop_back();
        }
        parts.push_back({std::move(name), p});
        p = parent;
    }
    std::reverse(parts.begin(), parts.end());
    return parts;
}

bool Breadcrumb::Create(HWND parent, HINSTANCE instance, int id) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = Breadcrumb::WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, this);
    return hwnd_ != nullptr;
}

void Breadcrumb::SetPath(const std::wstring& path, const std::wstring& archive) {
    archive_ = archive;
    parts_ = SplitAddress(path);
    SetWindowTextW(hwnd_, path.c_str());  // for screen readers
    ComputeLayout();
}

void Breadcrumb::SetPalette(const Palette* pal) {
    pal_ = pal;
    Redraw();
}

void Breadcrumb::SetFont(HFONT font) {
    font_ = font;
    ComputeLayout();
}

std::vector<PathPart> Breadcrumb::HiddenParts() const {
    return {parts_.begin(), parts_.begin() + static_cast<std::ptrdiff_t>(std::min(first_, parts_.size()))};
}

void Breadcrumb::ComputeLayout() {
    buttons_.clear();
    hot_ = -1;
    first_ = 0;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    InflateRect(&rc, -1, -1);
    const int arrowW = std::max(Scale(16), FontLineHeight(hwnd_, font_));
    const int recentW = std::max(Scale(24), arrowW);
    const int editW = Scale(36);  // always some empty space to click
    const int left = rc.left + Scale(2);
    const int right = rc.right - recentW - editW;

    std::vector<int> widths;
    HDC hdc = GetDC(hwnd_);
    HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
    int total = 0;
    for (const auto& part : parts_) {
        SIZE sz{};
        GetTextExtentPoint32W(hdc, part.name.c_str(), static_cast<int>(part.name.size()), &sz);
        const bool arrow = archive_.empty() || !IsSameOrInside(archive_, part.path);
        widths.push_back(sz.cx + Scale(10) + (arrow ? arrowW : 0));
        total += widths.back();
    }
    if (old) {
        SelectObject(hdc, old);
    }
    ReleaseDC(hwnd_, hdc);

    int x = left;
    if (total > right - left && parts_.size() > 1) {
        // Too long: the folders nearest the root go behind a button.
        while (first_ + 1 < parts_.size() && total > right - left - arrowW) {
            total -= widths[first_++];
        }
        buttons_.push_back({BCN_HIDDEN, 0, RECT{x, rc.top, x + arrowW, rc.bottom}});
        x += arrowW;
    }
    for (size_t i = first_; i < parts_.size(); ++i) {
        const bool arrow = archive_.empty() || !IsSameOrInside(archive_, parts_[i].path);
        const int space = std::max(0, right - x);
        const int nameW = std::min(widths[i], space) - (arrow ? arrowW : 0);
        if (nameW > 0) {
            buttons_.push_back({BCN_OPEN, i, RECT{x, rc.top, x + nameW, rc.bottom}});
            x += nameW;
        }
        if (arrow) {
            buttons_.push_back({BCN_LIST, i, RECT{x, rc.top, x + arrowW, rc.bottom}});
            x += arrowW;
        }
    }
    buttons_.push_back({BCN_RECENT, 0, RECT{rc.right - recentW, rc.top, rc.right, rc.bottom}});
    Redraw();
}

int Breadcrumb::Hit(POINT pt) const {
    for (size_t i = 0; i < buttons_.size(); ++i) {
        if (PtInRect(&buttons_[i].rect, pt)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void Breadcrumb::Notify(UINT code, const Button* button) {
    NMBREADCRUMB nm{};
    nm.hdr.hwndFrom = hwnd_;
    nm.hdr.idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(hwnd_));
    nm.hdr.code = code;
    if (button) {
        if (button->part < parts_.size()) {
            nm.path = parts_[button->part].path;
        }
        nm.rect = button->rect;
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&nm.rect), 2);
    }
    SendMessageW(GetParent(hwnd_), WM_NOTIFY, nm.hdr.idFrom, reinterpret_cast<LPARAM>(&nm));
}

LRESULT CALLBACK Breadcrumb::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Breadcrumb* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Breadcrumb*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Breadcrumb*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Handle(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT Breadcrumb::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE:
    case WM_DPICHANGED_AFTERPARENT:
        ComputeLayout();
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
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            tracking_ = TrackMouseEvent(&tme) != FALSE;
        }
        const int hot = Hit(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        if (hot != hot_) {
            hot_ = hot;
            Redraw();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        hot_ = -1;
        Redraw();
        return 0;
    case WM_LBUTTONDOWN:
    case WM_MBUTTONUP: {
        const int hit = Hit(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        if (hit < 0) {
            if (msg == WM_LBUTTONDOWN) {
                Notify(BCN_EDIT, nullptr);
            }
            return 0;
        }
        const Button button = buttons_[static_cast<size_t>(hit)];  // the notification can change the path
        if (msg == WM_LBUTTONDOWN) {
            Notify(button.code, &button);
        } else if (button.code == BCN_OPEN) {
            Notify(BCN_OPENTAB, &button);
        }
        return 0;
    }
    default:
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

void Breadcrumb::Paint(HDC hdc) {
    const Palette& pal = pal_ ? *pal_ : theme::Get(false);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    FillRect(hdc, &rc, theme::Brush(pal.edit));
    FrameRect(hdc, &rc, theme::Brush(pal.subtext));
    HGDIOBJ old = font_ ? SelectObject(hdc, font_) : GetCurrentObject(hdc, OBJ_FONT);
    SetBkMode(hdc, TRANSPARENT);
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const Button& b = buttons_[i];
        RECT r = b.rect;
        if (static_cast<int>(i) == hot_) {
            FillRect(hdc, &r, theme::Brush(pal.hover));
        }
        if (b.code == BCN_OPEN) {
            InflateRect(&r, -Scale(5), 0);
            SetTextColor(hdc, pal.text);
            DrawTextW(hdc, parts_[b.part].name.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            continue;
        }
        SetTextColor(hdc, pal.subtext);
        const bool icons = iconFont_ != nullptr && b.code != BCN_HIDDEN;
        HGDIOBJ text = nullptr;
        if (icons) {
            LOGFONTW lf{};
            GetObjectW(iconFont_, sizeof(lf), &lf);
            lf.lfHeight = lf.lfHeight * (b.code == BCN_LIST ? 5 : 8) / 10;
            text = SelectObject(hdc, CreateFontIndirectW(&lf));
        }
        const wchar_t* sign = b.code == BCN_HIDDEN ? L"«"
                              : b.code == BCN_LIST ? (icons ? L"\uE76C" : L"›")
                                                   : (icons ? L"\uE81C" : L"▾");  // history
        DrawTextW(hdc, sign, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        if (text) {
            DeleteObject(SelectObject(hdc, text));
        }
    }
    SelectObject(hdc, old);
}
