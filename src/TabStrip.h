#pragma once

#include "Theme.h"

// Notifications sent to the parent via WM_NOTIFY (NMTABSTRIP).
constexpr UINT TSN_SELECT = 1;  // index = clicked tab
constexpr UINT TSN_CLOSE = 2;   // index = tab to close
constexpr UINT TSN_NEW = 3;     // "+" button or double-click in the empty area

struct NMTABSTRIP {
    NMHDR hdr;
    int index;
};

class TabStrip {
public:
    bool Create(HWND parent, HINSTANCE instance, int id);
    HWND Hwnd() const { return hwnd_; }

    void SetTabs(const std::vector<std::wstring>& titles, int active);
    void SetPalette(const Palette* pal);
    void SetFont(HFONT font);
    void SetPaneActive(bool active);
    int PreferredHeight() const;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);
    void Paint(HDC hdc);
    void ComputeLayout();
    int HitTab(POINT pt, bool* onClose) const;
    bool HitNew(POINT pt) const;
    void Notify(UINT code, int index);
    int Scale(int v) const { return DpiScale(hwnd_, v); }

    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int textH_ = 0;  // line height of font_ (the strip grows with the text size)
    const Palette* pal_ = nullptr;
    std::vector<std::wstring> titles_;
    std::vector<RECT> rects_;
    RECT newRect_{};
    int active_ = 0;
    int hot_ = -1;
    bool hotClose_ = false;
    bool hotNew_ = false;
    bool tracking_ = false;
    bool paneActive_ = false;
};
