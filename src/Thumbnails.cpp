#include "Thumbnails.h"

#include "ShellOps.h"

#include <process.h>

#include <deque>

namespace {

constexpr size_t kMaxQueue = 256;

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

// Recompose la vignette dans une cellule carrée size x size, centrée, en BGRA prémultiplié
// (format attendu par les listes d'images 32 bits).
HBITMAP ComposeCell(HBITMAP src, int size) {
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
    bi.bmiHeader.biHeight = -h;  // de haut en bas
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    const int lines = GetDIBits(screen, src, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    if (lines != h) {
        return nullptr;
    }

    // Alpha entièrement nul => image opaque (JPEG…). Sinon alpha "droit" à prémultiplier.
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

    // Mise à l'échelle (plus proche voisin) seulement si la vignette dépasse la cellule.
    int dw = w;
    int dh = h;
    if (w > size || h > size) {
        const double s = std::min(size / static_cast<double>(w), size / static_cast<double>(h));
        dw = std::max(1, static_cast<int>(w * s));
        dh = std::max(1, static_cast<int>(h * s));
    }

    BITMAPINFO out{};
    out.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    out.bmiHeader.biWidth = size;
    out.bmiHeader.biHeight = -size;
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
    std::fill(dst, dst + static_cast<size_t>(size) * static_cast<size_t>(size), 0u);
    const int ox = (size - dw) / 2;
    const int oy = (size - dh) / 2;
    for (int y = 0; y < dh; ++y) {
        const int sy = (dw == w && dh == h) ? y : std::min(h - 1, y * h / dh);
        for (int x = 0; x < dw; ++x) {
            const int sx = (dw == w && dh == h) ? x : std::min(w - 1, x * w / dw);
            dst[static_cast<size_t>(oy + y) * static_cast<size_t>(size) + static_cast<size_t>(ox + x)] =
                pixels[static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)];
        }
    }
    return cell;
}

HBITMAP MakeThumbnail(const ThumbRequest& r) {
    // Même politique que le volet d'aperçu : pour un fichier venu d'Internet, on ne laisse
    // analyser que les formats d'image courants (pas de PDF, documents Office, etc.).
    if (IsFromInternetZone(r.path) && !IsCommonImage(r.path)) {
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
    if (FAILED(factory->GetImage(SIZE{r.size, r.size}, flags, &src)) || !src) {
        return nullptr;
    }
    HBITMAP cell = ComposeCell(src, r.size);
    DeleteObject(src);
    return cell;
}

}  // namespace

struct ThumbnailLoader::State {
    HWND hwnd = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    std::deque<ThumbRequest> queue;
    bool stop = false;
};

namespace {

void PostResult(HWND hwnd, std::unique_ptr<ThumbResult> result) {
    HBITMAP bmp = result->bitmap;
    if (PostMessageW(hwnd, WM_THUMB_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
        result.release();
    } else if (bmp) {
        DeleteObject(bmp);  // fenêtre détruite
    }
}

}  // namespace

ThumbnailLoader::ThumbnailLoader() : state_(std::make_shared<State>()) {}

ThumbnailLoader::~ThumbnailLoader() {
    Stop();
}

bool ThumbnailLoader::Start(HWND notify) {
    if (thread_) {
        return true;
    }
    state_->hwnd = notify;
    // Le thread garde sa propre référence à l'état : il peut survivre brièvement à l'objet
    // si une extraction bloque (partage réseau) au moment de la fermeture.
    auto* arg = new std::shared_ptr<State>(state_);
    const uintptr_t th = _beginthreadex(
        nullptr, 0,
        [](void* p) -> unsigned {
            std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(p));
            State& s = **holder;
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            for (;;) {
                ThumbRequest req;
                AcquireSRWLockExclusive(&s.lock);
                while (s.queue.empty() && !s.stop) {
                    SleepConditionVariableSRW(&s.cv, &s.lock, INFINITE, 0);
                }
                if (s.stop) {
                    ReleaseSRWLockExclusive(&s.lock);
                    break;
                }
                req = std::move(s.queue.back());  // LIFO : les éléments affichés en dernier d'abord
                s.queue.pop_back();
                ReleaseSRWLockExclusive(&s.lock);

                auto result = std::make_unique<ThumbResult>();
                result->pane = req.pane;
                result->epoch = req.epoch;
                result->key = req.key;
                result->bitmap = MakeThumbnail(req);
                PostResult(s.hwnd, std::move(result));
            }
            if (SUCCEEDED(co)) {
                CoUninitialize();
            }
            return 0;
        },
        arg, 0, nullptr);
    if (!th) {
        delete arg;
        return false;
    }
    thread_ = reinterpret_cast<HANDLE>(th);
    return true;
}

void ThumbnailLoader::Stop() {
    if (!thread_) {
        return;
    }
    AcquireSRWLockExclusive(&state_->lock);
    state_->stop = true;
    state_->queue.clear();
    ReleaseSRWLockExclusive(&state_->lock);
    WakeAllConditionVariable(&state_->cv);
    WaitForSingleObject(thread_, 2000);
    CloseHandle(thread_);
    thread_ = nullptr;
}

void ThumbnailLoader::Request(ThumbRequest request) {
    std::unique_ptr<ThumbResult> dropped;
    AcquireSRWLockExclusive(&state_->lock);
    state_->queue.push_back(std::move(request));
    if (state_->queue.size() > kMaxQueue) {
        // Élément sorti de l'écran depuis longtemps : on le signale pour qu'il soit redemandé.
        dropped = std::make_unique<ThumbResult>();
        dropped->pane = state_->queue.front().pane;
        dropped->epoch = state_->queue.front().epoch;
        dropped->key = state_->queue.front().key;
        dropped->dropped = true;
        state_->queue.pop_front();
    }
    ReleaseSRWLockExclusive(&state_->lock);
    WakeConditionVariable(&state_->cv);
    if (dropped) {
        PostResult(state_->hwnd, std::move(dropped));
    }
}

void ThumbnailLoader::Cancel(int pane) {
    AcquireSRWLockExclusive(&state_->lock);
    auto& q = state_->queue;
    q.erase(std::remove_if(q.begin(), q.end(), [&](const ThumbRequest& r) { return r.pane == pane; }), q.end());
    ReleaseSRWLockExclusive(&state_->lock);
}
