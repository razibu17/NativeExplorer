#pragma once

#include "WorkQueue.h"

struct IWICBitmapSource;
struct IWICImagingFactory;

struct PictureRequest {
    std::uint64_t id = 0;
    std::wstring path;
    unsigned maxSide = 0;
};

// Result posted with the message given to Start (lParam). The receiver frees the object and the bitmap.
struct PictureResult {
    std::uint64_t id = 0;
    HBITMAP bitmap = nullptr;  // premultiplied 32-bit DIB, the right way up; nullptr if it cannot be read
    bool opaque = false;
    bool noDecoder = false;    // WebP file, but Windows cannot read this format
};

bool IsPictureFile(const std::wstring& path);  // formats read by Windows' own decoders
// Reduced to maxSide, as a premultiplied 32-bit DIB.
HBITMAP RenderPicture(IWICImagingFactory* factory, IWICBitmapSource* source, unsigned maxSide, bool* opaque);
bool WebpDecoderMissing();  // it comes with the "WebP Image Extensions" of the Microsoft Store
HBITMAP LoadPicture(const std::wstring& path, unsigned maxSide, bool* opaque);
// A picture held in memory (from an archive), reduced to fit maxWidth x maxHeight and turned the right way up, as
// straight (not premultiplied) 32-bit BGRA rows, top-down. No GDI: usable in the archive reader's sandbox.
// extension: from the name of the picture (".heic" pictures are already turned by their decoder).
bool DecodePicture(const void* data, size_t size, const std::wstring& extension, UINT maxWidth, UINT maxHeight,
                   UINT* width, UINT* height, std::vector<BYTE>* pixels);

// Decodes pictures in the background, for the preview pane and the preview window.
class PictureLoader {
public:
    bool Start(HWND notify, UINT message);
    void Stop() { queue_.Stop(); }
    void Request(PictureRequest request);  // replaces the requests that have not started

private:
    WorkQueue<PictureRequest> queue_;
};
