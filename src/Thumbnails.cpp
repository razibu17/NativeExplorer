#include "Thumbnails.h"

#include "ShellOps.h"

namespace {

constexpr int kThreads = 3;
constexpr int kNaturalWidth = 4;  // panoramas: at most this many times as wide as high

bool IsCommonImage(const std::wstring& path) {
    static const wchar_t* kExt[] = {L".jpg", L".jpeg", L".png", L".bmp", L".gif", L".tif", L".tiff", L".webp", L".heic"};
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    for (const wchar_t* e : kExt) {
        if (_wcsicmp(ext, e) == 0) {
            return true;
        }
    }
    return false;
}

// Windows makes the thumbnail of a folder from the first files in it. The rule for files from the Internet
// applies to them too, and a folder without pictures keeps its icon.
bool FolderThumbAllowed(const std::wstring& dir) {
    constexpr int kMaxEntries = 5000;
    constexpr int kMaxZoneChecks = 200;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(JoinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool picture = false;
    bool allowed = true;
    int entries = 0;
    int checks = 0;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN)) {
            allowed = false;  // would be downloaded
        } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        } else if (IsCommonImage(fd.cFileName)) {
            picture = true;
        } else if (IconMayContactServer(JoinPath(dir, fd.cFileName))) {
            allowed = false;  // desktop.ini can name the picture of the folder
        } else if (++checks > kMaxZoneChecks || IsFromInternetZone(JoinPath(dir, fd.cFileName))) {
            allowed = false;
        }
        allowed = allowed && ++entries <= kMaxEntries;
    } while (allowed && FindNextFileW(h, &fd));
    FindClose(h);
    return allowed && picture;
}

// Recomposes the thumbnail in a square size x size cell, centered, as premultiplied BGRA
// (the format expected by 32-bit image lists). natural: no cell, the bitmap has the shape of the picture.
HBITMAP ComposeCell(HBITMAP src, int size, bool natural) {
    BITMAP bm{};
    if (!GetObjectW(src, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 || bm.bmWidth > 4096 ||
        bm.bmHeight > 4096) {
        return nullptr;
    }
    const int w = bm.bmWidth;
    const int h = std::abs(bm.bmHeight);
    std::vector<std::uint32_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h));
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    const int lines = GetDIBits(screen, src, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    if (lines != h) {
        return nullptr;
    }

    // All-zero alpha => opaque image (JPEG…). Otherwise straight alpha to premultiply.
    bool anyAlpha = false;
    for (std::uint32_t px : pixels) {
        if (px >> 24) {
            anyAlpha = true;
            break;
        }
    }
    for (std::uint32_t& px : pixels) {
        if (!anyAlpha) {
            px |= 0xFF000000u;
        } else {
            const std::uint32_t a = px >> 24;
            const std::uint32_t r = ((px >> 16) & 0xFF) * a / 255;
            const std::uint32_t g = ((px >> 8) & 0xFF) * a / 255;
            const std::uint32_t b = (px & 0xFF) * a / 255;
            px = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }

    // Scaling only if the thumbnail exceeds the cell: each pixel is the average of those it replaces.
    int dw = w;
    int dh = h;
    const int maxW = natural ? size * kNaturalWidth : size;
    if (w > maxW || h > size) {
        const double s = std::min(maxW / static_cast<double>(w), size / static_cast<double>(h));
        dw = std::max(1, static_cast<int>(w * s));
        dh = std::max(1, static_cast<int>(h * s));
    }

    const int cellW = natural ? dw : size;
    const int cellH = natural ? dh : size;
    BITMAPINFO out{};
    out.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    out.bmiHeader.biWidth = cellW;
    out.bmiHeader.biHeight = -cellH;
    out.bmiHeader.biPlanes = 1;
    out.bmiHeader.biBitCount = 32;
    out.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP cell = CreateDIBSection(nullptr, &out, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!cell || !bits) {
        if (cell) {
            DeleteObject(cell);
        }
        return nullptr;
    }
    auto* dst = static_cast<std::uint32_t*>(bits);
    std::fill(dst, dst + static_cast<size_t>(cellW) * static_cast<size_t>(cellH), 0u);
    const int ox = (cellW - dw) / 2;
    const int oy = (cellH - dh) / 2;
    for (int y = 0; y < dh; ++y) {
        const int y0 = y * h / dh;
        const int y1 = std::max(y0 + 1, (y + 1) * h / dh);
        for (int x = 0; x < dw; ++x) {
            const int x0 = x * w / dw;
            const int x1 = std::max(x0 + 1, (x + 1) * w / dw);
            std::uint32_t sum[4]{};
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const std::uint32_t px = pixels[static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)];
                    for (int c = 0; c < 4; ++c) {
                        sum[c] += (px >> (8 * c)) & 0xFF;
                    }
                }
            }
            const std::uint32_t n = static_cast<std::uint32_t>((y1 - y0) * (x1 - x0));
            std::uint32_t out32 = 0;
            for (int c = 0; c < 4; ++c) {
                out32 |= ((sum[c] + n / 2) / n) << (8 * c);
            }
            dst[static_cast<size_t>(oy + y) * static_cast<size_t>(cellW) + static_cast<size_t>(ox + x)] = out32;
        }
    }
    return cell;
}

HBITMAP MakeThumbnail(const ThumbRequest& r) {
    // Same policy as the preview pane: for a file from the Internet, only common
    // image formats may be parsed (no PDF, Office documents, etc.).
    if (r.isDir ? !FolderThumbAllowed(r.path)
                : IconMayContactServer(r.path) || (IsFromInternetZone(r.path) && !IsCommonImage(r.path))) {
        return nullptr;
    }
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(r.path.c_str(), nullptr, IID_PPV_ARGS(factory.Put()))) || !factory) {
        return nullptr;
    }
    int flagBits = SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT;
    if (r.cacheOnly) {
        flagBits |= SIIGBF_INCACHEONLY;
    }
    const auto flags = static_cast<SIIGBF>(flagBits);
    HBITMAP src = nullptr;
    if (FAILED(factory->GetImage(SIZE{r.natural ? r.size * kNaturalWidth : r.size, r.size}, flags, &src)) || !src) {
        return nullptr;
    }
    HBITMAP cell = ComposeCell(src, r.size, r.natural);
    DeleteObject(src);
    return cell;
}

void PostResult(HWND hwnd, std::unique_ptr<ThumbResult> result) {
    HBITMAP bmp = result->bitmap;
    if (PostMessageW(hwnd, WM_THUMB_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
        result.release();
    } else if (bmp) {
        DeleteObject(bmp);  // window destroyed
    }
}

std::unique_ptr<ThumbResult> ResultOf(const ThumbRequest& request) {
    auto result = std::make_unique<ThumbResult>();
    result->pane = request.pane;
    result->epoch = request.epoch;
    result->key = request.key;
    result->natural = request.natural;
    return result;
}

}  // namespace

bool ThumbnailLoader::Start(HWND notify) {
    hwnd_ = notify;
    return queue_.Start(kThreads, [notify](const ThumbRequest& request) {
        auto result = ResultOf(request);
        result->bitmap = MakeThumbnail(request);
        PostResult(notify, std::move(result));
    });
}

void ThumbnailLoader::Request(ThumbRequest request) {
    if (const auto old = queue_.Push(std::move(request))) {
        // Item scrolled off screen long ago: report it so that it is requested again.
        auto dropped = ResultOf(*old);
        dropped->dropped = true;
        PostResult(hwnd_, std::move(dropped));
    }
}

void ThumbnailLoader::Cancel(int pane) {
    queue_.RemoveIf([pane](const ThumbRequest& r) { return r.pane == pane; });
}
