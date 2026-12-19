#pragma once

#include "Preview.h"

// Large preview window (Space). It never keeps the focus: the arrow keys go on moving in the list,
// and the preview follows.
class QuickView {
public:
    bool Show(HWND owner, HINSTANCE instance, HFONT font, HFONT iconFont, const Palette* pal);
    void Close();
    bool IsOpen() const { return hwnd_ != nullptr; }
    void ShowPath(const std::wstring& path, bool isDir);  // empty: nothing to preview
    void SetFont(HFONT font, HFONT iconFont);
    void SetPalette(const Palette* pal);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    RECT last_{};  // place chosen by the user, until the program closes
    PreviewHost preview_;
};
