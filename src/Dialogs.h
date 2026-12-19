#pragma once

#include "Theme.h"

// Helpers shared by the small secondary windows (hashes, archive progress, password).

// Marks a window so that the main message loop handles Tab, Enter and Esc in it and never applies
// the main window's shortcuts there.
void MarkAsDialog(HWND hwnd);
bool IsMarkedDialog(HWND hwnd);

// Dark or light look for the window and all its child controls.
void ThemeDialog(HWND hwnd, const Palette& pal);
// Same for a list in details view, with its header.
void ThemeDialogList(HWND list, const Palette& pal);
// NM_CUSTOMDRAW of a check box: themed ones ignore the text color, so they are drawn here in dark mode.
LRESULT DrawDialogCheckBox(const NMCUSTOMDRAW* cd, const Palette& pal, HFONT font);
// Colors of WM_CTLCOLOR* messages. Returns 0 if the message is something else.
LRESULT DialogColors(UINT msg, WPARAM wParam, const Palette& pal);

// Places the window in the middle of its owner, inside the monitor's work area.
void CenterOnOwner(HWND hwnd, HWND owner, int width, int height);
