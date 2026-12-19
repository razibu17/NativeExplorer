#pragma once

#include "RenamePlan.h"

struct Palette;

// Opens the batch rename window. As for the synchronization window, the owner runs the operation:
// it receives WM_SYNC_START and answers with WM_SYNC_DONE (wParam: items not renamed).
void ShowRenameWindow(HWND owner, HINSTANCE instance, std::vector<RenameEntry> entries, HFONT font, const Palette& pal);
