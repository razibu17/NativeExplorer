#include "Preview.h"

#include "MediaInfo.h"
#include "ShellOps.h"

#include <cstring>

namespace {
constexpr wchar_t kPreviewClass[] = L"NativeExplorerPreview";
constexpr UINT kPictureDone = WM_APP + 1;  // lParam: PictureResult*
constexpr UINT kAnimationImage = WM_APP + 2;
constexpr UINT kVideoEvent = WM_APP + 3;
constexpr UINT_PTR kTimerLoading = 1;
constexpr UINT_PTR kTimerAnimation = 2;
constexpr UINT_PTR kTimerVideo = 3;
constexpr UINT kVideoMs = 200;
constexpr unsigned kMaxAnimationSide = 1920;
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

void PreviewHost::SetFont(HFONT font, HFONT iconFont) {
    font_ = font;
    iconFont_ = iconFont;
    if (edit_) {
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    PlaceVideo();  // the controls follow the size of the text
}

void PreviewHost::SetPalette(const Palette* pal) {
    pal_ = pal;
    if (pal_) {
        theme::ApplyControl(edit_, pal_->dark, L"Explorer", L"DarkMode_Explorer");
    }
    ApplyHandlerVisuals();
    PlaceVideo();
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
    PlaceVideo();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewHost::Destroy() {
    UnloadHandler();
    pictures_.Stop();
    animation_.End();
    video_.End();
    current_.clear();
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
        // Drawn aside first: otherwise the background shows for a moment before a large picture.
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, std::max(1L, rc.right), std::max(1L, rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(mem, rc);
        BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case kPictureDone:
        OnPicture(lParam);
        return 0;
    case kAnimationImage:
        if (animation_.OnImage(lParam)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case kVideoEvent:
        OnVideo(wParam, lParam);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_CAPTURECHANGED:
        if (video_.Ready() && OnMouse(msg, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) {
            return 0;
        }
        break;
    case WM_TIMER:
        if (wParam == kTimerVideo) {
            UpdateVideo();
            return 0;
        }
        if (wParam == kTimerAnimation) {
            if (animation_.OnTimer()) {
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }
        if (wParam == kTimerLoading) {
            KillTimer(hwnd_, kTimerLoading);
            if (loading_) {
                message_ = T(S::Loading);
                InvalidateRect(hwnd_, nullptr, TRUE);
            }
            return 0;
        }
        break;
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
    if (video_.Ready()) {
        PaintControls(hdc);
        return;
    }
    const bool playing = animation_.Bitmap() != nullptr;
    if (const HBITMAP bitmap = playing ? animation_.Bitmap() : bitmap_) {
        BITMAP bm{};
        GetObjectW(bitmap, sizeof(bm), &bm);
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
        HGDIOBJ old = SelectObject(mem, bitmap);
        // Premultiplied pixels (PBGRA): AlphaBlend handles PNG/ICO transparency.
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
        if ((playing ? animation_.Opaque() : opaque_) || !GdiAlphaBlend(hdc, x, y, dw, dh, mem, 0, 0, bm.bmWidth, bm.bmHeight, bf)) {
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
    loading_ = false;
    animation_.Stop();
    if (video_.Active()) {
        KillTimer(hwnd_, kTimerVideo);
        video_.Close();
        if (dragging_) {
            dragging_ = false;
            ReleaseCapture();
        }
        hot_ = Part::None;
    }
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
    message_ = T(S::PreviewSelect);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void PreviewHost::ShowPath(const std::wstring& path, bool isDir) {
    if (!path.empty() && EqualsPath(path, current_)) {
        return;
    }
    UnloadHandler();
    current_ = path;
    if (path.empty()) {
        message_ = T(S::PreviewSelect);
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    if (isDir) {
        message_ = FileNameOf(path) + L"\n\n" + T(S::PreviewFolder);
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    ShowFile(path, false);
}

// videoTried: the player of Windows cannot play it; other previews can still show something.
void PreviewHost::ShowFile(const std::wstring& path, bool videoTried) {
    if (!videoTried && TryVideo(path)) {
        message_.clear();
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    // Security: no third-party preview handler for files marked "Internet"
    // (same policy as Explorer, cf. NTLM leaks through the preview pane).
    const bool untrusted = IsFromInternetZone(path);
    // Animated formats: shown here, where they can play.
    if ((!untrusted && !MayBeAnimated(path) && TryShellPreview(path)) || TryImage(path) || TryText(path)) {
        if (loading_) {
            message_.clear();
        }
        InvalidateRect(hwnd_, nullptr, TRUE);
        return;
    }
    message_ = untrusted ? T(S::PreviewInternet) : T(videoTried ? S::PreviewNoVideo : S::PreviewNone);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

bool PreviewHost::TryShellPreview(const std::wstring& path) {
    CLSID clsid{};
    if (!GetPreviewClsid(path, &clsid)) {
        return false;
    }
    // Security/stability: preview handlers parse untrusted files.
    // Like Explorer, they run out of process (prevhost.exe) and never in-process:
    // a crash or a vulnerability in the handler does not compromise the application.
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

// Decoded in the background: the answer comes with kPictureDone.
bool PreviewHost::TryImage(const std::wstring& path) {
    if (!IsPictureFile(path) || !pictures_.Start(hwnd_, kPictureDone)) {
        return false;
    }
    pictures_.Request({++pictureId_, path, maxSide_});
    loading_ = true;
    SetTimer(hwnd_, kTimerLoading, 200, nullptr);  // until then, nothing: most pictures are faster
    return true;
}

void PreviewHost::OnPicture(LPARAM lParam) {
    const std::unique_ptr<PictureResult> r(reinterpret_cast<PictureResult*>(lParam));
    if (!loading_ || r->id != pictureId_) {
        if (r->bitmap) {
            DeleteObject(r->bitmap);  // another file was selected in the meantime
        }
        return;
    }
    loading_ = false;
    KillTimer(hwnd_, kTimerLoading);
    bitmap_ = r->bitmap;
    opaque_ = r->opaque;
    message_ = T(r->noDecoder ? S::PreviewNoWebp : S::PreviewNone);
    if (bitmap_ && MayBeAnimated(current_) && AnimationsEnabled()) {
        animation_.Play(hwnd_, kAnimationImage, kTimerAnimation, current_, std::min(maxSide_, kMaxAnimationSide));
    }
    InvalidateRect(hwnd_, nullptr, TRUE);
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
        message_ = T(S::PreviewTooLarge);
        return true;  // the message will be shown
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
        // UTF-16 LE with BOM
        text.resize((bytes.size() - 2) / sizeof(wchar_t));  // a last odd byte is dropped
        std::memcpy(text.data(), bytes.data() + 2, text.size() * sizeof(wchar_t));
    } else {
        size_t offset = 0;
        if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
            static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF) {
            offset = 3;
        }
        if (bytes.find('\0', offset) != std::string::npos) {
            message_ = T(S::PreviewBinary);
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
    // The multiline EDIT control expects CRLF line endings.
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

// --- Video ----------------------------------------------------------------------------------------

namespace {

// Written like in the Length column.
MediaInfo Total(const VideoPlayer& video) {
    MediaInfo m;
    m.durationMs = static_cast<std::uint64_t>(video.Length() * 1000);
    return m;
}

}  // namespace

// Opened in the background: the answer comes with kVideoEvent.
bool PreviewHost::TryVideo(const std::wstring& path) {
    if (!IsVideoFile(path) || !video_.Open(hwnd_, instance_, kVideoEvent, path)) {
        return false;
    }
    stopped_ = !AnimationsEnabled();  // then, only on request
    loading_ = true;
    SetTimer(hwnd_, kTimerLoading, 400, nullptr);
    return true;
}

void PreviewHost::OnVideo(WPARAM wParam, LPARAM lParam) {
    switch (video_.OnMessage(wParam, lParam)) {
    case VideoPlayer::Change::Ready:
        loading_ = false;
        KillTimer(hwnd_, kTimerLoading);
        video_.Mute(!soundOn_);
        PlaceVideo();
        UpdateVideo();
        SetTimer(hwnd_, kTimerVideo, kVideoMs, nullptr);
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case VideoPlayer::Change::Failed: {
        const VideoState state = video_.State();
        const std::wstring path = current_;
        UnloadHandler();
        KillTimer(hwnd_, kTimerLoading);
        if (state == VideoState::NoPlayer || state == VideoState::Online) {
            message_ = T(state == VideoState::Online ? S::PreviewOnline : S::PreviewNoPlayer);
            InvalidateRect(hwnd_, nullptr, TRUE);
            break;
        }
        const HWND focus = GetFocus();
        ShowFile(path, true);
        if (focus && GetFocus() != focus && IsWindow(focus)) {
            SetFocus(focus);  // taken by some preview handlers
        }
        break;
    }
    case VideoPlayer::Change::Other:
        UpdateVideo();
        break;
    default:
        break;
    }
}

void PreviewHost::Suspend(bool suspend) {
    suspended_ = suspend;
    animation_.Pause(suspend);
    UpdateVideo();
}

void PreviewHost::UpdateVideo() {
    if (!video_.Ready()) {
        return;
    }
    const bool visible = IsWindowVisible(hwnd_) && !IsIconic(GetAncestor(hwnd_, GA_ROOT));
    video_.Play(visible && !suspended_ && !stopped_ && !dragging_);
    video_.Mute(!soundOn_);  // can be changed in the other preview
    if (visible) {
        const RECT bar = ControlsRect();
        InvalidateRect(hwnd_, &bar, FALSE);
    }
}

RECT PreviewHost::ControlsRect() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    rc.top = std::max(0L, rc.bottom - std::max(DpiScale(hwnd_, 32), FontLineHeight(hwnd_, font_) + DpiScale(hwnd_, 12)));
    return rc;
}

RECT PreviewHost::NoticeRect() const {
    RECT rc = ControlsRect();
    rc.bottom = rc.top;
    if (video_.NoSound()) {
        HDC hdc = GetDC(hwnd_);
        HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
        RECT text{0, 0, std::max(1L, rc.right - 2 * DpiScale(hwnd_, 8)), 0};
        DrawTextW(hdc, T(S::PreviewNoSound), -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        if (old) {
            SelectObject(hdc, old);
        }
        ReleaseDC(hwnd_, hdc);
        rc.top = std::max(0L, rc.bottom - text.bottom - 2 * DpiScale(hwnd_, 6));
    }
    return rc;
}

void PreviewHost::PlaceVideo() {
    if (!video_.Ready()) {
        return;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    rc.bottom = NoticeRect().top;
    const int margin = DpiScale(hwnd_, 8);
    const int availW = std::max(1, static_cast<int>(rc.right) - 2 * margin);
    const int availH = std::max(1, static_cast<int>(rc.bottom) - 2 * margin);
    const SIZE size = video_.Size();
    const double scale = std::min({availW / static_cast<double>(size.cx), availH / static_cast<double>(size.cy), 1.0});
    const int w = std::max(1, static_cast<int>(size.cx * scale + 0.5));
    const int h = std::max(1, static_cast<int>(size.cy * scale + 0.5));
    const int x = (rc.right - w) / 2;
    const int y = (rc.bottom - h) / 2;
    video_.Place({x, y, x + w, y + h}, pal_ ? pal_->window : GetSysColor(COLOR_WINDOW));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

RECT PreviewHost::PartRect(Part part) const {
    RECT rc = ControlsRect();
    const int side = rc.bottom - rc.top;
    if (part == Part::Play) {
        rc.right = rc.left + side;
    } else if (part == Part::Sound) {
        rc.left = rc.right - side;
    } else {
        rc.left += side + DpiScale(hwnd_, 6);
        rc.right -= side + DpiScale(hwnd_, 6);
        // The time is on the right of the bar, if there is enough room for both.
        HDC hdc = GetDC(hwnd_);
        HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
        const std::wstring text = FormatDuration(Total(video_));
        const std::wstring both = text + L" / " + text;
        SIZE size{};
        GetTextExtentPoint32W(hdc, both.c_str(), static_cast<int>(both.size()), &size);
        if (old) {
            SelectObject(hdc, old);
        }
        ReleaseDC(hwnd_, hdc);
        const int time = size.cx + DpiScale(hwnd_, 10);
        const bool room = rc.right - rc.left - time >= DpiScale(hwnd_, 40);
        if (part == Part::Bar) {
            rc.right = std::max(rc.left, rc.right - (room ? time : 0));
        } else {  // the time
            rc.left = room ? rc.right - time : rc.right;
        }
    }
    return rc;
}

PreviewHost::Part PreviewHost::PartAt(POINT pt) const {
    for (const Part part : {Part::Play, Part::Sound, Part::Bar}) {
        const RECT rc = PartRect(part);
        if (PtInRect(&rc, pt)) {
            const bool usable = part == Part::Bar ? video_.Length() > 0 : part != Part::Sound || !video_.NoSound();
            return usable ? part : Part::None;
        }
    }
    const RECT bar = ControlsRect();
    return pt.y >= 0 && pt.y < bar.top ? Part::Picture : Part::None;
}

void PreviewHost::PaintControls(HDC hdc) {
    if (!pal_) {
        return;
    }
    const RECT all = ControlsRect();
    FillRect(hdc, &all, theme::Brush(pal_->chrome));
    SetBkMode(hdc, TRANSPARENT);
    const bool noSound = video_.NoSound();
    if (noSound) {
        RECT notice = NoticeRect();
        InflateRect(&notice, -DpiScale(hwnd_, 8), -DpiScale(hwnd_, 6));
        HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
        SetTextColor(hdc, pal_->subtext);
        DrawTextW(hdc, T(S::PreviewNoSound), -1, &notice, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        if (old) {
            SelectObject(hdc, old);
        }
    }
    auto button = [&](Part part, const wchar_t* glyph, const wchar_t* text) {
        RECT rc = PartRect(part);
        if (hot_ == part) {
            RECT inner = rc;
            InflateRect(&inner, -DpiScale(hwnd_, 3), -DpiScale(hwnd_, 3));
            FillRect(hdc, &inner, theme::Brush(pal_->hover));
        }
        HGDIOBJ old = SelectObject(hdc, iconFont_ ? iconFont_ : font_);
        SetTextColor(hdc, part == Part::Sound && noSound ? pal_->border : pal_->text);
        DrawTextW(hdc, iconFont_ ? glyph : text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, old);
    };
    button(Part::Play, stopped_ ? L"\uE768" : L"\uE769", stopped_ ? L"\u25B6" : L"||");
    button(Part::Sound, soundOn_ && !noSound ? L"\uE767" : L"\uE74F", soundOn_ && !noSound ? L"\u266A" : L"\u00D7");

    const double length = video_.Length();
    const double position = std::clamp(dragging_ ? dragged_ : video_.Position(), 0.0, std::max(length, 0.0));
    const RECT bar = PartRect(Part::Bar);
    if (length > 0 && bar.right > bar.left) {
        const int thick = DpiScale(hwnd_, hot_ == Part::Bar || dragging_ ? 6 : 4);
        RECT line{bar.left, (bar.top + bar.bottom - thick) / 2, bar.right, (bar.top + bar.bottom + thick) / 2};
        FillRect(hdc, &line, theme::Brush(pal_->border));
        line.right = line.left + static_cast<int>((bar.right - bar.left) * (position / length));
        FillRect(hdc, &line, theme::Brush(pal_->accent));
        const int half = DpiScale(hwnd_, 2);
        RECT knob{line.right - half, line.top - half * 2, line.right + half, line.bottom + half * 2};
        FillRect(hdc, &knob, theme::Brush(pal_->accent));
    }
    RECT time = PartRect(Part::None);
    if (time.right > time.left) {
        std::wstring text = FormatSeconds(static_cast<unsigned long long>(length > 0 ? position : video_.Position()));
        if (length > 0) {
            text += L" / " + FormatDuration(Total(video_));
        }
        HGDIOBJ old = font_ ? SelectObject(hdc, font_) : nullptr;
        SetTextColor(hdc, pal_->text);
        DrawTextW(hdc, text.c_str(), -1, &time, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (old) {
            SelectObject(hdc, old);
        }
    }
}

void PreviewHost::DragPosition(int x, bool exact) {
    const RECT bar = PartRect(Part::Bar);
    const double part = static_cast<double>(x - bar.left) / std::max(1L, bar.right - bar.left);
    dragged_ = std::clamp(part, 0.0, 1.0) * video_.Length();
    video_.Seek(std::min(dragged_, std::max(0.0, video_.Length() - 0.05)), exact);  // at the very end, it would start again
}

bool PreviewHost::OnMouse(UINT msg, POINT pt) {
    const RECT bar = ControlsRect();
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const Part part = PartAt(pt);
        if (part == Part::Play || part == Part::Picture) {
            stopped_ = !stopped_;
        } else if (part == Part::Sound) {
            soundOn_ = !soundOn_;
        } else if (part == Part::Bar) {
            dragging_ = true;
            SetCapture(hwnd_);
            DragPosition(pt.x, false);
        } else {
            return false;
        }
        UpdateVideo();
        return true;
    }
    case WM_LBUTTONUP:
        if (!dragging_) {
            return false;
        }
        DragPosition(pt.x, true);
        dragging_ = false;
        ReleaseCapture();
        UpdateVideo();
        return true;
    case WM_CAPTURECHANGED:
        if (dragging_) {
            dragging_ = false;
            UpdateVideo();
        }
        return true;
    default: {
        const Part part = msg == WM_MOUSELEAVE ? Part::None : PartAt(pt);
        if (dragging_) {
            DragPosition(pt.x, false);
        } else if (part != hot_) {
            if (hot_ == Part::None) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&track);
            }
            hot_ = part;
        } else {
            return true;
        }
        InvalidateRect(hwnd_, &bar, FALSE);
        return true;
    }
    }
}
