#pragma once

#include "Common.h"

struct Palette;

// Opens the folder synchronization window. The operation itself is run by the owner: the window sends it
// WM_SYNC_START (lParam: FileOpRequest*, owned by the receiver; returns TRUE if started), and the owner answers
// with WM_SYNC_DONE (wParam: files skipped because they changed, lParam: deletions not done).
void ShowSyncWindow(HWND owner, HINSTANCE instance, const std::wstring& left, const std::wstring& right, HFONT font,
                    const Palette& pal);
