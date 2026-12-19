#pragma once

#include "Theme.h"

// Address shown as buttons: each folder of the path opens on a click, the arrow after it lists its subfolders.
// Notifications to the parent via WM_NOTIFY (NMBREADCRUMB).
constexpr UINT BCN_OPEN = 1;     // path = folder clicked
constexpr UINT BCN_OPENTAB = 2;  // same, with the middle button
constexpr UINT BCN_LIST = 3;     // path = folder whose subfolders are wanted, below rect (screen coordinates)
constexpr UINT BCN_HIDDEN = 4;   // the "«" button: the folders that did not fit
constexpr UINT BCN_EDIT = 5;     // empty area: type a path
constexpr UINT BCN_RECENT = 6;   // button at the right: recent folders

struct NMBREADCRUMB {
    NMHDR hdr;
    std::wstring path;
    RECT rect;
};

struct PathPart {
    std::wstring name;
    std::wstring path;
};

// "C:\a\b" -> C:, a, b. "\\server\share\a" -> \\server\share, a. A location in an archive is split the same way.
std::vector<PathPart> SplitAddress(const std::wstring& path);

class Breadcrumb {
public:
    bool Create(HWND parent, HINSTANCE instance, int id);
    HWND Hwnd() const { return hwnd_; }

    // archive: path of the archive displayed, empty for a folder. What is inside has no list of subfolders.
    void SetPath(const std::wstring& path, const std::wstring& archive);
    void SetPalette(const Palette* pal);
    void SetFont(HFONT font);
    void SetIconFont(HFONT font) { iconFont_ = font; }
    std::vector<PathPart> HiddenParts() const;

private:
    struct Button {
        UINT code = 0;
        size_t part = 0;
        RECT rect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);
    void Paint(HDC hdc);
    void ComputeLayout();
    int Hit(POINT pt) const;
    void Notify(UINT code, const Button* button);
    void Redraw() { InvalidateRect(hwnd_, nullptr, FALSE); }
    int Scale(int v) const { return DpiScale(hwnd_, v); }

    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    HFONT iconFont_ = nullptr;
    const Palette* pal_ = nullptr;
    std::wstring archive_;
    std::vector<PathPart> parts_;
    std::vector<Button> buttons_;
    size_t first_ = 0;  // first part displayed
    int hot_ = -1;
    bool tracking_ = false;
};
