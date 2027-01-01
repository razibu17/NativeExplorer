#include "Thumbnails.h"

#include "ArchiveHost.h"
#include "PictureLoader.h"
#include "ShellOps.h"
#include "Tools.h"

#include <condition_variable>
#include <mutex>
#include <unordered_map>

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

// The cell of a picture decoded by the picture decoder (straight BGRA rows, top-down).
HBITMAP CellFromPixels(const DecodedPicture& picture, int size, bool natural) {
    if (picture.pixels.empty()) {
        return nullptr;
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = static_cast<LONG>(picture.width);
    bi.bmiHeader.biHeight = -static_cast<LONG>(picture.height);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP src = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!src || !bits) {
        if (src) {
            DeleteObject(src);
        }
        return nullptr;
    }
    memcpy(bits, picture.pixels.data(), picture.pixels.size());  // checked by PictureHostClient: width x height x 4
    HBITMAP cell = ComposeCell(src, size, natural);
    DeleteObject(src);
    return cell;
}

std::wstring LowerPath(std::wstring s) {
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

}  // namespace

// --- Pictures inside archives ----------------------------------------------------------------------------------

// One thread per pane. It keeps the reader of the archive shown and a picture decoder, asks the reader for pictures
// by small groups in the order of the archive (a "solid" archive is then decompressed only once), has the decoder
// turn them into pixels, and closes both after a minute without requests. A reader that stops (crash, time limit)
// is restarted twice without the picture it was on; then the archive keeps its icons.
class ArchivePictures {
public:
    explicit ArchivePictures(HWND notify) : state_(std::make_shared<State>()) {
        state_->notify = notify;
        auto* arg = new std::shared_ptr<State>(state_);
        thread_ = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, Run, arg, 0, nullptr));
        if (!thread_) {
            delete arg;
        }
    }
    ~ArchivePictures() { Stop(); }
    ArchivePictures(const ArchivePictures&) = delete;
    ArchivePictures& operator=(const ArchivePictures&) = delete;

    void Push(ThumbRequest request) {
        std::unique_ptr<ThumbResult> dropped;
        {
            const std::lock_guard<std::mutex> lock(state_->lock);
            state_->queue.push_back(std::move(request));
            if (state_->queue.size() > kMaxQueued) {
                // Scrolled off screen long ago: reported, to be asked again if it comes back.
                dropped = ResultOf(state_->queue.front());
                dropped->dropped = true;
                state_->queue.pop_front();
            }
        }
        state_->wake.notify_one();
        if (dropped) {
            PostResult(state_->notify, std::move(dropped));
        }
    }

    void Cancel() {
        const std::lock_guard<std::mutex> lock(state_->lock);
        state_->queue.clear();
    }

    void Stop() {
        if (!thread_) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(state_->lock);
            state_->stop = true;
            state_->queue.clear();
        }
        state_->progress.cancel = true;  // ends the reader at once
        state_->wake.notify_one();
        WaitForSingleObject(thread_, 5000);  // an archive on a share that does not answer: the thread ends later
        CloseHandle(thread_);
        thread_ = nullptr;
    }

private:
    static constexpr size_t kMaxQueued = 256;
    static constexpr size_t kBatch = 8;
    static constexpr DWORD kIdleMs = 60000;
    static constexpr int kRestarts = 2;

    struct State {
        HWND notify = nullptr;
        std::mutex lock;
        std::condition_variable wake;
        std::deque<ThumbRequest> queue;
        bool stop = false;
        ArcProgress progress;
    };

    struct Reader {
        std::wstring archive;
        std::unique_ptr<ArchiveHostClient> client;
        std::unique_ptr<PictureHostClient> decoder;  // one per archive: nothing remains from one to the next
        std::unordered_map<std::wstring, std::uint32_t> entries;  // lower-case place in the archive -> entry
        int restarts = 0;
        bool unusable = false;  // cannot be read (password, damaged, no 7-Zip…) or its reader keeps stopping

        void Open(ArcProgress& progress) {
            if (!decoder) {
                decoder = std::make_unique<PictureHostClient>(progress);
            }
            client = std::make_unique<ArchiveHostClient>(progress);
            if (!client->Open(DetectTools().sevenZipDll, archive, L"", 0).Ok()) {
                client.reset();
                unusable = true;
                return;
            }
            entries.clear();
            const auto& raw = client->Entries();
            for (size_t i = 0; i < raw.size(); ++i) {
                std::wstring safe;
                if (!raw[i].isDir && !raw[i].link && SafeEntryPath(raw[i].path, &safe)) {
                    entries.emplace(LowerPath(std::move(safe)), static_cast<std::uint32_t>(i));
                }
            }
        }
    };

    static unsigned __stdcall Run(void* arg) {
        const std::shared_ptr<State> state = *static_cast<std::shared_ptr<State>*>(arg);
        delete static_cast<std::shared_ptr<State>*>(arg);
        Reader reader;
        for (;;) {
            std::vector<ThumbRequest> batch;
            {
                std::unique_lock<std::mutex> lock(state->lock);
                const bool woken = state->wake.wait_for(lock, std::chrono::milliseconds(kIdleMs),
                                                        [&] { return state->stop || !state->queue.empty(); });
                if (state->stop) {
                    break;
                }
                if (!woken) {
                    reader = Reader();  // nothing to do for a while: the reader is closed
                    continue;
                }
                // The most recent request decides the archive and the size; the others of the same kind come along.
                const ThumbRequest& first = state->queue.back();
                const std::wstring archive = first.archive;
                const int size = first.size;
                const bool natural = first.natural;
                for (auto it = state->queue.end(); it != state->queue.begin() && batch.size() < kBatch;) {
                    --it;
                    if (EqualsPath(it->archive, archive) && it->size == size && it->natural == natural) {
                        batch.push_back(std::move(*it));
                        it = state->queue.erase(it);
                    }
                }
            }
            Serve(*state, reader, batch);
        }
        return 0;
    }

    static void Serve(State& state, Reader& reader, std::vector<ThumbRequest>& batch) {
        const ThumbRequest& first = batch.front();
        if (!EqualsPath(reader.archive, first.archive)) {
            reader = Reader();
            reader.archive = first.archive;
            reader.Open(state.progress);
        }
        // Entries asked for, in the order of the archive.
        std::vector<std::pair<std::uint32_t, size_t>> wanted;  // entry, request
        for (size_t k = 0; k < batch.size(); ++k) {
            const ThumbRequest& r = batch[k];
            const bool inside = r.path.size() > r.archive.size() + 1 && r.path[r.archive.size()] == L'\\' &&
                                EqualsPath(r.path.substr(0, r.archive.size()), r.archive);
            const auto found = inside && reader.client && IsPictureFile(r.path)
                                   ? reader.entries.find(LowerPath(r.path.substr(r.archive.size() + 1)))
                                   : reader.entries.end();
            if (found == reader.entries.end()) {
                PostResult(state.notify, ResultOf(r));  // no thumbnail: the icon stays
            } else {
                wanted.emplace_back(found->second, k);
            }
        }
        std::sort(wanted.begin(), wanted.end());
        std::vector<std::uint32_t> indices;
        for (const auto& [entry, k] : wanted) {
            if (indices.empty() || indices.back() != entry) {
                indices.push_back(entry);
            }
        }
        // The box of the pictures, within what one answer of the reader may hold.
        UINT w = static_cast<UINT>(std::clamp(first.natural ? first.size * kNaturalWidth : first.size, 1, 4096));
        UINT h = static_cast<UINT>(std::clamp(first.size, 1, 4096));
        while (w > kMaxPictureBox || h > kMaxPictureBox || static_cast<std::uint64_t>(w) * h > kMaxPicturePixels) {
            w = std::max(1u, w * 3 / 4);
            h = std::max(1u, h * 3 / 4);
        }
        size_t answered = 0;  // in "wanted"
        const auto answer = [&](std::uint32_t entry, const DecodedPicture* picture) {
            for (; answered < wanted.size() && wanted[answered].first <= entry; ++answered) {
                const ThumbRequest& r = batch[wanted[answered].second];
                auto result = ResultOf(r);
                if (picture && wanted[answered].first == entry) {
                    result->bitmap = CellFromPixels(*picture, r.size, r.natural);
                }
                PostResult(state.notify, std::move(result));
            }
        };
        const ArcError e =
            indices.empty() ? ArcError{} : reader.client->Fetch(indices, [&](std::uint32_t entry, std::vector<BYTE>& bytes) {
                DecodedPicture picture;
                const auto& name = reader.client->Entries()[entry].path;
                const bool decoded = reader.decoder->Decode(bytes, PathFindExtensionW(name.c_str()), w, h, &picture);
                answer(entry, decoded ? &picture : nullptr);
            });
        if (!e.Ok() && !state.progress.cancel) {
            if (answered < wanted.size()) {
                // The reader stopped on this picture: it is not tried again, the others are asked for again.
                const std::uint32_t bad = wanted[answered].first;
                answer(bad, nullptr);
                const std::lock_guard<std::mutex> lock(state.lock);
                for (size_t k = answered; k < wanted.size(); ++k) {
                    state.queue.push_back(batch[wanted[k].second]);
                }
                answered = wanted.size();
            }
            reader.client.reset();
            reader.entries.clear();
            if (++reader.restarts > kRestarts) {
                reader.unusable = true;
            } else {
                reader.Open(state.progress);
            }
        }
        answer(0xFFFFFFFF, nullptr);  // the others cannot be read
    }

    std::shared_ptr<State> state_;
    HANDLE thread_ = nullptr;
};

ThumbnailLoader::ThumbnailLoader() = default;
ThumbnailLoader::~ThumbnailLoader() = default;

bool ThumbnailLoader::Start(HWND notify) {
    hwnd_ = notify;
    for (auto& a : archives_) {
        if (!a) {
            a = std::make_unique<ArchivePictures>(notify);
        }
    }
    return queue_.Start(kThreads, [notify](const ThumbRequest& request) {
        auto result = ResultOf(request);
        result->bitmap = MakeThumbnail(request);
        PostResult(notify, std::move(result));
    });
}

void ThumbnailLoader::Stop() {
    queue_.Stop();
    for (auto& a : archives_) {
        if (a) {
            a->Stop();
        }
    }
}

void ThumbnailLoader::Request(ThumbRequest request) {
    if (!request.archive.empty()) {
        if (request.pane >= 0 && request.pane < 2 && archives_[request.pane]) {
            archives_[request.pane]->Push(std::move(request));
        }
        return;
    }
    if (const auto old = queue_.Push(std::move(request))) {
        // Item scrolled off screen long ago: report it so that it is requested again.
        auto dropped = ResultOf(*old);
        dropped->dropped = true;
        PostResult(hwnd_, std::move(dropped));
    }
}

void ThumbnailLoader::Cancel(int pane) {
    queue_.RemoveIf([pane](const ThumbRequest& r) { return r.pane == pane; });
    if (pane >= 0 && pane < 2 && archives_[pane]) {
        archives_[pane]->Cancel();
    }
}
