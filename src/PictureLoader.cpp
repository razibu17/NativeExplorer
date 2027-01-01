#include "PictureLoader.h"

#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

namespace {

constexpr UINT kMaxSource = 65535;  // pixels per side

// How the camera was held (EXIF orientation).
WICBitmapTransformOptions Orientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(reader.Put())) || !reader) {
        return WICBitmapTransformRotate0;
    }
    PROPVARIANT v;
    PropVariantInit(&v);
    int value = 1;
    if (SUCCEEDED(reader->GetMetadataByName(L"System.Photo.Orientation", &v)) && v.vt == VT_UI2) {
        value = v.uiVal;
    }
    PropVariantClear(&v);
    int t = WICBitmapTransformRotate0;
    switch (value) {
    case 2:
        t = WICBitmapTransformFlipHorizontal;
        break;
    case 3:
        t = WICBitmapTransformRotate180;
        break;
    case 4:
        t = WICBitmapTransformFlipVertical;
        break;
    case 5:
        t = WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal;
        break;
    case 6:
        t = WICBitmapTransformRotate90;
        break;
    case 7:
        t = WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal;
        break;
    case 8:
        t = WICBitmapTransformRotate270;
        break;
    default:
        break;
    }
    return static_cast<WICBitmapTransformOptions>(t);
}

HBITMAP ToBitmap(IWICBitmapSource* source, unsigned maxSide, bool* opaque) {
    UINT w = 0;
    UINT h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0 || w > maxSide || h > maxSide) {
        return nullptr;
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = static_cast<LONG>(w);
    bi.bmiHeader.biHeight = -static_cast<LONG>(h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        return nullptr;
    }
    if (FAILED(source->CopyPixels(nullptr, w * 4, w * 4 * h, static_cast<BYTE*>(bits)))) {
        DeleteObject(bmp);
        return nullptr;
    }
    const auto* px = static_cast<const std::uint32_t*>(bits);
    *opaque = std::all_of(px, px + static_cast<size_t>(w) * h, [](std::uint32_t p) { return (p >> 24) == 0xFF; });
    return bmp;
}

// Reduces a picture to fit maxW x maxH, in the given format (premultiplied BGRA for GDI).
bool Convert(IWICImagingFactory* factory, IWICBitmapSource* source, unsigned maxW, unsigned maxH, REFWICPixelFormatGUID format,
             ComPtr<IWICFormatConverter>* out) {
    UINT w = 0;
    UINT h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0 || maxW == 0 || maxH == 0) {
        return false;
    }
    ComPtr<IWICBitmapScaler> scaler;
    if (w > maxW || h > maxH) {
        const double s = std::min(maxW / static_cast<double>(w), maxH / static_cast<double>(h));
        const UINT sw = std::max(1u, static_cast<UINT>(w * s));
        const UINT sh = std::max(1u, static_cast<UINT>(h * s));
        if (FAILED(factory->CreateBitmapScaler(scaler.Put())) || !scaler ||
            FAILED(scaler->Initialize(source, sw, sh, WICBitmapInterpolationModeFant))) {
            return false;
        }
        source = scaler.Get();
    }
    return SUCCEEDED(factory->CreateFormatConverter(out->Put())) && *out &&
           SUCCEEDED((*out)->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom));
}

bool Convert(IWICImagingFactory* factory, IWICBitmapSource* source, unsigned maxSide, ComPtr<IWICFormatConverter>* out) {
    return Convert(factory, source, maxSide, maxSide, GUID_WICPixelFormat32bppPBGRA, out);
}

}  // namespace

HBITMAP RenderPicture(IWICImagingFactory* factory, IWICBitmapSource* source, unsigned maxSide, bool* opaque) {
    ComPtr<IWICFormatConverter> conv;
    return Convert(factory, source, maxSide, &conv) ? ToBitmap(conv.Get(), maxSide, opaque) : nullptr;
}

bool WebpDecoderMissing() {
#ifdef _DEBUG
    if (GetEnvironmentVariableW(L"NE_TEST_NO_WEBP", nullptr, 0)) {
        return true;
    }
#endif
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) &&
           FAILED(factory->CreateDecoder(GUID_ContainerFormatWebp, nullptr, decoder.Put()));
}

bool IsPictureFile(const std::wstring& path) {
    static const wchar_t* kExt[] = {L".png", L".jpg",  L".jpeg", L".bmp", L".gif", L".tif",
                                    L".tiff", L".ico", L".webp", L".heic", L".jxr", L".dds"};
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    return std::any_of(std::begin(kExt), std::end(kExt), [&](const wchar_t* e) { return _wcsicmp(ext, e) == 0; });
}

HBITMAP LoadPicture(const std::wstring& path, unsigned maxSide, bool* opaque) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) ||
        !factory ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                  decoder.Put())) ||
        !decoder || FAILED(decoder->GetFrame(0, frame.Put())) || !frame || FAILED(frame->GetSize(&w, &h)) || w == 0 ||
        h == 0 || w > kMaxSource || h > kMaxSource) {
        return nullptr;
    }
    ComPtr<IWICFormatConverter> conv;
    if (!Convert(factory.Get(), frame.Get(), maxSide, &conv)) {
        return nullptr;
    }
    // HEIC decoders already give the picture the right way up.
    const auto turn = _wcsicmp(PathFindExtensionW(path.c_str()), L".heic") == 0 ? WICBitmapTransformRotate0
                                                                              : Orientation(frame.Get());
    if (turn != WICBitmapTransformRotate0) {
        // Turning reads the pixels in another order: from memory, not from the decoder.
        ComPtr<IWICBitmap> copy;
        ComPtr<IWICBitmapFlipRotator> rotator;
        if (SUCCEEDED(factory->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, copy.Put())) && copy &&
            SUCCEEDED(factory->CreateBitmapFlipRotator(rotator.Put())) && rotator &&
            SUCCEEDED(rotator->Initialize(copy.Get(), turn))) {
            return ToBitmap(rotator.Get(), maxSide, opaque);
        }
    }
    return ToBitmap(conv.Get(), maxSide, opaque);
}

bool DecodePicture(const void* data, size_t size, const std::wstring& extension, UINT maxWidth, UINT maxHeight,
                   UINT* width, UINT* height, std::vector<BYTE>* pixels) {
    *width = 0;
    *height = 0;
    pixels->clear();
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT w = 0;
    UINT h = 0;
    if (!data || size == 0 || size > MAXDWORD || maxWidth == 0 || maxHeight == 0 ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) ||
        !factory || FAILED(factory->CreateStream(stream.Put())) || !stream ||
        FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(data)), static_cast<DWORD>(size))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.Put())) ||
        !decoder || FAILED(decoder->GetFrame(0, frame.Put())) || !frame || FAILED(frame->GetSize(&w, &h)) || w == 0 ||
        h == 0 || w > kMaxSource || h > kMaxSource) {
        return false;
    }
    const auto turn = _wcsicmp(extension.c_str(), L".heic") == 0 ? WICBitmapTransformRotate0 : Orientation(frame.Get());
    const bool sideways = (turn & WICBitmapTransformRotate90) != 0;  // a quarter turn, one way or the other
    ComPtr<IWICFormatConverter> conv;
    if (!Convert(factory.Get(), frame.Get(), sideways ? maxHeight : maxWidth, sideways ? maxWidth : maxHeight,
                 GUID_WICPixelFormat32bppBGRA, &conv)) {
        return false;
    }
    IWICBitmapSource* result = conv.Get();
    ComPtr<IWICBitmap> copy;
    ComPtr<IWICBitmapFlipRotator> rotator;
    if (turn != WICBitmapTransformRotate0 &&
        SUCCEEDED(factory->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, copy.Put())) && copy &&
        SUCCEEDED(factory->CreateBitmapFlipRotator(rotator.Put())) && rotator &&
        SUCCEEDED(rotator->Initialize(copy.Get(), turn))) {
        result = rotator.Get();
    }
    if (FAILED(result->GetSize(&w, &h)) || w == 0 || h == 0 || w > maxWidth || h > maxHeight) {
        return false;
    }
    pixels->resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(result->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels->size()), pixels->data()))) {
        pixels->clear();
        return false;
    }
    *width = w;
    *height = h;
    return true;
}

bool PictureLoader::Start(HWND notify, UINT message) {
    return queue_.Start(1, [notify, message](const PictureRequest& request) {
        auto r = std::make_unique<PictureResult>();
        r->id = request.id;
        r->bitmap = LoadPicture(request.path, request.maxSide, &r->opaque);
        r->noDecoder = !r->bitmap && _wcsicmp(PathFindExtensionW(request.path.c_str()), L".webp") == 0 && WebpDecoderMissing();
        HBITMAP bitmap = r->bitmap;
        if (PostMessageW(notify, message, 0, reinterpret_cast<LPARAM>(r.get()))) {
            r.release();
        } else if (bitmap) {
            DeleteObject(bitmap);
        }
    });
}

void PictureLoader::Request(PictureRequest request) {
    queue_.RemoveIf([](const PictureRequest&) { return true; });
    queue_.Push(std::move(request));
}
