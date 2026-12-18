#pragma once

#include "Theme.h"

// Helpers shared by the small secondary windows (hashes, archive progress, password).

// Marks a window so that the main message loop handles Tab, Enter and Esc in it and never applies
// the main window's shortcuts there.
void MarkAsDialog(HWND hwnd);
bool IsMarkedDialog(HWND hwnd);

// Dark or light look for the window and all its child controls.
void ThemeDialog(HWND hwnd, const Palette& pal);
// Colors of WM_CTLCOLOR* messages. Returns 0 if the message is something else.
LRESULT DialogColors(UINT msg, WPARAM wParam, const Palette& pal);

// Places the window in the middle of its owner, inside the monitor's work area.
void CenterOnOwner(HWND hwnd, HWND owner, int width, int height);
