#pragma once

#include "Common.h"

struct ThumbRequest {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring path;
    std::wstring key;
    int size = 0;
    bool cacheOnly = false;  // cloud files not present locally: no download
};

// Result posted with WM_THUMB_DONE (lParam). The receiver frees the object and the bitmap.
struct ThumbResult {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring key;
    HBITMAP bitmap = nullptr;  // premultiplied 32-bit DIB of size x size, or nullptr if there is no thumbnail
    bool dropped = false;      // request dropped (queue full): ask again later
};

// Generates thumbnails on a dedicated thread. The Shell's thumbnail extractors
// run isolated out of process (Windows' default behavior).
class ThumbnailLoader {
public:
    ThumbnailLoader();
    ~ThumbnailLoader();
    ThumbnailLoader(const ThumbnailLoader&) = delete;
    ThumbnailLoader& operator=(const ThumbnailLoader&) = delete;

    bool Start(HWND notify);
    void Stop();
    void Request(ThumbRequest request);
    void Cancel(int pane);

private:
    struct State;
    std::shared_ptr<State> state_;
    HANDLE thread_ = nullptr;
};
