#include "VideoPlayer.h"

#include "SilentVideo.h"

#include <cmath>

#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>

namespace {

constexpr wchar_t kClass[] = L"NativeExplorerVideo";
constexpr WPARAM kOpened = 100'000;  // the other values are the events of the media engine
constexpr WPARAM kFailed = 200'000;  // + VideoState

// Events come on threads of Media Foundation: they are only passed on to the window.
class Notify : public IMFMediaEngineNotify {
public:
    Notify(HWND hwnd, UINT message, std::uint64_t id) : hwnd_(hwnd), message_(message), id_(id) {}

    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEngineNotify)) {
            *out = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG left = --refs_;
        if (!left) {
            delete this;
        }
        return left;
    }
    IFACEMETHODIMP EventNotify(DWORD event, DWORD_PTR param1, DWORD) override {
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE:
            SetEvent(reinterpret_cast<HANDLE>(param1));
            break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
        case MF_MEDIA_ENGINE_EVENT_SEEKED:
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            PostMessageW(hwnd_, message_, event, static_cast<LPARAM>(id_));
            break;
        default:
            break;
        }
        return S_OK;
    }

private:
    virtual ~Notify() = default;

    HWND hwnd_;
    UINT message_;
    std::uint64_t id_;
    std::atomic<ULONG> refs_{1};
};

LRESULT CALLBACK VideoProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;  // clicks are for the parent
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(hwnd, nullptr);  // drawn by the media engine
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

}  // namespace

// Belongs to the worker thread, except for what the lock protects.
struct VideoPlayer::Shared {
    MediaFoundation started;
    ComPtr<IMFByteStream> stream;
    ComPtr<IMFMediaSource> source;  // only for a video without its sound
    ComPtr<IMFMediaEngineEx> engine;

    SRWLOCK lock = SRWLOCK_INIT;
    ComPtr<IMFMediaEngineEx> opened;  // for the window
    std::uint64_t openedId = 0;

    void Give(IMFMediaEngineEx* value, std::uint64_t id) {
        ComPtr<IMFMediaEngineEx> old;
        AcquireSRWLockExclusive(&lock);
        old = std::move(opened);
        if (value) {
            value->AddRef();
            *opened.Put() = value;
        }
        openedId = id;
        ReleaseSRWLockExclusive(&lock);
    }

    void Close() {
        Give(nullptr, 0);
        if (engine) {
            engine->Shutdown();
        }
        engine.Reset();
        if (source) {
            source->Shutdown();
        }
        source.Reset();
        if (stream) {
            stream->Close();  // the file is free from here on
        }
        stream.Reset();
    }

    VideoState Open(const Job& job, HWND parent, UINT message) {
        if (!started.Start()) {
            return VideoState::NoPlayer;
        }
        const VideoState state = OpenVideo(job.path, &stream);
        if (state != VideoState::Ok) {
            return state;
        }
        ComPtr<IMFMediaEngineExtension> extension;
        if (job.silent && !OpenWithoutSound(stream.Get(), job.path, &source, &extension)) {
            return VideoState::Failed;
        }
        ComPtr<IMFMediaEngineClassFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put())))) {
            return VideoState::NoPlayer;
        }
        ComPtr<IMFAttributes> options;
        ComPtr<IMFMediaEngine> created;
        auto* notify = new Notify(parent, message, job.id);
        const bool ok = SUCCEEDED(MFCreateAttributes(options.Put(), 4)) &&
                        (!extension || SUCCEEDED(options->SetUnknown(MF_MEDIA_ENGINE_EXTENSION, extension.Get()))) &&
                        SUCCEEDED(options->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify)) &&
                        SUCCEEDED(options->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT64>(job.window))) &&
                        SUCCEEDED(options->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, 87)) &&  // DXGI_FORMAT_B8G8R8A8_UNORM
                        SUCCEEDED(factory->CreateInstance(0, options.Get(), created.Put())) &&
                        SUCCEEDED(created->QueryInterface(IID_PPV_ARGS(engine.Put())));
        notify->Release();
        if (!ok) {
            return VideoState::Failed;
        }
        engine->SetMuted(TRUE);  // until the window decides
        engine->SetLoop(TRUE);
        engine->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
        const BSTR name = SysAllocString(extension ? L"nativeexplorer://video" : job.path.c_str());
        const HRESULT hr = extension ? engine->SetSource(name) : engine->SetSourceFromByteStream(stream.Get(), name);
        SysFreeString(name);
        return SUCCEEDED(hr) ? VideoState::Ok : VideoState::Failed;
    }
};

VideoPlayer::VideoPlayer() = default;

VideoPlayer::~VideoPlayer() {
    End();
}

bool VideoPlayer::Open(HWND parent, HINSTANCE instance, UINT message, const std::wstring& path, bool withoutSound) {
    Close();
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = VideoProc;
        wc.hInstance = instance;
        wc.lpszClassName = kClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    if (!shared_) {
        auto shared = std::make_shared<Shared>();
        const bool started = queue_.Start(
            1,
            [shared, parent, message](const Job& job) {
                shared->Close();
                if (job.path.empty()) {
                    return;
                }
                const VideoState state = shared->Open(job, parent, message);
                if (state == VideoState::Ok) {
                    shared->Give(shared->engine.Get(), job.id);
                    PostMessageW(parent, message, kOpened, static_cast<LPARAM>(job.id));
                } else {
                    shared->Close();
                    PostMessageW(parent, message, kFailed + static_cast<WPARAM>(state), static_cast<LPARAM>(job.id));
                }
            },
            [shared] {
                shared->Close();
                shared->started.Stop();
            });
        if (!started) {
            return false;
        }
        shared_ = std::move(shared);
    }
    parent_ = parent;
    instance_ = instance;
    path_ = path;
    return Start(withoutSound);
}

bool VideoPlayer::Start(bool silent) {
    // A new window each time: the previous video can still be drawing in its own.
    window_ = CreateWindowExW(0, kClass, L"", WS_CHILD, 0, 0, 16, 16, parent_, nullptr, instance_, nullptr);
    if (!window_) {
        return false;
    }
    state_ = VideoState::Ok;
    silent_ = silent;
    queue_.RemoveIf([](const Job&) { return true; });  // the most recent is enough: it closes the previous one
    queue_.Push({++id_, path_, window_, silent});
    return true;
}

void VideoPlayer::Close() {
    if (!window_) {
        return;
    }
    ++id_;
    if (engine_) {
        engine_->SetMuted(TRUE);  // silence at once, even if closing takes time
        engine_->Pause();
    }
    engine_.Reset();
    queue_.RemoveIf([](const Job&) { return true; });
    queue_.Push({});
    DestroyWindow(window_);
    window_ = nullptr;
    ready_ = false;
    playing_ = false;
    size_ = {};
    length_ = 0;
    wanted_ = -1;
    silent_ = false;
}

void VideoPlayer::End() {
    Close();
    queue_.Stop();
    shared_.reset();
}

VideoPlayer::Change VideoPlayer::OnMessage(WPARAM wParam, LPARAM lParam) {
    if (!window_ || static_cast<std::uint64_t>(lParam) != id_) {
        return Change::None;  // previous video
    }
    if (wParam == MF_MEDIA_ENGINE_EVENT_ERROR && !ready_ && !silent_) {
        Close();  // perhaps only the sound: tries again without it
        if (Start(true)) {
            return Change::None;
        }
    }
    if (wParam >= kFailed || wParam == MF_MEDIA_ENGINE_EVENT_ERROR) {
        state_ = wParam >= kFailed ? static_cast<VideoState>(wParam - kFailed) : VideoState::Failed;
        return Change::Failed;
    }
    if (!engine_) {
        // Events can come before the answer of the thread: whichever is first takes the engine.
        AcquireSRWLockExclusive(&shared_->lock);
        if (shared_->openedId == id_) {
            engine_ = std::move(shared_->opened);
        }
        ReleaseSRWLockExclusive(&shared_->lock);
    }
    if (!engine_) {
        return Change::None;
    }
    if (wParam == MF_MEDIA_ENGINE_EVENT_SEEKED && wanted_ >= 0) {
        const double seconds = wanted_;
        wanted_ = -1;
        Seek(seconds, exact_);
    }
    if (!ready_ && engine_->GetReadyState() >= MF_MEDIA_ENGINE_READY_HAVE_METADATA) {
        DWORD w = 0;
        DWORD h = 0;
        DWORD ax = 0;
        DWORD ay = 0;
        if (!engine_->HasVideo() || FAILED(engine_->GetNativeVideoSize(&w, &h)) || !w || !h || w > 65535 || h > 65535) {
            state_ = VideoState::Failed;
            return Change::Failed;
        }
        if (SUCCEEDED(engine_->GetVideoAspectRatio(&ax, &ay)) && ax && ay) {
            w = std::max(1ul, static_cast<DWORD>(std::min(65535.0, static_cast<double>(h) * ax / ay + 0.5)));
        }
        size_ = {static_cast<LONG>(w), static_cast<LONG>(h)};
        const double length = engine_->GetDuration();
        length_ = std::isfinite(length) && length > 0 ? length : 0;
        ready_ = true;
        return Change::Ready;
    }
    return Change::Other;
}

void VideoPlayer::Place(const RECT& place, COLORREF background) {
    if (!window_ || !engine_) {
        return;
    }
    SetWindowPos(window_, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const RECT whole{0, 0, place.right - place.left, place.bottom - place.top};
    const MFARGB color{GetBValue(background), GetGValue(background), GetRValue(background), 255};
    engine_->UpdateVideoStream(nullptr, &whole, &color);
}

void VideoPlayer::Play(bool play) {
    if (engine_ && ready_ && play != playing_) {
        playing_ = play;
        play ? engine_->Play() : engine_->Pause();
    }
}

void VideoPlayer::Mute(bool mute) {
    if (engine_) {
        engine_->SetMuted(mute);
    }
}

bool VideoPlayer::Muted() const {
    return !engine_ || engine_->GetMuted();
}

double VideoPlayer::Position() const {
    return wanted_ >= 0 ? wanted_ : engine_ ? engine_->GetCurrentTime() : 0;
}

// While the mouse drags the position, only the latest place matters: the engine gets it when it is free.
void VideoPlayer::Seek(double seconds, bool exact) {
    if (!engine_ || !ready_) {
        return;
    }
    if (engine_->IsSeeking()) {
        wanted_ = seconds;
        exact_ = exact;
        return;
    }
    engine_->SetCurrentTimeEx(seconds, exact ? MF_MEDIA_ENGINE_SEEK_MODE_NORMAL : MF_MEDIA_ENGINE_SEEK_MODE_APPROXIMATE);
}
