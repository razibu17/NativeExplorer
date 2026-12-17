#pragma once

#include "Theme.h"

// Notifications envoyées au parent via WM_NOTIFY (NMTABSTRIP).
constexpr UINT TSN_SELECT = 1;  // index = onglet cliqué
constexpr UINT TSN_CLOSE = 2;   // index = onglet à fermer
constexpr UINT TSN_NEW = 3;     // bouton "+" ou double-clic dans la zone vide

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
