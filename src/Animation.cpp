#include "Animation.h"

#include "MediaInfo.h"
#include "PictureLoader.h"
#include "VideoSource.h"

#include <wincodec.h>

namespace {

constexpr LONGLONG kMaxFile = 100ll << 20;
constexpr UINT kMaxSide = 65535;
constexpr ULONGLONG kMaxPixels = 50'000'000;
constexpr UINT kHiddenMs = 500;  // how often a hidden window checks whether it is visible again

unsigned ReadNumber(IWICMetadataQueryReader* reader, const wchar_t* name, unsigned otherwise) {
    PROPVARIANT v;
    PropVariantInit(&v);
    unsigned value = otherwise;
    if (reader && SUCCEEDED(reader->GetMetadataByName(name, &v))) {
        value = v.vt == VT_UI1 ? v.bVal : v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI4 ? v.ulVal : otherwise;
    }
    PropVariantClear(&v);
    return value;
}

// The whole file in memory, so that it can be renamed or deleted while it plays.
bool ReadAll(const std::wstring& path, std::vector<BYTE>* bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    DWORD read = 0;
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= kMaxFile;
    if (ok) {
        bytes->resize(static_cast<size_t>(size.QuadPart));
        ok = ReadFile(file, bytes->data(), static_cast<DWORD>(bytes->size()), &read, nullptr) && read == bytes->size();
    }
    CloseHandle(file);
    return ok;
}

// Number of times a GIF is played. Without the extension added by Netscape: once.
int GifRepeats(const std::vector<BYTE>& bytes) {
    static constexpr char kName[] = "NETSCAPE2.0\x03\x01";
    constexpr size_t kLength = std::size(kName) - 1;
    const auto at = std::search(bytes.begin(), bytes.end(), kName, kName + kLength,
                                [](BYTE a, char b) { return a == static_cast<BYTE>(b); });
    const size_t pos = static_cast<size_t>(at - bytes.begin()) + kLength;
    if (at == bytes.end() || pos + 2 > bytes.size()) {
        return 1;
    }
    const int again = bytes[pos] | (bytes[pos + 1] << 8);
    return again ? again + 1 : 0;
}

bool SizeAllowed(UINT w, UINT h) {
    return w > 0 && h > 0 && w <= kMaxSide && h <= kMaxSide && static_cast<ULONGLONG>(w) * h <= kMaxPixels;
}

double NowMs() {
    static const double perMs = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000;
    }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / perMs;
}

}  // namespace

bool MayBeAnimated(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    return _wcsicmp(ext, L".webp") == 0 || _wcsicmp(ext, L".gif") == 0;
}

bool AnimationsEnabled() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on != FALSE;
}

// --- GIF ------------------------------------------------------------------------------------------

void GifCanvas::Start(int width, int height) {
    width_ = width;
    height_ = height;
    pixels_.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    saved_.clear();
    last_ = {};
    disposal_ = 0;
}

void GifCanvas::Draw(const std::uint32_t* pixels, int x, int y, int width, int height, int disposal) {
    auto row = [this](int line) { return pixels_.data() + static_cast<size_t>(line) * static_cast<size_t>(width_); };
    if (disposal_ == Clear) {
        for (int line = last_.top; line < last_.bottom; ++line) {
            std::fill(row(line) + last_.left, row(line) + last_.right, 0u);
        }
    } else if (disposal_ == Restore && saved_.size() == pixels_.size()) {
        pixels_ = saved_;
    }
    if (disposal == Restore) {
        saved_ = pixels_;
    }
    const RECT canvas{0, 0, width_, height_};
    const RECT image{x, y, x + width, y + height};
    IntersectRect(&last_, &canvas, &image);
    disposal_ = disposal;
    for (int line = last_.top; line < last_.bottom; ++line) {
        const std::uint32_t* from = pixels + static_cast<size_t>(line - y) * static_cast<size_t>(width);
        std::uint32_t* to = row(line);
        for (int col = last_.left; col < last_.right; ++col) {
            if (from[col - x] >> 24) {
                to[col] = from[col - x];
            }
        }
    }
}

// --- Reader ---------------------------------------------------------------------------------------

struct AnimationReader::Data {
    std::unique_ptr<VideoFrames> video;  // if set, nothing else is used
    std::vector<BYTE> bytes;  // used by the stream: released after it
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    bool gif = false;
    UINT count = 0;
    UINT index = 0;
    int repeats = 0;
    int played = 0;
    UINT width = 0;
    UINT height = 0;
    unsigned maxSide = 0;
    GifCanvas canvas;
    std::vector<std::uint32_t> buffer;

    bool Open(const std::wstring& path);
    bool DrawGif(IWICBitmapFrameDecode* frame, IWICMetadataQueryReader* info);
    bool Next(AnimationImage* image);
};

bool AnimationReader::Data::Open(const std::wstring& path) {
    if (!ReadAll(path, &bytes) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) ||
        FAILED(factory->CreateStream(stream.Put())) ||
        FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.Put()))) {
        return false;
    }
    GUID format{};
    ComPtr<IWICBitmapFrameDecode> first;
    if (FAILED(decoder->GetContainerFormat(&format)) || FAILED(decoder->GetFrameCount(&count)) || count < 2 ||
        FAILED(decoder->GetFrame(0, first.Put())) || FAILED(first->GetSize(&width, &height))) {
        return false;
    }
    gif = format == GUID_ContainerFormatGif;
    if (!gif && format != GUID_ContainerFormatWebp) {
        return false;  // only these two have images that follow each other
    }
    ComPtr<IWICMetadataQueryReader> info;
    decoder->GetMetadataQueryReader(info.Put());
    if (gif) {
        const UINT w = ReadNumber(info.Get(), L"/logscrdesc/Width", 0);
        const UINT h = ReadNumber(info.Get(), L"/logscrdesc/Height", 0);
        if (w && h) {
            width = w;
            height = h;
        }
        repeats = GifRepeats(bytes);
    } else {
        repeats = static_cast<int>(ReadNumber(info.Get(), L"/ANIM/LoopCount", 0));
    }
    return SizeAllowed(width, height);
}

bool AnimationReader::Data::DrawGif(IWICBitmapFrameDecode* frame, IWICMetadataQueryReader* info) {
    UINT w = 0;
    UINT h = 0;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(frame->GetSize(&w, &h)) || !SizeAllowed(w, h) || FAILED(factory->CreateFormatConverter(converter.Put())) ||
        FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return false;
    }
    buffer.resize(static_cast<size_t>(w) * h);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, w * 4 * h, reinterpret_cast<BYTE*>(buffer.data())))) {
        return false;
    }
    if (index == 0) {
        canvas.Start(static_cast<int>(width), static_cast<int>(height));
    }
    canvas.Draw(buffer.data(), static_cast<int>(ReadNumber(info, L"/imgdesc/Left", 0)),
                static_cast<int>(ReadNumber(info, L"/imgdesc/Top", 0)), static_cast<int>(w), static_cast<int>(h),
                static_cast<int>(ReadNumber(info, L"/grctlext/Disposal", 0)));
    return true;
}

bool AnimationReader::Data::Next(AnimationImage* image) {
    if (index == count) {
        if (repeats && ++played >= repeats) {
            return false;
        }
        index = 0;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICMetadataQueryReader> info;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(decoder->GetFrame(index, frame.Put())) || FAILED(frame->GetSize(&w, &h)) || !SizeAllowed(w, h)) {
        return false;
    }
    frame->GetMetadataQueryReader(info.Put());
    image->ms = ReadNumber(info.Get(), gif ? L"/grctlext/Delay" : L"/ANMF/FrameDuration", 0) * (gif ? 10 : 1);
    if (image->ms <= 10) {
        image->ms = 100;  // like the browsers: files without a duration would play too fast
    }
    if (gif) {
        ComPtr<IWICBitmap> whole;
        if (!DrawGif(frame.Get(), info.Get()) ||
            FAILED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGRA, width * 4, width * 4 * height,
                                                   reinterpret_cast<BYTE*>(const_cast<std::uint32_t*>(canvas.Pixels().data())),
                                                   whole.Put()))) {
            return false;
        }
        image->bitmap = RenderPicture(factory.Get(), whole.Get(), maxSide, &image->opaque);
    } else {
        image->bitmap = RenderPicture(factory.Get(), frame.Get(), maxSide, &image->opaque);
    }
    ++index;
    image->last = index == count && repeats && played + 1 >= repeats;
    return image->bitmap != nullptr;
}

AnimationReader::AnimationReader() = default;
AnimationReader::~AnimationReader() = default;

bool AnimationReader::Open(const std::wstring& path, unsigned maxSide) {
    data_ = std::make_unique<Data>();
    data_->maxSide = std::max(1u, maxSide);
    bool ok = false;
    if (IsVideoFile(path)) {
        data_->video = std::make_unique<VideoFrames>();
        ok = data_->video->Open(path, data_->maxSide);
    } else {
        ok = data_->Open(path);
    }
    if (!ok) {
        data_.reset();
    }
    return data_ != nullptr;
}

void AnimationReader::Close() {
    data_.reset();
}

int AnimationReader::Count() const {
    return data_ ? static_cast<int>(data_->count) : 0;
}

int AnimationReader::Repeats() const {
    return data_ ? data_->repeats : 0;
}

bool AnimationReader::Next(AnimationImage* image) {
    return data_ && (data_->video ? data_->video->Next(image) : data_->Next(image));
}

// --- Player ---------------------------------------------------------------------------------------

struct AnimationPlayer::Result {
    Result() = default;
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    ~Result() {
        if (image.bitmap) {
            DeleteObject(image.bitmap);
        }
    }

    std::uint64_t id = 0;
    AnimationImage image;  // no bitmap: nothing to play, or damaged from here on
};

AnimationPlayer::~AnimationPlayer() {
    End();
}

void AnimationPlayer::Play(HWND hwnd, UINT message, UINT_PTR timer, const std::wstring& path, unsigned maxSide) {
    Stop();
    auto reader = std::make_shared<AnimationReader>();  // only used by the thread
    const bool started = queue_.Start(
        1,
        [hwnd, message, reader](const Job& job) {
            if (!job.id) {
                reader->Close();
                return;
            }
            auto r = std::make_unique<Result>();
            r->id = job.id;
            const bool open = job.path.empty() || reader->Open(job.path, job.maxSide);
            if (!open || !reader->Next(&r->image) || r->image.last) {
                reader->Close();
            }
            if (PostMessageW(hwnd, message, 0, reinterpret_cast<LPARAM>(r.get()))) {
                r.release();
            }
        },
        [reader] { reader->Close(); });
    if (started) {
        hwnd_ = hwnd;
        message_ = message;
        timer_ = timer;
        asked_ = 1;
        late_ = true;
        ended_ = false;
        // Most recent first: the request to close the previous file would come after this one, and close it too.
        queue_.RemoveIf([](const Job&) { return true; });
        queue_.Push({++id_, path, maxSide});
    }
}

void AnimationPlayer::Stop() {
    if (!hwnd_) {
        return;
    }
    KillTimer(hwnd_, timer_);
    hwnd_ = nullptr;
    ++id_;  // the images still to come are ignored
    if (current_.bitmap) {
        DeleteObject(current_.bitmap);
    }
    current_ = {};
    for (const AnimationImage& image : ready_) {
        DeleteObject(image.bitmap);
    }
    ready_.clear();
    asked_ = 0;
    due_ = 0;
    queue_.RemoveIf([](const Job&) { return true; });
    queue_.Push({});
}

void AnimationPlayer::End() {
    Stop();
    queue_.Stop();
}

bool AnimationPlayer::Advance() {
    if (ready_.empty()) {
        late_ = true;
        return false;
    }
    late_ = false;
    if (current_.bitmap) {
        DeleteObject(current_.bitmap);
    }
    current_ = ready_.front();
    ready_.pop_front();
    if (!current_.last) {
        // Counted from the end of the previous image, so that small delays do not add up.
        const double now = NowMs();
        due_ = (due_ > 0 && now < due_ + 100 ? due_ : now) + current_.ms;
        SetTimer(hwnd_, timer_, static_cast<UINT>(std::max(1.0, due_ - now)), nullptr);
    }
    for (; !ended_ && asked_ + static_cast<int>(ready_.size()) < 2; ++asked_) {
        queue_.Push({id_, {}, 0});
    }
    return true;
}

bool AnimationPlayer::OnImage(LPARAM lParam) {
    const std::unique_ptr<Result> r(reinterpret_cast<Result*>(lParam));
    if (!hwnd_ || r->id != id_) {
        return false;
    }
    --asked_;
    if (!r->image.bitmap) {
        ended_ = true;
        return false;
    }
    ended_ = ended_ || r->image.last;
    ready_.push_back(r->image);
    r->image.bitmap = nullptr;
    return late_ && Advance();
}

bool AnimationPlayer::OnTimer() {
    if (!hwnd_) {
        return false;
    }
    KillTimer(hwnd_, timer_);
    if (paused_ || !IsWindowVisible(hwnd_) || IsIconic(GetAncestor(hwnd_, GA_ROOT))) {
        due_ = 0;
        SetTimer(hwnd_, timer_, kHiddenMs, nullptr);
        return false;
    }
    return Advance();
}
