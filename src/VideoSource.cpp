#include "VideoSource.h"

#include "MediaInfo.h"
#include "ShellOps.h"

#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace {

constexpr LONGLONG kMs = 10000;  // Media Foundation counts in units of 100 ns
constexpr LONGLONG kMinStep = 28 * kMs;
constexpr int kMaxSkipped = 30;
constexpr ULONGLONG kMaxPixels = 4096ull * 2304;
constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD kAllStreams = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);

// The DLLs are delay-loaded: they must be there before the first call.
bool PlayerInstalled() {
#ifdef _DEBUG
    if (GetEnvironmentVariableW(L"NE_TEST_NO_VIDEO", nullptr, 0)) {
        return false;
    }
#endif
    static const bool installed = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) &&
                                  LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return installed;
}

// A read-only file, shared for everything. The streams of Windows do not all allow deleting the file.
class FileStream : public IStream {
public:
    explicit FileStream(HANDLE file) : file_(file) {}

    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(ISequentialStream) || iid == __uuidof(IStream)) {
            *out = static_cast<IStream*>(this);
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

    IFACEMETHODIMP Read(void* to, ULONG size, ULONG* read) override {
        AcquireSRWLockExclusive(&lock_);
        DWORD done = 0;
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(position_);
        at.OffsetHigh = static_cast<DWORD>(position_ >> 32);
        const bool ok = ReadFile(file_, to, size, &done, &at) || GetLastError() == ERROR_HANDLE_EOF;
        position_ += done;
        ReleaseSRWLockExclusive(&lock_);
        if (read) {
            *read = done;
        }
        return !ok ? STG_E_READFAULT : done < size ? S_FALSE : S_OK;
    }
    IFACEMETHODIMP Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* position) override {
        LARGE_INTEGER size{};
        if (origin == STREAM_SEEK_END && !GetFileSizeEx(file_, &size)) {
            return STG_E_SEEKERROR;
        }
        AcquireSRWLockExclusive(&lock_);
        const LONGLONG from = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<LONGLONG>(position_) : size.QuadPart;
        const bool ok = from + move.QuadPart >= 0;
        if (ok) {
            position_ = static_cast<ULONGLONG>(from + move.QuadPart);
        }
        if (position) {
            position->QuadPart = position_;
        }
        ReleaseSRWLockExclusive(&lock_);
        return ok ? S_OK : STG_E_INVALIDFUNCTION;
    }
    IFACEMETHODIMP Stat(STATSTG* info, DWORD) override {
        *info = {};
        info->type = STGTY_STREAM;
        info->grfMode = STGM_READ | STGM_SHARE_DENY_NONE;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file_, &size)) {
            return STG_E_READFAULT;
        }
        info->cbSize.QuadPart = static_cast<ULONGLONG>(size.QuadPart);
        return S_OK;
    }
    IFACEMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    IFACEMETHODIMP Commit(DWORD) override { return S_OK; }
    IFACEMETHODIMP Revert() override { return E_NOTIMPL; }
    IFACEMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }

private:
    virtual ~FileStream() { CloseHandle(file_); }

    HANDLE file_;
    ULONGLONG position_ = 0;
    SRWLOCK lock_ = SRWLOCK_INIT;
    std::atomic<ULONG> refs_{1};
};

// The graphics card decodes and reduces the images: far cheaper for large videos. Without it, the processor does.
void UseGraphicsCard(IMFAttributes* options) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D10Multithread> threads;
    ComPtr<IMFDXGIDeviceManager> manager;
    UINT token = 0;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                    D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                    D3D11_SDK_VERSION, device.Put(), nullptr, nullptr)) &&
        SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(threads.Put()))) &&
        SUCCEEDED(MFCreateDXGIDeviceManager(&token, manager.Put()))) {
        threads->SetMultithreadProtected(TRUE);
        if (SUCCEEDED(manager->ResetDevice(device.Get(), token))) {
            options->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get());
        }
    }
}

LONGLONG Now() {
    LARGE_INTEGER t{};
    LARGE_INTEGER f{};
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return static_cast<LONGLONG>(static_cast<double>(t.QuadPart) * 1e7 / static_cast<double>(f.QuadPart));
}

}  // namespace

bool MediaFoundation::Start() {
    started_ = started_ || (PlayerInstalled() && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)));
    return started_;
}

void MediaFoundation::Stop() {
    if (started_) {
        MFShutdown();
        started_ = false;
    }
}

VideoState OpenVideo(const std::wstring& path, ComPtr<IMFByteStream>* stream) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return VideoState::Failed;
    }
    if (attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) {
        return VideoState::Online;
    }
    if (!IsCommonMediaFile(path) && IsFromInternetZone(path)) {
        return VideoState::NotAllowed;
    }
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return VideoState::Failed;
    }
    auto* shared = new FileStream(file);
    const HRESULT hr = MFCreateMFByteStreamOnStream(shared, stream->Put());
    shared->Release();
    if (FAILED(hr)) {
        return VideoState::Failed;
    }
    ComPtr<IMFAttributes> info;
    if (SUCCEEDED((*stream)->QueryInterface(IID_PPV_ARGS(info.Put())))) {
        info->SetString(MF_BYTESTREAM_ORIGIN_NAME, path.c_str());  // the extension helps to find the format
    }
    return VideoState::Ok;
}

// --- Images ---------------------------------------------------------------------------------------

struct VideoFrames::Data {
    MediaFoundation started;  // first: released last
    ComPtr<IMFByteStream> stream;
    ComPtr<IMFSourceReader> reader;
    UINT width = 0;  // of the images given
    UINT height = 0;
    LONG stride = 0;
    ComPtr<IMFSample> sample;  // next image
    LONGLONG time = 0;         // its time in the video
    LONGLONG clock = 0;        // time of the first image on the clock of the computer

    ~Data() {
        sample.Reset();
        reader.Reset();
        if (stream) {
            stream->Close();
        }
        stream.Reset();
    }

    bool Open(const std::wstring& path, unsigned maxSide);
    bool Start(unsigned maxSide, bool graphicsCard);
    bool ReadFormat();
    bool Read(ComPtr<IMFSample>* next, LONGLONG* when);
    bool Rewind();
    HBITMAP Draw();
};

bool VideoFrames::Data::Open(const std::wstring& path, unsigned maxSide) {
    if (!started.Start() || OpenVideo(path, &stream) != VideoState::Ok) {
        return false;
    }
    if (Start(maxSide, true)) {
        return true;
    }
    sample.Reset();
    reader.Reset();
    return SUCCEEDED(stream->SetCurrentPosition(0)) && Start(maxSide, false);
}

bool VideoFrames::Data::Start(unsigned maxSide, bool graphicsCard) {
    ComPtr<IMFAttributes> options;
    if (FAILED(MFCreateAttributes(options.Put(), 2)) ||
        FAILED(options->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE))) {
        return false;
    }
    if (graphicsCard) {
        UseGraphicsCard(options.Get());
    }
    if (FAILED(MFCreateSourceReaderFromByteStream(stream.Get(), options.Get(), reader.Put())) ||
        FAILED(reader->SetStreamSelection(kAllStreams, FALSE)) || FAILED(reader->SetStreamSelection(kVideo, TRUE))) {
        return false;
    }
    ComPtr<IMFMediaType> native;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(reader->GetNativeMediaType(kVideo, 0, native.Put())) ||
        FAILED(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &w, &h)) || !w || !h ||
        static_cast<ULONGLONG>(w) * h > kMaxPixels) {
        return false;
    }
    // Pixels that are not square: the image is given its real proportions.
    UINT32 px = 1;
    UINT32 py = 1;
    if (FAILED(MFGetAttributeRatio(native.Get(), MF_MT_PIXEL_ASPECT_RATIO, &px, &py)) || !px || !py) {
        px = py = 1;
    }
    double shownW = static_cast<double>(w) * px / py;
    double shownH = h;
    const UINT32 rotation = MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0);
    if (rotation == 90 || rotation == 270) {
        std::swap(shownW, shownH);  // the images come upright
    }
    const double scale = std::min(1.0, maxSide / std::max(shownW, shownH));
    // Even sizes: required by some formats.
    const UINT outW = std::max(2u, static_cast<UINT>(shownW * scale / 2 + 0.5) * 2);
    const UINT outH = std::max(2u, static_cast<UINT>(shownH * scale / 2 + 0.5) * 2);
    ComPtr<IMFMediaType> type;
    if (FAILED(MFCreateMediaType(type.Put())) || FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, outW, outH)) ||
        FAILED(MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) ||
        FAILED(reader->SetCurrentMediaType(kVideo, nullptr, type.Get())) || !ReadFormat()) {
        return false;
    }
    return Read(&sample, &time);
}

bool VideoFrames::Data::ReadFormat() {
    ComPtr<IMFMediaType> type;
    if (FAILED(reader->GetCurrentMediaType(kVideo, type.Put())) ||
        FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) || !width || !height ||
        static_cast<ULONGLONG>(width) * height > kMaxPixels) {
        return false;
    }
    UINT32 value = 0;
    stride = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &value)) ? static_cast<LONG>(value) : static_cast<LONG>(width * 4);
    return static_cast<UINT>(std::abs(stride)) >= width * 4;
}

// No sample at the end of the video. False on an error.
bool VideoFrames::Data::Read(ComPtr<IMFSample>* next, LONGLONG* when) {
    for (int i = 0; i < 1000; ++i) {  // some files give many empty answers; none should give only that
        DWORD flags = 0;
        if (FAILED(reader->ReadSample(kVideo, 0, nullptr, &flags, when, next->Put())) || (flags & MF_SOURCE_READERF_ERROR) ||
            ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !ReadFormat())) {
            return false;
        }
        if (*next || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            return true;
        }
    }
    return false;
}

bool VideoFrames::Data::Rewind() {
    PROPVARIANT start;
    PropVariantInit(&start);
    start.vt = VT_I8;
    start.hVal.QuadPart = 0;
    return SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, start)) && Read(&sample, &time) && sample;
}

HBITMAP VideoFrames::Data::Draw() {
    ComPtr<IMFMediaBuffer> buffer;
    if (!sample || FAILED(sample->ConvertToContiguousBuffer(buffer.Put()))) {
        return nullptr;
    }
    BYTE* bytes = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&bytes, nullptr, &length))) {
        return nullptr;
    }
    HBITMAP bitmap = nullptr;
    const size_t line = static_cast<size_t>(std::abs(stride));
    if (length >= line * (height - 1) + width * 4ull) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = static_cast<LONG>(width);
        bi.bmiHeader.biHeight = -static_cast<LONG>(height);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap) {
            auto* to = static_cast<std::uint32_t*>(bits);
            for (UINT y = 0; y < height; ++y) {
                // A negative stride: the last line comes first.
                const auto* from = reinterpret_cast<const std::uint32_t*>(bytes + line * (stride < 0 ? height - 1 - y : y));
                for (UINT x = 0; x < width; ++x) {
                    *to++ = from[x] | 0xFF000000;
                }
            }
        }
    }
    buffer->Unlock();
    return bitmap;
}

VideoFrames::VideoFrames() = default;
VideoFrames::~VideoFrames() = default;

bool VideoFrames::Open(const std::wstring& path, unsigned maxSide) {
    data_ = std::make_unique<Data>();
    if (!data_->Open(path, std::max(2u, maxSide)) || !data_->sample) {
        data_.reset();
    }
    return data_ != nullptr;
}

bool VideoFrames::Next(AnimationImage* image) {
    if (!data_) {
        return false;
    }
    Data& d = *data_;
    image->opaque = true;
    image->bitmap = d.Draw();
    if (!image->bitmap) {
        return false;
    }
    const LONGLONG shown = d.time;
    const LONGLONG now = Now();
    LONGLONG late = now - d.clock - shown;
    if (!d.clock || late > 1000 * kMs || late < -1000 * kMs) {
        d.clock = now - shown;  // first image, or playing again after a pause
        late = 0;
    }
    const LONGLONG wanted = shown + std::max(kMinStep, late);
    LONGLONG length = 0;
    d.sample->GetSampleDuration(&length);
    for (int skipped = 0; skipped < kMaxSkipped; ++skipped) {
        if (!d.Read(&d.sample, &d.time)) {
            DeleteObject(image->bitmap);
            image->bitmap = nullptr;
            return false;
        }
        if (!d.sample || d.time >= wanted) {
            break;
        }
    }
    if (d.sample) {
        image->ms = static_cast<unsigned>(std::clamp<LONGLONG>(d.time / kMs - shown / kMs, 1, 60000));
    } else {
        image->ms = static_cast<unsigned>(std::clamp<LONGLONG>(length / kMs, 30, 60000));
        d.clock = 0;
        image->last = !d.Rewind();  // cannot go back: the last image stays
    }
    return true;
}
