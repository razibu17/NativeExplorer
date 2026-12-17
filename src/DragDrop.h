#pragma once

#include "Common.h"

struct IFileDropHost {
    virtual ~IFileDropHost() = default;
    virtual HWND Window() const = 0;
    // Destination folder under the screen point (hovered subfolder or the pane's folder).
    // Also highlights the hovered item. Empty string => drop refused.
    virtual std::wstring DropDirectory(int pane, POINT screenPt) = 0;
    virtual void DropLeave(int pane) = 0;
    virtual void DropCompleted(int pane) = 0;
};

// Drop target that delegates to the IDropTarget of the target Shell folder: the Shell itself
// handles copy/move/link, Ctrl/Shift, the right-click menu, virtual files, etc.
IDropTarget* CreateFileDropTarget(IFileDropHost* host, int pane);

// Starts a drag from the list (drag image provided by the ListView).
HRESULT DoFileDragDrop(HWND sourceList, const std::vector<std::wstring>& paths, POINT screenPt, DWORD* effect);
