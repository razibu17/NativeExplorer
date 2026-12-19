#pragma once

#include "WorkQueue.h"

struct IconRequest {
    std::wstring path;
    std::wstring key;
};

// Result posted with WM_ICON_DONE (lParam). The receiver frees the object.
struct IconResult {
    std::wstring key;
    int icon = -1;         // index in the system image list, -1 = none
    bool dropped = false;  // request dropped (queue full): ask again later
};

// Reads the icons that belong to a single file (programs, shortcuts, .ico…) in the background.
// Reading one means opening the file, and antivirus programs check it first.
class IconLoader {
public:
    bool Start(HWND notify);
    void Stop() { queue_.Stop(); }
    void Request(IconRequest request);

private:
    HWND hwnd_ = nullptr;
    WorkQueue<IconRequest> queue_;
};
