#include "Hash.h"

#include "Dialogs.h"
#include "ShellOps.h"

#include <bcrypt.h>
#include <process.h>

#pragma comment(lib, "bcrypt.lib")

namespace {

constexpr DWORD kReadSize = 1 << 20;

struct Hasher {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    ~Hasher() {
        if (hash) {
            BCryptDestroyHash(hash);
        }
        if (alg) {
            BCryptCloseAlgorithmProvider(alg, 0);
        }
    }
    bool Open(const wchar_t* id) {
        return BCryptOpenAlgorithmProvider(&alg, id, nullptr, 0) >= 0 &&
               BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0;
    }
    bool Add(BYTE* data, DWORD size) { return BCryptHashData(hash, data, size, 0) >= 0; }
    bool Finish(size_t bytes, std::wstring* hex) {
        BYTE out[64]{};
        if (bytes > sizeof(out) || BCryptFinishHash(hash, out, static_cast<ULONG>(bytes), 0) < 0) {
            return false;
        }
        constexpr wchar_t kDigits[] = L"0123456789abcdef";
        for (size_t i = 0; i < bytes; ++i) {
            *hex += kDigits[out[i] >> 4];
            *hex += kDigits[out[i] & 15];
        }
        return true;
    }
};

}  // namespace

FileHashes HashFile(const std::wstring& path, const std::atomic<bool>& cancel,
                    const std::function<void(DWORD)>& onRead) {
    FileHashes r;
    r.path = path;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        r.error = GetLastError();
        return r;
    }
    Hasher h256;
    Hasher h512;
    if (!h256.Open(BCRYPT_SHA256_ALGORITHM) || !h512.Open(BCRYPT_SHA512_ALGORITHM)) {
        r.error = ERROR_INTERNAL_ERROR;
    }
    std::vector<BYTE> buf(kReadSize);
    while (r.error == ERROR_SUCCESS) {
        DWORD got = 0;
        if (cancel.load()) {
            r.error = ERROR_CANCELLED;
        } else if (!ReadFile(file, buf.data(), kReadSize, &got, nullptr)) {
            r.error = GetLastError();
        } else if (got == 0) {
            break;
        } else if (!h256.Add(buf.data(), got) || !h512.Add(buf.data(), got)) {
            r.error = ERROR_INTERNAL_ERROR;
        } else if (onRead) {
            onRead(got);
        }
    }
    CloseHandle(file);
    if (r.error == ERROR_SUCCESS && (!h256.Finish(32, &r.sha256) || !h512.Finish(64, &r.sha512))) {
        r.error = ERROR_INTERNAL_ERROR;
    }
    return r;
}

// =================================================================================================
// Results window
// =================================================================================================

namespace {

constexpr wchar_t kHashClass[] = L"NativeExplorerHash";
constexpr UINT WM_HASH_FILE = WM_APP + 1;  // lParam: FileHashes*
constexpr UINT WM_HASH_END = WM_APP + 2;
constexpr UINT_PTR kProgressTimer = 1;
enum : int { kIdText = 100, kIdProgress, kIdCopy256, kIdCopy512, kIdCopyAll };

// Shared by the window and its worker thread: whichever ends last frees it.
struct HashJob {
    std::atomic<bool> cancel{false};
    std::atomic<std::uint64_t> total{0};
    std::atomic<std::uint64_t> done{0};
    std::vector<std::wstring> files;
    HWND hwnd = nullptr;
};

unsigned __stdcall HashThread(void* p) {
    std::unique_ptr<std::shared_ptr<HashJob>> holder(static_cast<std::shared_ptr<HashJob>*>(p));
    HashJob& job = **holder;
    std::uint64_t total = 0;
    for (const auto& f : job.files) {
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (!job.cancel && GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &d)) {
            total += (static_cast<std::uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
        }
    }
    job.total = total;
    for (const auto& f : job.files) {
        if (job.cancel) {
            break;
        }
        auto r = std::make_unique<FileHashes>(HashFile(f, job.cancel, [&](DWORD n) { job.done += n; }));
        if (r->error != ERROR_CANCELLED &&
            PostMessageW(job.hwnd, WM_HASH_FILE, 0, reinterpret_cast<LPARAM>(r.get()))) {
            r.release();
        }
    }
    PostMessageW(job.hwnd, WM_HASH_END, 0, 0);
    return 0;
}

class HashWindow {
public:
    static void Open(HWND owner, HINSTANCE instance, std::vector<std::wstring> files, HFONT font, const Palette& pal) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = WndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = LoadAppIcon(instance, false);
            wc.hIconSm = LoadAppIcon(instance, true);
            wc.lpszClassName = kHashClass;
            registered = RegisterClassExW(&wc) != 0;
        }
        auto self = std::make_unique<HashWindow>();
        self->pal_ = pal;
        self->job_ = std::make_shared<HashJob>();
        self->job_->files = std::move(files);
        LOGFONTW lf{};
        GetObjectW(font, sizeof(lf), &lf);
        self->font_ = CreateFontIndirectW(&lf);  // own copy: the main window may replace its font
        wcscpy_s(lf.lfFaceName, L"Consolas");
        self->mono_ = CreateFontIndirectW(&lf);
        // From here on the window owns the object (deleted in WM_NCDESTROY).
        HashWindow* w = self.release();
        HWND hwnd = CreateWindowExW(0, kHashClass, T(S::HashTitle), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 0, 0,
                                    owner, nullptr, instance, w);
        if (!hwnd) {
            return;
        }
        const int unit = FontLineHeight(hwnd, w->font_);
        CenterOnOwner(hwnd, owner, unit * 68, unit * (w->job_->files.size() > 1 ? 26 : 17));
        ShowWindow(hwnd, SW_SHOW);
        SetFocus(GetDlgItem(hwnd, IDCANCEL));
        w->Start();
    }

    ~HashWindow() {
        DeleteObject(font_);
        DeleteObject(mono_);
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* self = static_cast<HashWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<HashWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        if (msg == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->job_->cancel = true;
            delete self;
            return 0;
        }
        return self->Handle(msg, wParam, lParam);
    }

    HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int id, HFONT font, DWORD ex = 0) {
        HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd_, GWLP_HINSTANCE)), nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        return h;
    }

    void CreateControls() {
        MarkAsDialog(hwnd_);
        text_ = Child(L"EDIT", L"",
                      WS_TABSTOP | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, kIdText, mono_);
        SendMessageW(text_, EM_SETLIMITTEXT, 0, 0);
        progress_ = Child(PROGRESS_CLASSW, L"", 0, kIdProgress, font_);
        SendMessageW(progress_, PBM_SETRANGE32, 0, 1000);
        const std::pair<int, S> buttons[] = {
            {kIdCopy256, S::HashCopy256}, {kIdCopy512, S::HashCopy512}, {kIdCopyAll, S::HashCopyAll}, {IDCANCEL, S::BtnCancel}};
        for (const auto& [id, label] : buttons) {
            Child(L"BUTTON", T(label), WS_TABSTOP | BS_PUSHBUTTON | (id == IDCANCEL ? 0 : WS_DISABLED), id, font_);
        }
        ThemeDialog(hwnd_, pal_);
    }

    void Layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int unit = FontLineHeight(hwnd_, font_);
        const int pad = unit / 2;
        const int btnH = unit + unit * 3 / 4;
        const int btnW = std::min(unit * 9, (static_cast<int>(rc.right) - pad * 5) / 4);
        const int top = rc.bottom - pad - btnH;
        int x = rc.right - pad - btnW;
        for (int id : {IDCANCEL + 0, +kIdCopyAll, +kIdCopy512, +kIdCopy256}) {
            MoveWindow(GetDlgItem(hwnd_, id), x, top, btnW, btnH, TRUE);
            x -= btnW + pad;
        }
        const int barH = running_ ? pad : 0;
        MoveWindow(progress_, pad, top - pad - barH, rc.right - pad * 2, barH, TRUE);
        MoveWindow(text_, pad, pad, rc.right - pad * 2, std::max(0, top - pad * 2 - barH - (running_ ? pad : 0)), TRUE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void Start() {
        job_->hwnd = hwnd_;
        auto* holder = new std::shared_ptr<HashJob>(job_);
        const uintptr_t th = _beginthreadex(nullptr, 0, HashThread, holder, 0, nullptr);
        if (!th) {
            delete holder;
            DestroyWindow(hwnd_);
            return;
        }
        CloseHandle(reinterpret_cast<HANDLE>(th));
        SetTimer(hwnd_, kProgressTimer, 100, nullptr);
    }

    void Append(const FileHashes& r) {
        std::wstring s;
        if (!results_.empty()) {
            s = L"\r\n";
        }
        s += r.path + L"\r\n";
        if (r.error == ERROR_SUCCESS) {
            s += L"SHA-256  " + r.sha256 + L"\r\nSHA-512  " + r.sha512 + L"\r\n";
        } else {
            s += Fmt(S::HashFailedFmt, SystemErrorText(r.error).c_str()) + L"\r\n";
        }
        const int end = GetWindowTextLengthW(text_);
        SendMessageW(text_, EM_SETSEL, static_cast<WPARAM>(end), end);
        SendMessageW(text_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(s.c_str()));
        if (results_.empty()) {
            SendMessageW(text_, EM_SETSEL, 0, 0);
            SendMessageW(text_, EM_SCROLLCARET, 0, 0);
        }
    }

    // One file: the bare hash. Several files: "<hash>  <name>" lines, as sha256sum writes them.
    std::wstring Lines(std::wstring FileHashes::* hash, bool withName) const {
        std::wstring s;
        for (const auto& r : results_) {
            if (r.error == ERROR_SUCCESS) {
                s += r.*hash + (withName ? L"  " + FileNameOf(r.path) + L"\r\n" : L"");
            }
        }
        return s;
    }

    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
        if (const LRESULT brush = DialogColors(msg, wParam, pal_)) {
            return brush;
        }
        switch (msg) {
        case WM_CREATE:
            CreateControls();
            return 0;
        case WM_SIZE:
            Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            const int unit = FontLineHeight(hwnd_, font_);
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = POINT{unit * 30, unit * 12};
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, theme::Brush(pal_.chrome));
            return 1;
        }
        case WM_TIMER: {
            const std::uint64_t total = job_->total;
            SendMessageW(progress_, PBM_SETPOS, total ? static_cast<WPARAM>(std::min<std::uint64_t>(1000, job_->done * 1000 / total)) : 0, 0);
            return 0;
        }
        case WM_HASH_FILE: {
            std::unique_ptr<FileHashes> r(reinterpret_cast<FileHashes*>(lParam));
            Append(*r);
            results_.push_back(std::move(*r));
            return 0;
        }
        case WM_HASH_END: {
            running_ = false;
            KillTimer(hwnd_, kProgressTimer);
            ShowWindow(progress_, SW_HIDE);
            const bool any = std::any_of(results_.begin(), results_.end(),
                                         [](const FileHashes& r) { return r.error == ERROR_SUCCESS; });
            for (int id : {+kIdCopy256, +kIdCopy512, +kIdCopyAll}) {
                EnableWindow(GetDlgItem(hwnd_, id), any);
            }
            SetDlgItemTextW(hwnd_, IDCANCEL, T(S::BtnClose));
            Layout();
            return 0;
        }
        case WM_COMMAND: {
            const bool several = results_.size() > 1;
            switch (LOWORD(wParam)) {
            case kIdCopy256:
                CopyTextToClipboard(hwnd_, Lines(&FileHashes::sha256, several));
                return 0;
            case kIdCopy512:
                CopyTextToClipboard(hwnd_, Lines(&FileHashes::sha512, several));
                return 0;
            case kIdCopyAll:
                CopyTextToClipboard(hwnd_, Lines(&FileHashes::sha256, true) + Lines(&FileHashes::sha512, true));
                return 0;
            case IDCANCEL:
                DestroyWindow(hwnd_);
                return 0;
            default:
                break;
            }
            break;
        }
        default:
            break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    HWND hwnd_ = nullptr;
    HWND text_ = nullptr;
    HWND progress_ = nullptr;
    HFONT font_ = nullptr;
    HFONT mono_ = nullptr;
    Palette pal_{};
    bool running_ = true;
    std::shared_ptr<HashJob> job_;
    std::vector<FileHashes> results_;
};

}  // namespace

void ShowHashWindow(HWND owner, HINSTANCE instance, std::vector<std::wstring> files, HFONT font, const Palette& pal) {
    if (!files.empty()) {
        HashWindow::Open(owner, instance, std::move(files), font, pal);
    }
}
