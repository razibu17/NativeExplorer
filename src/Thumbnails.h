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
    std::wstring archive;    // the picture is inside this archive (path: the archive, then its place in it)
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

class ArchivePictures;

// Generates thumbnails on a few threads. The Shell's thumbnail extractors
// run isolated out of process (Windows' default behavior). Pictures inside archives are decoded by the archive
// reader, in its sandbox (see ArchiveHost.h): one reader per pane, kept while its archive is shown.
class ThumbnailLoader {
public:
    ThumbnailLoader();
    ~ThumbnailLoader();
    bool Start(HWND notify);
    void Stop();
    void Request(ThumbRequest request);
    void Cancel(int pane);

private:
    HWND hwnd_ = nullptr;
    WorkQueue<ThumbRequest> queue_;
    std::unique_ptr<ArchivePictures> archives_[2];
};
