#include "PhotoView.h"

#include "MediaInfo.h"
#include "ShellOps.h"

#include <cmath>

namespace {

constexpr wchar_t kClass[] = L"NativeExplorerPhotos";
constexpr UINT_PTR kTimerLayout = 1;  // shapes learned from thumbnails, grouped
constexpr UINT_PTR kTimerBand = 2;    // scrolls while the selection rectangle is outside
constexpr UINT_PTR kTimerPlay = 3;    // the mouse stays on a picture
constexpr UINT_PTR kTimerAnimation = 4;
constexpr UINT kPlayDelayMs = 300;
constexpr UINT WM_CLOSE_EDIT = WM_APP + 1;
constexpr UINT WM_ANIMATION_IMAGE = WM_APP + 2;
constexpr size_t kMaxBytes = 256u << 20;  // pictures kept in memory, per pane
constexpr size_t kMaxLearned = 200000;
constexpr float kDefaultRatio = 1.5f;
constexpr UINT kStates = LVIS_SELECTED | LVIS_FOCUSED;

bool Selected(HWND list, int i) {
    return (ListView_GetItemState(list, i, LVIS_SELECTED) & LVIS_SELECTED) != 0;
}

size_t BytesOf(SIZE s) {
    return static_cast<size_t>(s.cx) * static_cast<size_t>(s.cy) * 4;
}

void Frame(HDC hdc, RECT r, int thickness, COLORREF color) {
    for (int i = 0; i < thickness; ++i) {
        FrameRect(hdc, &r, theme::Brush(color));
        InflateRect(&r, -1, -1);
    }
}

// Blends a color over a rectangle.
void Tint(HDC hdc, const RECT& r, COLORREF color, BYTE alpha) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, 1, 1);
    HGDIOBJ old = SelectObject(mem, bmp);
    SetPixel(mem, 0, 0, color);
    GdiAlphaBlend(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top, mem, 0, 0, 1, 1,
                  BLENDFUNCTION{AC_SRC_OVER, 0, alpha, 0});
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

bool IsOpaque(HBITMAP bitmap) {
    DIBSECTION ds{};
    if (GetObjectW(bitmap, sizeof(ds), &ds) != sizeof(ds) || !ds.dsBm.bmBits) {
        return false;
    }
    const auto* px = static_cast<const std::uint32_t*>(ds.dsBm.bmBits);
    return std::all_of(px, px + static_cast<size_t>(ds.dsBm.bmWidth) * static_cast<size_t>(ds.dsBm.bmHeight),
                       [](std::uint32_t p) { return (p >> 24) == 0xFF; });
}

}  // namespace

bool PhotoView::Create(HWND parent, HINSTANCE instance, int id, int pane, HWND list, PhotoOwner* owner,
                       ThumbnailLoader* loader) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = PhotoView::WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    pane_ = pane;
    list_ = list;
    owner_ = owner;
    loader_ = loader;
    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 0, 0, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, this);
    return hwnd_ != nullptr;
}

void PhotoView::Show(bool show) {
    if (shown_ == show) {
        return;
    }
    CloseEdit(false);
    StopMouse();
    StopPlay();
    SetHot(-1);
    shown_ = show;
    if (show) {
        Reload();
        SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        ShowWindow(hwnd_, SW_HIDE);
        loader_->Cancel(pane_);
        asked_.clear();
        for (auto& [key, thumb] : thumbs_) {
            DropThumb(thumb);
        }
        thumbs_.clear();
        ++epoch_;  // the results still to come are ignored
    }
}

void PhotoView::SetPalette(const Palette* pal) {
    pal_ = pal;
    theme::ApplyControl(hwnd_, pal && pal->dark, L"Explorer", L"DarkMode_Explorer");
    for (auto& [key, thumb] : thumbs_) {
        DropScaled(thumb);  // drawn on the previous background
    }
    Invalidate();
}

void PhotoView::SetFont(HFONT font, int lineHeight) {
    font_ = font;
    textH_ = std::max(1, lineHeight);
    Invalidate();
}

void PhotoView::SetRowHeight(int pixels) {
    if (pixels != rowHeight_) {
        rowHeight_ = pixels;
        StopPlay();  // starts again at the new size
        if (shown_) {
            Layout(true);
        }
    }
}

void PhotoView::Reset() {
    CloseEdit(false);
    StopMouse();
    SetHot(-1);
    scroll_ = 0;
    topKey_.clear();
    learned_.clear();
}

void PhotoView::Reload() {
    if (!shown_) {
        return;
    }
    CloseEdit(false);
    StopMouse();
    StopPlay();
    const int offset = layout_.Cell(layout_.Visible(scroll_, scroll_ + 1).first).top - scroll_;
    const int count = std::max(0, ListView_GetItemCount(list_));
    ratios_.assign(static_cast<size_t>(count), 1.0f);
    int top = -1;
    for (int i = 0; i < count; ++i) {
        const PhotoItem item = owner_->PhotoAt(pane_, i);
        if (top < 0 && !topKey_.empty() && item.key == topKey_) {
            top = i;
        }
        if (item.media) {
            const auto known = learned_.find(item.key);
            ratios_[static_cast<size_t>(i)] = known != learned_.end() ? known->second
                                              : item.ratio > 0        ? item.ratio
                                                                      : kDefaultRatio;
        }
    }
    SetHot(-1);  // the index may now be another item
    relayout_ = false;
    reload_ = false;
    Layout(false);
    if (top >= 0) {
        const RECT c = layout_.Cell(top);
        ScrollTo(c.top - std::clamp<int>(offset, c.top - c.bottom, 0));
    }
}

// keepPlace: the first item displayed stays where it is.
void PhotoView::Layout(bool keepPlace) {
    if (edit_) {
        CloseEdit(false);
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int anchor = keepPlace && scroll_ > 0 ? layout_.Visible(scroll_, scroll_ + 1).first : -1;
    const RECT old = layout_.Cell(anchor);
    layout_.Build(ratios_, rc.right, rowHeight_, Scale(4));
    const RECT now = layout_.Cell(anchor);
    if (old.bottom > old.top && now.bottom > now.top) {
        // The same part of the item at the top, whatever its new height.
        scroll_ = now.top + MulDiv(scroll_ - old.top, now.bottom - now.top, old.bottom - old.top);
    }
    ScrollTo(scroll_);
}

void PhotoView::ScrollTo(int y) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int before = scroll_;
    scroll_ = std::clamp(y, 0, std::max(0, layout_.Height() - static_cast<int>(rc.bottom)));
    if (scroll_ != before) {
        StopPlay();
    }
    const int first = layout_.Visible(scroll_, scroll_ + 1).first;
    topKey_ = scroll_ > 0 && first < layout_.Count() ? owner_->PhotoAt(pane_, first).key : std::wstring();
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL};
    si.nMax = std::max(0, layout_.Height() - 1);
    si.nPage = static_cast<UINT>(std::max(0L, rc.bottom));
    si.nPos = scroll_;
    SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);
    UpdateHot();
    Invalidate();
}

void PhotoView::EnsureVisible(int index) {
    const RECT c = layout_.Cell(index);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (!shown_ || IsRectEmpty(&c)) {
        return;
    }
    const int gap = Scale(4);
    if (c.top - gap < scroll_ || c.bottom - c.top > rc.bottom) {
        ScrollTo(c.top - gap);
    } else if (c.bottom + gap > scroll_ + rc.bottom) {
        ScrollTo(c.bottom + gap - rc.bottom);
    }
}

int PhotoView::Hit(POINT client) const {
    return layout_.Hit(client.x, client.y + scroll_);
}

RECT PhotoView::ItemRect(int index) const {
    RECT r = layout_.Cell(index);
    OffsetRect(&r, 0, -scroll_);
    return r;
}

// --- Thumbnails -----------------------------------------------------------------------------------

void PhotoView::DropScaled(Thumb& t) {
    if (t.scaled) {
        DeleteObject(t.scaled);
        bytes_ -= BytesOf(t.scaledSize);
        t.scaled = nullptr;
    }
}

void PhotoView::DropThumb(Thumb& t) {
    DropScaled(t);
    if (t.source) {
        DeleteObject(t.source);
        bytes_ -= BytesOf(t.size);
        t.source = nullptr;
    }
}

PhotoView::Thumb& PhotoView::ThumbFor(int index, const PhotoItem& item, int height) {
    Thumb& t = thumbs_[item.key];
    t.used = ++clock_;
    if (!t.pending && !t.none && height * 10 > t.asked * 11) {
        t.pending = true;
        // A little larger than needed: rows change height when the window or the shapes change.
        t.asked = std::max(rowHeight_ * 5 / 4, height);
        asked_[item.key] = index;
        ThumbRequest r;
        r.pane = pane_;
        r.epoch = epoch_;
        r.path = owner_->PhotoPath(pane_, index);
        r.archive = owner_->PhotoArchive(pane_);
        r.key = item.key;
        r.size = t.asked;
        r.isDir = item.isDir;
        r.natural = true;
        r.cacheOnly = item.cloud;
        loader_->Request(std::move(r));
    }
    return t;
}

void PhotoView::ForgetPending() {
    for (const auto& [key, index] : asked_) {
        const auto it = thumbs_.find(key);
        if (it != thumbs_.end() && it->second.pending) {
            it->second.pending = false;
            it->second.asked = it->second.source ? it->second.size.cy : 0;
        }
    }
    asked_.clear();
}

void PhotoView::Learn(int index, const std::wstring& key, float ratio) {
    // The items can have changed since the request: the index is checked with the key.
    if (index < 0 || index >= static_cast<int>(ratios_.size()) || index >= ListView_GetItemCount(list_)) {
        return;
    }
    const PhotoItem item = owner_->PhotoAt(pane_, index);
    float& known = ratios_[static_cast<size_t>(index)];
    if (item.media && item.key == key && std::abs(known - ratio) > 0.02f * ratio) {
        known = ratio;
        relayout_ = true;
        if (learned_.size() < kMaxLearned) {
            learned_[key] = ratio;
        }
    }
}

void PhotoView::OnThumb(ThumbResult& r) {
    const auto it = r.epoch == epoch_ ? thumbs_.find(r.key) : thumbs_.end();
    if (it == thumbs_.end() || !it->second.pending) {
        if (r.bitmap) {
            DeleteObject(r.bitmap);
        }
        return;
    }
    Thumb& t = it->second;
    t.pending = false;
    int index = -1;
    if (const auto asked = asked_.find(r.key); asked != asked_.end()) {
        index = asked->second;
        asked_.erase(asked);
    }
    BITMAP bm{};
    if (r.dropped) {
        t.asked = t.source ? t.size.cy : 0;  // asked again if it is still on screen
    } else if (!r.bitmap || !GetObjectW(r.bitmap, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        if (r.bitmap) {
            DeleteObject(r.bitmap);
        }
        t.none = !t.source;
        if (t.none) {
            Learn(index, r.key, 1.0f);  // shown as a tile
        }
    } else {
        DropThumb(t);
        t.source = r.bitmap;
        t.size = SIZE{bm.bmWidth, bm.bmHeight};
        bytes_ += BytesOf(t.size);
        Learn(index, r.key, static_cast<float>(bm.bmWidth) / static_cast<float>(bm.bmHeight));
        LimitMemory();
    }
    SetTimer(hwnd_, kTimerLayout, 60, nullptr);
}

// Beyond the limit, the pictures displayed the longest ago are given up.
void PhotoView::LimitMemory() {
    constexpr size_t kKeep = 60;  // about what is on screen
    if (bytes_ <= kMaxBytes) {
        return;
    }
    std::vector<std::pair<std::uint64_t, std::wstring>> byAge;
    for (const auto& [key, t] : thumbs_) {
        if (!t.pending && t.source) {
            byAge.emplace_back(t.used, key);
        }
    }
    std::sort(byAge.begin(), byAge.end());
    for (size_t i = 0; i + kKeep < byAge.size() && bytes_ > kMaxBytes / 4 * 3; ++i) {
        const auto it = thumbs_.find(byAge[i].second);
        DropThumb(it->second);
        thumbs_.erase(it);
    }
}

HBITMAP PhotoView::ScaledFor(HDC hdc, Thumb& t, SIZE size) {
    if (t.scaled && t.scaledSize.cx == size.cx && t.scaledSize.cy == size.cy) {
        return t.scaled;
    }
    DropScaled(t);
    t.scaled = CreateCompatibleBitmap(hdc, size.cx, size.cy);
    if (!t.scaled) {
        return nullptr;
    }
    t.scaledSize = size;
    bytes_ += BytesOf(size);
    HDC from = CreateCompatibleDC(hdc);
    HDC to = CreateCompatibleDC(hdc);
    HGDIOBJ oldFrom = SelectObject(from, t.source);
    HGDIOBJ oldTo = SelectObject(to, t.scaled);
    if (IsOpaque(t.source)) {
        SetStretchBltMode(to, HALFTONE);  // the best result, but it ignores transparency
        SetBrushOrgEx(to, 0, 0, nullptr);
        StretchBlt(to, 0, 0, size.cx, size.cy, from, 0, 0, t.size.cx, t.size.cy, SRCCOPY);
    } else {
        const RECT all{0, 0, size.cx, size.cy};
        FillRect(to, &all, theme::Brush(pal_->window));
        GdiAlphaBlend(to, 0, 0, size.cx, size.cy, from, 0, 0, t.size.cx, t.size.cy,
                      BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
    }
    SelectObject(from, oldFrom);
    SelectObject(to, oldTo);
    DeleteDC(from);
    DeleteDC(to);
    return t.scaled;
}

// --- Drawing --------------------------------------------------------------------------------------

void PhotoView::Paint(HDC hdc, const RECT& rc, const RECT& dirty) {
    FillRect(hdc, &dirty, theme::Brush(pal_->window));
    HGDIOBJ old = font_ ? SelectObject(hdc, font_) : GetCurrentObject(hdc, OBJ_FONT);
    SetBkMode(hdc, TRANSPARENT);
    const HWND focus = GetFocus();
    const bool focused = focus == list_ || (edit_ && focus == edit_);
    const int count = ListView_GetItemCount(list_);
    const auto [first, last] = layout_.Visible(scroll_, scroll_ + rc.bottom);
    // The latest request is handled first: asked from the bottom up, the thumbnails arrive from the top down.
    for (int i = std::min(last, count) - 1; i >= first; --i) {
        const RECT cell = ItemRect(i);
        RECT common{};
        if (IntersectRect(&common, &cell, &dirty)) {
            PaintItem(hdc, i, cell, owner_->PhotoAt(pane_, i), focused);
        }
    }
    if (mouse_ == Mouse::Band) {
        RECT b = band_;
        OffsetRect(&b, 0, -scroll_);
        RECT clipped{};
        if (IntersectRect(&clipped, &b, &rc)) {
            Tint(hdc, clipped, pal_->accent, 60);
        }
        FrameRect(hdc, &b, theme::Brush(pal_->accent));
    }
    SelectObject(hdc, old);
}

void PhotoView::PaintItem(HDC hdc, int index, const RECT& cell, const PhotoItem& item, bool listFocused) {
    const int w = cell.right - cell.left;
    const int h = cell.bottom - cell.top;
    Thumb* t = item.thumbnail ? &ThumbFor(index, item, h) : nullptr;
    const bool picture = item.media && t && !t->none;
    if (!picture) {
        PaintTile(hdc, index, cell, item, t);
    } else {
        FillRect(hdc, &cell, theme::Brush(pal_->chrome));
        if (t->source) {
            // Never cropped. A picture smaller than what was asked is not enlarged.
            double s = std::min(w / static_cast<double>(t->size.cx), h / static_cast<double>(t->size.cy));
            if (!t->pending && t->size.cy < t->asked * 9 / 10 && t->size.cx < t->asked * 9 / 10) {
                s = std::min(s, 1.0);
            }
            SIZE size{std::clamp<LONG>(std::lround(t->size.cx * s), 1, w), std::clamp<LONG>(std::lround(t->size.cy * s), 1, h)};
            // Rounding, or a shape known approximately: no thin line is left.
            if (w - size.cx <= 2 + w / 50) {
                size.cx = w;
            }
            if (h - size.cy <= 2 + h / 50) {
                size.cy = h;
            }
            const int left = cell.left + (w - size.cx) / 2;
            const int top = cell.top + (h - size.cy) / 2;
            const RECT shown{left, top, left + size.cx, top + size.cy};
            if (index == playIndex_ && player_.Bitmap() && item.key == playKey_) {
                PaintAnimation(hdc, shown);
            } else {
                if (HBITMAP bmp = ScaledFor(hdc, *t, size)) {
                    HDC mem = CreateCompatibleDC(hdc);
                    HGDIOBJ old = SelectObject(mem, bmp);
                    BitBlt(hdc, left, top, size.cx, size.cy, mem, 0, 0, SRCCOPY);
                    SelectObject(mem, old);
                    DeleteDC(mem);
                }
                if (item.video) {
                    PaintVideoMark(hdc, shown, item.durationMs);
                }
            }
        }
    }
    if (item.dimmed) {
        Tint(hdc, cell, pal_->window, 120);
    }
    const bool selected = Selected(list_, index);
    if (picture && (index == hot_ || (selected && ListView_GetSelectedCount(list_) == 1))) {
        PaintName(hdc, cell, item.name);
    }
    if (selected || item.target) {
        const COLORREF color = listFocused || item.target ? pal_->accent : pal_->subtext;
        Tint(hdc, cell, color, 50);
        Frame(hdc, cell, Scale(3), color);
    } else if (index == hot_) {
        Frame(hdc, cell, Scale(1), pal_->subtext);
    }
    if (listFocused && (ListView_GetItemState(list_, index, LVIS_FOCUSED) & LVIS_FOCUSED)) {
        RECT f = cell;
        InflateRect(&f, -Scale(3), -Scale(3));
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(0, 0, 0));
        DrawFocusRect(hdc, &f);
    }
}

void PhotoView::PaintAnimation(HDC hdc, const RECT& place) {
    BITMAP bm{};
    GetObjectW(player_.Bitmap(), sizeof(bm), &bm);
    HDC mem = CreateCompatibleDC(hdc);
    HGDIOBJ old = SelectObject(mem, player_.Bitmap());
    const int w = place.right - place.left;
    const int h = place.bottom - place.top;
    if (player_.Opaque()) {
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
        StretchBlt(hdc, place.left, place.top, w, h, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
    } else {
        FillRect(hdc, &place, theme::Brush(pal_->window));
        GdiAlphaBlend(hdc, place.left, place.top, w, h, mem, 0, 0, bm.bmWidth, bm.bmHeight,
                      BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
    }
    SelectObject(mem, old);
    DeleteDC(mem);
}

void PhotoView::PaintTile(HDC hdc, int index, const RECT& cell, const PhotoItem& item, const Thumb* t) {
    FillRect(hdc, &cell, theme::Brush(pal_->chrome));
    const int w = cell.right - cell.left;
    const int h = cell.bottom - cell.top;
    const int pad = Scale(6);
    const int textArea = std::min(2 * textH_, h / 2);
    const int above = h - textArea - 3 * pad;
    const int room = std::max(1, std::min(w - 2 * pad, above));
    const int x = cell.left + w / 2;
    const int y = cell.top + pad + above / 2;
    if (t && t->source) {
        const double s = std::min({1.0, room / static_cast<double>(t->size.cx), room / static_cast<double>(t->size.cy)});
        const SIZE size{std::max(1L, std::lround(t->size.cx * s)), std::max(1L, std::lround(t->size.cy * s))};
        HDC mem = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(mem, t->source);
        GdiAlphaBlend(hdc, x - size.cx / 2, y - size.cy / 2, size.cx, size.cy, mem, 0, 0, t->size.cx, t->size.cy,
                      BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
        SelectObject(mem, old);
        DeleteDC(mem);
    } else if (const int systemIcon = owner_->PhotoIcon(pane_, index); systemIcon >= 0) {
        const int size = std::min(room, Scale(96));
        const int kind = size <= 32 ? SHIL_LARGE : size <= 48 ? SHIL_EXTRALARGE : SHIL_JUMBO;
        if (HICON icon = ImageList_GetIcon(GetShellImageList(kind), systemIcon, ILD_TRANSPARENT)) {
            DrawIconEx(hdc, x - size / 2, y - size / 2, icon, size, size, 0, nullptr, DI_NORMAL);
            DestroyIcon(icon);
        }
    }
    RECT text{cell.left + pad, cell.bottom - textArea - pad, cell.right - pad, cell.bottom - pad};
    SetTextColor(hdc, pal_->text);
    DrawTextW(hdc, item.name.c_str(), -1, &text, DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_WORDBREAK | DT_EDITCONTROL);
}

// Tells a video from a picture: a play sign in the top left corner, with the length when it is
// known. Left out on a picture too small for it.
void PhotoView::PaintVideoMark(HDC hdc, const RECT& picture, std::uint64_t durationMs) {
    const int pad = Scale(5);
    const int height = textH_ + Scale(4);
    const int side = height * 9 / 20;  // the triangle
    const std::wstring length = durationMs ? FormatDuration(MediaInfo{0, 0, durationMs}) : std::wstring();
    SIZE text{};
    if (!length.empty()) {
        GetTextExtentPoint32W(hdc, length.c_str(), static_cast<int>(length.size()), &text);
    }
    const int width = height / 2 + side + (length.empty() ? height / 2 - side / 4 : Scale(5) + text.cx + Scale(7));
    if (picture.right - picture.left < width + 2 * pad || picture.bottom - picture.top < height + 2 * pad) {
        return;
    }
    const RECT badge{picture.left + pad, picture.top + pad, picture.left + pad + width, picture.top + pad + height};
    Tint(hdc, badge, RGB(0, 0, 0), 150);
    const int x = badge.left + height / 2 - side / 4;
    const int y = badge.top + height / 2;
    const POINT triangle[] = {{x, y - side / 2}, {x, y + side / 2}, {x + side * 7 / 8, y}};
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(WHITE_BRUSH));
    HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(WHITE_PEN));
    Polygon(hdc, triangle, static_cast<int>(std::size(triangle)));
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    if (!length.empty()) {
        RECT r{x + side + Scale(5), badge.top, badge.right, badge.bottom};
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        DrawTextW(hdc, length.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
}

void PhotoView::PaintName(HDC hdc, const RECT& cell, const std::wstring& name) {
    RECT strip = cell;
    strip.top = std::max(cell.top, cell.bottom - textH_ - Scale(8));
    Tint(hdc, strip, RGB(0, 0, 0), 170);
    InflateRect(&strip, -Scale(6), 0);
    SetTextColor(hdc, RGB(255, 255, 255));
    DrawTextW(hdc, name.c_str(), -1, &strip, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// --- Keyboard and mouse ---------------------------------------------------------------------------

void PhotoView::SelectOnly(int index) {
    ListView_SetItemState(list_, -1, 0, kStates);
    ListView_SetItemState(list_, index, kStates, kStates);
    ListView_SetSelectionMark(list_, index);
}

void PhotoView::MoveTo(int index, bool extend, bool focusOnly) {
    if (index < 0 || index >= layout_.Count()) {
        return;
    }
    if (focusOnly) {
        ListView_SetItemState(list_, -1, 0, LVIS_FOCUSED);
        ListView_SetItemState(list_, index, LVIS_FOCUSED, LVIS_FOCUSED);
    } else if (extend) {
        const int mark = std::max(0, ListView_GetSelectionMark(list_));
        ListView_SetItemState(list_, -1, 0, kStates);
        for (int i = std::min(mark, index); i <= std::max(mark, index); ++i) {
            ListView_SetItemState(list_, i, LVIS_SELECTED, LVIS_SELECTED);
        }
        ListView_SetItemState(list_, index, LVIS_FOCUSED, LVIS_FOCUSED);
        ListView_SetSelectionMark(list_, mark);
    } else {
        SelectOnly(index);
    }
    EnsureVisible(index);
    Invalidate();
}

bool PhotoView::OnKey(WPARAM key) {
    const int count = layout_.Count();
    if (!shown_ || count == 0) {
        return false;
    }
    const int focused = ListView_GetNextItem(list_, -1, LVNI_FOCUSED);
    const int from = std::clamp(focused, 0, count - 1);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int to = from;
    switch (key) {
    case VK_LEFT:
        to = from - 1;
        break;
    case VK_RIGHT:
        to = from + 1;
        break;
    case VK_UP:
        to = layout_.Above(from);
        break;
    case VK_DOWN:
        to = layout_.Below(from);
        break;
    case VK_PRIOR:
        to = layout_.AtDistance(from, -rc.bottom);
        break;
    case VK_NEXT:
        to = layout_.AtDistance(from, rc.bottom);
        break;
    case VK_HOME:
        to = 0;
        break;
    case VK_END:
        to = count - 1;
        break;
    default:
        return false;
    }
    to = focused < 0 && key != VK_END ? 0 : std::clamp(to, 0, count - 1);
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    MoveTo(to, shift, !shift && GetKeyState(VK_CONTROL) < 0);
    return true;
}

void PhotoView::OnWheel(int delta) {
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int page = std::max(1L, rc.bottom);
    const int step = lines == WHEEL_PAGESCROLL ? page : std::clamp(static_cast<int>(lines) * Scale(40), 1, page);
    wheel_ += delta * step;  // touchpads send small amounts
    const int move = wheel_ / WHEEL_DELTA;
    wheel_ -= move * WHEEL_DELTA;
    if (move != 0) {
        ScrollTo(scroll_ - move);
    }
}

void PhotoView::ButtonDown(POINT pt, bool right, WPARAM keys) {
    CloseEdit(true);
    StopMouse();
    owner_->PhotoClicked(pane_);
    SetFocus(list_);
    const int index = Hit(pt);
    const bool ctrl = (keys & MK_CONTROL) != 0;
    const bool shift = (keys & MK_SHIFT) != 0;
    down_ = POINT{pt.x, pt.y + scroll_};
    downIndex_ = index;
    rightButton_ = right;
    if (index >= 0) {
        mouse_ = Mouse::Item;
        if (right) {
            if (!Selected(list_, index)) {
                SelectOnly(index);
            }
        } else if (shift) {
            MoveTo(index, true, false);
        } else if (ctrl) {
            const bool on = !Selected(list_, index);
            ListView_SetItemState(list_, -1, 0, LVIS_FOCUSED);
            ListView_SetItemState(list_, index, LVIS_FOCUSED | (on ? LVIS_SELECTED : 0), kStates);
            ListView_SetSelectionMark(list_, index);
        } else if (Selected(list_, index)) {
            selectOnUp_ = true;  // perhaps the start of a drag of the whole selection
        } else {
            SelectOnly(index);
        }
    } else {
        if (!ctrl && !shift) {
            ListView_SetItemState(list_, -1, 0, LVIS_SELECTED);
        }
        if (!right) {
            mouse_ = Mouse::Band;
            band_ = RECT{down_.x, down_.y, down_.x, down_.y};
            SetTimer(hwnd_, kTimerBand, 50, nullptr);
        }
    }
    SetCapture(hwnd_);
    Invalidate();
}

void PhotoView::ButtonUp(POINT pt, bool right) {
    const bool only = mouse_ == Mouse::Item && selectOnUp_ && !right;
    const int index = downIndex_;
    StopMouse();
    if (only && index < ListView_GetItemCount(list_)) {
        SelectOnly(index);
    }
    Invalidate();
    if (right) {
        ClientToScreen(hwnd_, &pt);
        SendMessageW(GetParent(hwnd_), WM_CONTEXTMENU, reinterpret_cast<WPARAM>(list_), MAKELPARAM(pt.x, pt.y));
    }
}

void PhotoView::MouseMove(POINT pt) {
    if (!tracking_) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        tracking_ = TrackMouseEvent(&tme) != FALSE;
    }
    if (mouse_ == Mouse::Band) {
        UpdateBand(pt);
    } else if (mouse_ == Mouse::Item) {
        if (std::abs(pt.x - down_.x) > GetSystemMetrics(SM_CXDRAG) ||
            std::abs(pt.y + scroll_ - down_.y) > GetSystemMetrics(SM_CYDRAG)) {
            StopMouse();
            StopPlay();
            owner_->PhotoDrag(pane_);
            Invalidate();
        }
    } else {
        SetHot(Hit(pt));
    }
}

void PhotoView::UpdateBand(POINT pt) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const LONG x = std::clamp(pt.x, 0L, rc.right);
    const LONG y = std::clamp<LONG>(pt.y + scroll_, 0, std::max<LONG>(layout_.Height(), rc.bottom));
    const RECT band{std::min(x, down_.x), std::min(y, down_.y), std::max(x, down_.x), std::max(y, down_.y)};
    if (EqualRect(&band, &band_)) {
        return;
    }
    band_ = band;
    const std::vector<int> found = layout_.Inside(band);
    const std::set<int> now(found.begin(), found.end());
    // With Ctrl, the items already selected are unselected: an item changes each time it enters or leaves.
    auto toggle = [&](int i) { ListView_SetItemState(list_, i, Selected(list_, i) ? 0 : LVIS_SELECTED, LVIS_SELECTED); };
    for (int i : now) {
        if (!bandItems_.count(i)) {
            toggle(i);
        }
    }
    for (int i : bandItems_) {
        if (!now.count(i)) {
            toggle(i);
        }
    }
    bandItems_ = now;
    Invalidate();
}

void PhotoView::StopMouse() {
    const bool active = mouse_ != Mouse::None;
    mouse_ = Mouse::None;
    selectOnUp_ = false;
    KillTimer(hwnd_, kTimerBand);
    bandItems_.clear();
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }
    if (active) {
        Invalidate();
    }
}

void PhotoView::ReloadSoon() {
    if (shown_) {
        reload_ = true;
        SetTimer(hwnd_, kTimerLayout, 60, nullptr);
    }
}

void PhotoView::UpdateHot() {
    POINT pt{};
    const bool inside = shown_ && mouse_ == Mouse::None && GetCursorPos(&pt) && WindowFromPoint(pt) == hwnd_ &&
                        ScreenToClient(hwnd_, &pt);
    SetHot(inside ? Hit(pt) : -1);
}

void PhotoView::SetHot(int index) {
    if (index != hot_) {
        hot_ = index;
        owner_->PhotoHover(pane_, index);
        Invalidate();
    }
}

// --- Animations -----------------------------------------------------------------------------------

int PhotoView::PlayCandidate() const {
    if (!shown_ || mouse_ == Mouse::Band || edit_) {
        return -1;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    auto plays = [&](int i) {
        if (i < 0 || i >= layout_.Count()) {
            return false;
        }
        const RECT cell = ItemRect(i);
        RECT common{};
        const PhotoItem item = owner_->PhotoAt(pane_, i);
        return IntersectRect(&common, &cell, &rc) && item.media && !item.cloud && !item.noPlay &&
               (MayBeAnimated(item.name) || IsVideoFile(item.name));
    };
    if (plays(hot_)) {
        return hot_;
    }
    const int selected = ListView_GetSelectedCount(list_) == 1 ? ListView_GetNextItem(list_, -1, LVNI_SELECTED) : -1;
    return plays(selected) ? selected : -1;
}

// Called after each drawing: everything that matters here (mouse, selection, scrolling) redraws the view.
void PhotoView::UpdatePlay() {
    const int index = PlayCandidate();
    const std::wstring key = index >= 0 ? owner_->PhotoAt(pane_, index).key : std::wstring();
    if (key != playKey_) {
        StopPlay();
        if (!key.empty() && AnimationsEnabled()) {
            playKey_ = key;
            playIndex_ = index;
            SetTimer(hwnd_, kTimerPlay, kPlayDelayMs, nullptr);
        }
    }
}

void PhotoView::StopPlay() {
    if (playKey_.empty()) {
        return;
    }
    KillTimer(hwnd_, kTimerPlay);
    if (player_.Bitmap()) {
        Invalidate();  // back to the thumbnail
    }
    player_.Stop();
    playKey_.clear();
    playIndex_ = -1;
}

// --- Rename ---------------------------------------------------------------------------------------

void PhotoView::EditName(int index) {
    CloseEdit(false);
    EnsureVisible(index);
    const RECT c = ItemRect(index);
    if (!shown_ || IsRectEmpty(&c)) {
        return;
    }
    const PhotoItem item = owner_->PhotoAt(pane_, index);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int h = textH_ + Scale(8);
    const int w = std::min<int>(rc.right, std::max<int>(c.right - c.left, Scale(220)));
    const int x = std::clamp<int>(c.left, 0, rc.right - w);
    const int y = std::clamp<int>(c.bottom - h, 0, std::max<int>(0, rc.bottom - h));
    edit_ = CreateWindowExW(0, L"EDIT", item.name.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, x, y, w, h,
                            hwnd_, nullptr, nullptr, nullptr);
    if (!edit_) {
        return;
    }
    editIndex_ = index;
    StopPlay();
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    SendMessageW(edit_, EM_LIMITTEXT, 255, 0);
    theme::ApplyControl(edit_, pal_->dark, nullptr, L"DarkMode_CFD");
    SetWindowSubclass(edit_, EditProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SetFocus(edit_);
    const size_t dot = item.name.find_last_of(L'.');
    const bool stem = !item.isDir && dot != std::wstring::npos && dot > 0;  // without the extension, like Explorer
    SendMessageW(edit_, EM_SETSEL, 0, stem ? static_cast<LPARAM>(dot) : -1);
}

void PhotoView::CloseEdit(bool commit) {
    if (!edit_) {
        return;
    }
    const HWND edit = edit_;
    const int index = editIndex_;
    wchar_t text[300]{};
    GetWindowTextW(edit, text, 300);
    edit_ = nullptr;  // first: losing the focus closes it too
    editIndex_ = -1;
    const bool focused = GetFocus() == edit;
    DestroyWindow(edit);
    if (focused) {
        SetFocus(list_);
    }
    if (commit) {
        owner_->PhotoRenamed(pane_, index, text);
    }
}

LRESULT CALLBACK PhotoView::EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<PhotoView*>(ref);
    switch (m) {
    case WM_KEYDOWN:
        if (w == VK_RETURN || w == VK_ESCAPE) {
            PostMessageW(self->hwnd_, WM_CLOSE_EDIT, w == VK_RETURN, reinterpret_cast<LPARAM>(h));
            return 0;
        }
        break;
    case WM_CHAR:
        if (w == L'\r' || w == 27) {
            return 0;  // no beep
        }
        break;
    case WM_KILLFOCUS:
        PostMessageW(self->hwnd_, WM_CLOSE_EDIT, TRUE, reinterpret_cast<LPARAM>(h));
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, EditProc, id);
        break;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

// --- Window ---------------------------------------------------------------------------------------

LRESULT CALLBACK PhotoView::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PhotoView* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<PhotoView*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PhotoView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Handle(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PhotoView::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    switch (msg) {
    case WM_SIZE:
        if (shown_) {
            Layout(true);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const RECT& dirty = ps.rcPaint;
        const int w = dirty.right - dirty.left;
        const int h = dirty.bottom - dirty.top;
        if (shown_ && pal_ && w > 0 && h > 0) {
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
            HGDIOBJ old = SelectObject(mem, bmp);
            SetViewportOrgEx(mem, -dirty.left, -dirty.top, nullptr);
            Paint(mem, rc, dirty);
            BitBlt(hdc, dirty.left, dirty.top, w, h, mem, dirty.left, dirty.top, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
        }
        EndPaint(hwnd_, &ps);
        UpdatePlay();
        return 0;
    }
    case WM_ANIMATION_IMAGE:
        if (player_.OnImage(lParam)) {
            const RECT cell = ItemRect(playIndex_);
            InvalidateRect(hwnd_, &cell, FALSE);
        }
        return 0;
    case WM_CTLCOLOREDIT:
        if (pal_) {
            SetTextColor(reinterpret_cast<HDC>(wParam), pal_->text);
            SetBkColor(reinterpret_cast<HDC>(wParam), pal_->edit);
            return reinterpret_cast<LRESULT>(theme::Brush(pal_->edit));
        }
        break;
    case WM_CLOSE_EDIT:
        if (edit_ && reinterpret_cast<HWND>(lParam) == edit_) {  // not a message of the previous one
            CloseEdit(wParam != 0);
        }
        return 0;
    case WM_TIMER:
        if (wParam == kTimerAnimation) {
            if (player_.OnTimer()) {
                const RECT cell = ItemRect(playIndex_);
                InvalidateRect(hwnd_, &cell, FALSE);
            }
        } else if (wParam == kTimerPlay) {
            KillTimer(hwnd_, kTimerPlay);
            const RECT cell = ItemRect(playIndex_);
            if (!playKey_.empty() && !IsRectEmpty(&cell)) {
                player_.Play(hwnd_, WM_ANIMATION_IMAGE, kTimerAnimation, owner_->PhotoPath(pane_, playIndex_),
                             static_cast<unsigned>(std::max(cell.right - cell.left, cell.bottom - cell.top)));
            }
        } else if (wParam == kTimerLayout) {
            KillTimer(hwnd_, kTimerLayout);
            if ((relayout_ || reload_) && (mouse_ != Mouse::None || edit_)) {
                SetTimer(hwnd_, kTimerLayout, 300, nullptr);  // the items would move during a selection
            } else if (reload_) {
                Reload();
            } else if (relayout_) {
                relayout_ = false;
                Layout(true);
            }
            Invalidate();
        } else if (wParam == kTimerBand && mouse_ == Mouse::Band) {
            POINT cursor{};
            RECT rc{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd_, &cursor);
            GetClientRect(hwnd_, &rc);
            if (cursor.y < 0 || cursor.y >= rc.bottom) {
                ScrollTo(scroll_ + (cursor.y < 0 ? cursor.y : cursor.y - rc.bottom) / 2);
                UpdateBand(cursor);
            }
        }
        return 0;
    case WM_VSCROLL: {
        SCROLLINFO si{sizeof(si), SIF_ALL};
        GetScrollInfo(hwnd_, SB_VERT, &si);
        CloseEdit(true);
        switch (LOWORD(wParam)) {
        case SB_LINEUP:
            ScrollTo(scroll_ - Scale(40));
            break;
        case SB_LINEDOWN:
            ScrollTo(scroll_ + Scale(40));
            break;
        case SB_PAGEUP:
            ScrollTo(scroll_ - static_cast<int>(si.nPage));
            break;
        case SB_PAGEDOWN:
            ScrollTo(scroll_ + static_cast<int>(si.nPage));
            break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION:
            ScrollTo(si.nTrackPos);
            break;
        case SB_TOP:
            ScrollTo(0);
            break;
        case SB_BOTTOM:
            ScrollTo(layout_.Height());
            break;
        default:
            break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        CloseEdit(true);
        if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) {
            owner_->PhotoZoom(pane_, GET_WHEEL_DELTA_WPARAM(wParam));
        } else {
            OnWheel(GET_WHEEL_DELTA_WPARAM(wParam));
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        ButtonDown(pt, msg == WM_RBUTTONDOWN, wParam);
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (GetCapture() == hwnd_ && rightButton_ == (msg == WM_RBUTTONUP)) {
            ButtonUp(pt, rightButton_);
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (Hit(pt) >= 0 && !(wParam & (MK_CONTROL | MK_SHIFT))) {
            owner_->PhotoOpen(pane_);
        }
        return 0;
    case WM_MBUTTONUP:
        if (Hit(pt) >= 0) {
            owner_->PhotoOpenTab(pane_, Hit(pt));
        }
        return 0;
    case WM_MOUSEMOVE:
        MouseMove(pt);
        return 0;
    case WM_MOUSELEAVE:
        tracking_ = false;
        SetHot(-1);
        return 0;
    case WM_CAPTURECHANGED:
        if (mouse_ != Mouse::None) {
            StopMouse();
        }
        return 0;
    case WM_DESTROY:
        shown_ = false;
        player_.End();
        for (auto& [key, thumb] : thumbs_) {
            DropThumb(thumb);
        }
        thumbs_.clear();
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}
