#pragma once

#include "WorkQueue.h"

struct ThumbRequest {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring path;
    std::wstring key;
    int size = 0;
    bool isDir = false;
    bool natural = false;    // the shape of the picture, "size" pixels high at most, instead of a square
    bool cacheOnly = false;  // cloud files not present locally: no download
};

// Result posted with WM_THUMB_DONE (lParam). The receiver frees the object and the bitmap.
struct ThumbResult {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring key;
    HBITMAP bitmap = nullptr;  // premultiplied 32-bit DIB, or nullptr if there is no thumbnail
    bool natural = false;      // the request was for PhotoView
    bool dropped = false;      // request dropped (queue full): ask again later
};

// Generates thumbnails on a few threads. The Shell's thumbnail extractors
// run isolated out of process (Windows' default behavior).
class ThumbnailLoader {
public:
    bool Start(HWND notify);
    void Stop() { queue_.Stop(); }
    void Request(ThumbRequest request);
    void Cancel(int pane);

private:
    HWND hwnd_ = nullptr;
    WorkQueue<ThumbRequest> queue_;
};
