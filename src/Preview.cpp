#include "Preview.h"

#include "ShellOps.h"

#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

namespace {
constexpr wchar_t kPreviewClass[] = L"NativeExplorerPreview";
constexpr UINT kMaxImageSide = 2048;  // borne la mémoire allouée (8000x8000x4 = 256 Mo auparavant)
constexpr LONGLONG kMaxTextBytes = 512 * 1024;

bool GetPreviewClsid(const std::wstring& path, CLSID* clsid) {
    ComPtr<IQueryAssociations> assoc;
    if (FAILED(AssocCreate(CLSID_QueryAssociations, IID_IQueryAssociations, assoc.PutVoid())) || !assoc) {
        return false;
    }
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !ext[0]) {
        return false;
    }
    if (FAILED(assoc->Init(ASSOCF_INIT_DEFAULTTOSTAR, ext, nullptr, nullptr))) {
        return false;
    }
    wchar_t buf[80]{};
    DWORD cch = static_cast<DWORD>(std::size(buf));
    if (FAILED(assoc->GetString(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", buf,
                                &cch))) {
        return false;
    }
    return SUCCEEDED(CLSIDFromString(buf, clsid));
}

HBITMAP BitmapFromWic(IWICBitmapSource* source) {
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0 || w > kMaxImageSide || h > kMaxImageSide) {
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
        if (bmp) {
            DeleteObject(bmp);
        }
        return nullptr;
    }
    const UINT stride = w * 4;
    if (FAILED(source->CopyPixels(nullptr, stride, stride * h, static_cast<BYTE*>(bits)))) {
        DeleteObject(bmp);
        return nullptr;
    }
    return bmp;
}
}  // namespace

bool PreviewHost::Create(HWND parent, HINSTANCE instance, int ctrlId) {
    parent_ = parent;
    instance_ = instance;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PreviewHost::WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kPreviewClass;
        registered = RegisterClassExW(&wc) != 0;
    }

    hwnd_ = CreateWindowExW(0, kPreviewClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ctrlId)), instance, this);
    if (!hwnd_) {
        return false;
    }
    edit_ = CreateWindowExW(0, L"EDIT", L"",
                            WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL | WS_VSCROLL |
                                WS_HSCROLL,
                            0, 0, 0, 0, hwnd_, nullptr, instance, nullptr);
    SendMessageW(edit_, EM_SETLIMITTEXT, 0, 0);
    return true;
}

void PreviewHost::SetFont(HFONT font) {
    font_ = font;
    if (edit_) {
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
}

void PreviewHost::SetPalette(const Palette* pal) {
    pal_ = pal;
    if (pal_) {
        theme::ApplyControl(edit_, pal_->dark, L"Explorer", L"DarkMode_Explorer");
    }
    ApplyHandlerVisuals();
    InvalidateRect(hwnd_, nullptr, TRUE);
    if (edit_) {
        InvalidateRect(edit_, nullptr, TRUE);
    }
}

void PreviewHost::ApplyHandlerVisuals() {
    if (!handler_ || !pal_) {
        return;
    }
    ComPtr<IPreviewHandlerVisuals> visuals;
    if (SUCCEEDED(handler_->QueryInterface(IID_PPV_ARGS(visuals.Put()))) && visuals) {
        visuals->SetBackgroundColor(pal_->window);
        visuals->SetTextColor(pal_->text);
        if (font_) {
            LOGFONTW lf{};
            if (GetObjectW(font_, sizeof(lf), &lf)) {
                visuals->SetFont(&lf);
            }
        }
    }
}

void PreviewHost::Layout() {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (handler_) {
        RECT r = rc;
        handler_->SetRect(&r);
    }
    if (edit_ && IsWindowVisible(edit_)) {
        MoveWindow(edit_, 0, 0, rc.right, rc.bottom, TRUE);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewHost::Destroy() {
    UnloadHandler();
}

LRESULT CALLBACK PreviewHost::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PreviewHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<PreviewHost*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PreviewHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->Handle(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PreviewHost::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE:
        Layout();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        Paint(hdc, rc);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
        if (pal_) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, pal_->text);
            SetBkColor(hdc, pal_->window);
            return reinterpret_cast<LRESULT>(theme::Brush(pal_->window));
        }
        break;
    case WM_DESTROY:
        UnloadHandler();
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void PreviewHost::Paint(HDC hdc, const RECT& rc) {
    const COLORREF bg = pal_ ? pal_->window : GetSysColor(COLOR_WINDOW);
    const COLORREF fg = pal_ ? pal_->subtext : GetSysColor(COLOR_GRAYTEXT);
    FillRect(hdc, &rc, theme::Brush(bg));
    if (handler_ || (edit_ && IsWindowVisible(edit_))) {
        return;
    }
    if (bitmap_) {
        BITMAP bm{};
        GetObjectW(bitmap_, sizeof(bm), &bm);
        if (bm.bmWidth <= 0 || bm.bmHeight <= 0) {
            return;
        }
        const int margin = DpiScale(hwnd_, 8);
        const int availW = std::max(1, static_cast<int>(rc.right) - 2 * margin);
        const int availH = std::max(1, static_cast<int>(rc.bottom) - 2 * margin);
        double scale = std::min(availW / static_cast<double>(bm.bmWidth), availH / static_cast<double>(bm.bmHeight));
        scale = std::min(scale, 1.0);
        const int dw = std::max(1, static_cast<int>(bm.bmWidth * scale));
        const int dh = std::max(1, static_cast<int>(bm.bmHeight * scale));
        const int x = (rc.right - dw) / 2;
        const int y = (rc.bottom - dh) / 2;
        HDC mem = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(mem, bitmap_);
        // Pixels prémultipliés (PBGRA) : AlphaBlend gère la transparence des PNG/ICO.
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        SetStretchBltMode(hdc, HALFTONE);
        if (!GdiAlphaBlend(hdc, x, y, dw, dh, mem, 0, 0, bm.bmWidth, bm.bmHeight, bf)) {
            StretchBlt(hdc, x, y, dw, dh, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        }
        SelectObject(mem, old);
        DeleteDC(mem);
        return;
    }
    HGDIOBJ oldFont = font_ ? SelectObject(hdc, font_) : nullptr;
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    RECT text = rc;
    InflateRect(&text, -DpiScale(hwnd_, 12), -DpiScale(hwnd_, 12));
    RECT measure = text;
    DrawTextW(hdc, message_.c_str(), -1, &measure, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT |
                                                       DT_PATH_ELLIPSIS);
    const int h = measure.bottom - measure.top;
    text.top = std::max(text.top, (rc.bottom - h) / 2);
    DrawTextW(hdc, message_.c_str(), -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    if (oldFont) {
        SelectObject(hdc, oldFont);
    }
}

void PreviewHost::UnloadHandler() {
    if (handler_) {
        handler_->Unload();
        handler_->Release();
        handler_ = nullptr;
    }
    if (bitmap_) {
        DeleteObject(bitmap_);
        bitmap_ = nullptr;
    }
    if (edit_) {
        ShowWindow(edit_, SW_HIDE);
        SetWindowTextW(edit_, L"");
    }
}

void PreviewHost::Clear() {
    UnloadHandler();
    current_.clear();
    message_ = L"Sélectionnez un fichier pour l'aperçu";
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void PreviewHost::ShowPath(const std::wstring& path, bool isDir) {
    if (!path.empty() && EqualsPath(path, current_)) {
        return;
    }
    UnloadHandler();
    current_ = path;
    if (path.empty()) {
        message_ = L"Sélectionnez un fichier pour l'aperçu";
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    if (isDir) {
        message_ = FileNameOf(path) + L"\n\nDossier";
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    // Sécurité : pas de gestionnaire d'aperçu tiers pour les fichiers marqués "Internet"
    // (même politique que l'Explorateur, cf. fuites NTLM via le volet d'aperçu).
    const bool untrusted = IsFromInternetZone(path);
    if ((!untrusted && TryShellPreview(path)) || TryImage(path) || TryText(path)) {
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    message_ = untrusted ? L"Aperçu désactivé : fichier provenant d'Internet" : L"Pas d'aperçu pour ce type de fichier";
    InvalidateRect(hwnd_, nullptr, TRUE);
}

bool PreviewHost::TryShellPreview(const std::wstring& path) {
    CLSID clsid{};
    if (!GetPreviewClsid(path, &clsid)) {
        return false;
    }
    // Sécurité/stabilité : les gestionnaires d'aperçu analysent des fichiers non fiables.
    // Comme l'Explorateur, on les exécute hors processus (prevhost.exe) et jamais in-process :
    // un plantage ou une faille du gestionnaire ne compromet pas l'application.
    ComPtr<IPreviewHandler> handler;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(handler.Put()))) || !handler) {
        return false;
    }
    bool inited = false;
    ComPtr<IInitializeWithFile> withFile;
    if (SUCCEEDED(handler->QueryInterface(IID_PPV_ARGS(withFile.Put()))) && withFile) {
        inited = SUCCEEDED(withFile->Initialize(path.c_str(), STGM_READ));
    }
    if (!inited) {
        ComPtr<IInitializeWithStream> withStream;
        if (SUCCEEDED(handler->QueryInterface(IID_PPV_ARGS(withStream.Put()))) && withStream) {
            ComPtr<IStream> stream;
            if (SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr,
                                                 stream.Put())) &&
                stream) {
                inited = SUCCEEDED(withStream->Initialize(stream.Get(), STGM_READ));
            }
        }
    }
    if (!inited) {
        return false;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (FAILED(handler->SetWindow(hwnd_, &rc))) {
        return false;
    }
    handler_ = handler.Detach();
    ApplyHandlerVisuals();
    if (FAILED(handler_->DoPreview())) {
        handler_->Unload();
        handler_->Release();
        handler_ = nullptr;
        return false;
    }
    return true;
}

bool PreviewHost::TryImage(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !ext[0]) {
        return false;
    }
    static const wchar_t* kImageExt[] = {L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tif", L".tiff",
                                         L".ico", L".webp", L".heic", L".jxr", L".dds"};
    bool isImage = false;
    for (const wchar_t* e : kImageExt) {
        if (_wcsicmp(ext, e) == 0) {
            isImage = true;
            break;
        }
    }
    if (!isImage) {
        return false;
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) ||
        !factory) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                  decoder.Put())) ||
        !decoder) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.Put())) || !frame) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
        return false;
    }
    IWICBitmapSource* source = frame.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (w > kMaxImageSide || h > kMaxImageSide) {
        const double s = std::min(kMaxImageSide / static_cast<double>(w), kMaxImageSide / static_cast<double>(h));
        const UINT sw = std::max(1u, static_cast<UINT>(w * s));
        const UINT sh = std::max(1u, static_cast<UINT>(h * s));
        if (FAILED(factory->CreateBitmapScaler(scaler.Put())) || !scaler ||
            FAILED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeFant))) {
            return false;
        }
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(conv.Put())) || !conv) {
        return false;
    }
    if (FAILED(conv->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom))) {
        return false;
    }
    bitmap_ = BitmapFromWic(conv.Get());
    return bitmap_ != nullptr;
}

bool PreviewHost::TryText(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    static const wchar_t* kTextExt[] = {L".txt",  L".md",   L".log",  L".ini", L".json", L".xml",  L".csv",
                                        L".cpp",  L".h",    L".hpp",  L".c",   L".cs",   L".py",   L".js",
                                        L".ts",   L".css",  L".html", L".htm", L".rc",   L".cmake", L".yml",
                                        L".yaml", L".toml", L".ps1",  L".bat", L".cmd",  L".sh",   L".java",
                                        L".go",   L".rs",   L".sql",  L".tsx", L".jsx",  L".vcxproj", L".sln",
                                        L".gitignore", L".cfg", L".conf", L".manifest"};
    bool textExt = false;
    if (ext) {
        for (const wchar_t* e : kTextExt) {
            if (_wcsicmp(ext, e) == 0) {
                textExt = true;
                break;
            }
        }
    }
    if (!textExt) {
        return false;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return false;
    }
    if (size.QuadPart > kMaxTextBytes) {
        CloseHandle(file);
        message_ = L"Fichier trop volumineux pour l'aperçu texte";
        return true;  // le message sera affiché
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        return false;
    }
    bytes.resize(read);

    std::wstring text;
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        // UTF-16 LE avec BOM
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / sizeof(wchar_t));
    } else {
        size_t offset = 0;
        if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
            static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF) {
            offset = 3;
        }
        if (bytes.find('\0', offset) != std::string::npos) {
            message_ = L"Fichier binaire";
            return true;
        }
        const char* src = bytes.data() + offset;
        const int srcLen = static_cast<int>(bytes.size() - offset);
        UINT cp = CP_UTF8;
        int wide = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, src, srcLen, nullptr, 0);
        if (wide <= 0) {
            cp = CP_ACP;
            wide = MultiByteToWideChar(cp, 0, src, srcLen, nullptr, 0);
        }
        if (wide > 0) {
            text.resize(static_cast<size_t>(wide));
            MultiByteToWideChar(cp, 0, src, srcLen, text.data(), wide);
        }
    }
    // Le contrôle EDIT multiligne attend des fins de ligne CRLF.
    std::wstring normalized;
    normalized.reserve(text.size() + text.size() / 32);
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'\0') {
            break;
        }
        if (c == L'\n' && (i == 0 || text[i - 1] != L'\r')) {
            normalized += L'\r';
        }
        normalized += c;
    }
    SetWindowTextW(edit_, normalized.c_str());
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    MoveWindow(edit_, 0, 0, rc.right, rc.bottom, TRUE);
    ShowWindow(edit_, SW_SHOW);
    return true;
}
