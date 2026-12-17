#pragma once

#include "Common.h"

enum class ThemeMode { System = 0, Light = 1, Dark = 2 };

struct Palette {
    bool dark = false;
    COLORREF window;      // background of lists / tree
    COLORREF chrome;      // window background (toolbar, inactive tabs, status bar)
    COLORREF text;
    COLORREF subtext;
    COLORREF border;
    COLORREF hover;
    COLORREF pressed;
    COLORREF accent;
    COLORREF accentText;
    COLORREF edit;        // background of edit boxes
};

namespace theme {

void Init();                              // loads the dark mode APIs (if available)
bool SystemPrefersDark();
bool Resolve(ThemeMode mode);             // true => dark
const Palette& Get(bool dark);

void SetAppDark(bool dark);               // context menus / popups
void AllowDarkForWindow(HWND hwnd, bool dark);
void ApplyTitleBar(HWND hwnd, bool dark);
void ApplyControl(HWND ctrl, bool dark, const wchar_t* lightClass, const wchar_t* darkClass);

// Draws the menu bar in dark mode (undocumented UAH messages). Returns true if handled.
bool HandleMenuBar(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, const Palette& pal, HFONT font,
                   LRESULT* result);

// Cache of solid brushes (no need to free them).
HBRUSH Brush(COLORREF color);

}  // namespace theme
