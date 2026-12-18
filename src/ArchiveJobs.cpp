#include "ArchiveJobs.h"

#include "Dialogs.h"
#include "FileOps.h"

#include <process.h>

void ClearSecret(std::wstring& secret) {
    if (!secret.empty()) {
        SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
    }
    secret.clear();
}

// =================================================================================================
// The work itself (no window)
// =================================================================================================

namespace {

std::vector<std::wstring> Children(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return out;
    }
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            out.push_back(JoinPath(dir, fd.cFileName));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

// "~NativeExplorer-1a2b3c4d": short, because the paths below it must stay under the length limits.
std::wstring TempName() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) {
        id.Data1 = GetTickCount();
    }
    wchar_t buf[40];
    swprintf_s(buf, L"~NativeExplorer-%08lx", id.Data1);
    return buf;
}

std::wstring FreeName(const std::wstring& dir, const std::wstring& base, const std::wstring& ext) {
    std::wstring path = JoinPath(dir, base + ext);
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && i < 10000; ++i) {
        path = JoinPath(dir, base + L" (" + std::to_wstring(i) + L")" + ext);
    }
    return path;
}

// Waits for an external program. Its own window shows the progress and the errors.
ArcStatus RunTool(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& workDir) {
    HANDLE process = nullptr;
    if (!StartProgram(exe, args, workDir, &process)) {
        return ArcStatus::Failed;
    }
    WaitForSingleObject(process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    if (code == 255) {
        return ArcStatus::Cancelled;  // 7-Zip and WinRAR: stopped by the user
    }
    return code <= 1 ? ArcStatus::Ok : ArcStatus::Failed;  // 1 = warning
}

ArcStatus ExtractWithTool(const ArcJobRequest& req, const std::wstring& archive, const std::wstring& dir) {
    if (req.tool == ArcTool::SevenZip) {
        return RunTool(req.programs.sevenZipGui, {L"x", L"-y", L"-o" + dir, L"--", archive}, dir);
    }
    return RunTool(req.programs.winRar, {L"x", L"-y", L"-cfg-", L"-op" + dir, L"--", archive}, dir);
}

void AddMessage(std::wstring* message, const std::wstring& line) {
    if (message->size() < 2000) {  // many archives: the first errors are enough
        *message += (message->empty() ? L"" : L"\n\n") + line;
    }
}

ArcError ExtractBuiltIn(const ArcJobRequest& req, const std::wstring& archive, const std::wstring& dir,
                        ArcProgress& progress, const AskPassword& ask, size_t* skipped) {
    std::wstring password;
    ArcError e;
    for (;;) {
        e = ExtractArchive(req.programs.sevenZipDll, archive, req.items, req.base, dir, password, progress, skipped);
        if (e.status != ArcStatus::Password) {
            break;
        }
        const bool wrong = !password.empty();
        ClearSecret(password);
        if (!ask || !ask(FileNameOf(archive), wrong, &password) || password.empty()) {
            progress.cancel = true;
            e = {ArcStatus::Cancelled, 0, {}};
            break;
        }
        RemoveTree(dir);  // whatever the failed attempt wrote
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    ClearSecret(password);
    return e;
}

void RunExtract(ArcJobResult& r, ArcProgress& progress, const AskPassword& ask,
                const std::function<void(const std::wstring&)>& onFile) {
    const ArcJobRequest& req = r.request;
    const bool open = req.kind == ArcJobKind::Open;
    std::wstring staging;
    if (open) {
        staging = NewArchiveTempDir();
    } else {
        staging = JoinPath(req.destDir, TempName());
        if (!CreateDirectoryW(staging.c_str(), nullptr)) {
            r.message = ArcError{ArcStatus::Failed, GetLastError(), req.destDir}.Text();
            return;
        }
        SetFileAttributesW(staging.c_str(), FILE_ATTRIBUTE_HIDDEN);
    }
    if (staging.empty()) {
        r.message = ArcError{ArcStatus::Failed, ERROR_CANNOT_MAKE, {}}.Text();
        return;
    }
    for (size_t i = 0; i < req.archives.size() && !progress.cancel; ++i) {
        const std::wstring& archive = req.archives[i];
        onFile(FileNameOf(archive));
        // One folder per archive, so that two archives holding the same names do not collide here:
        // the move then shows the conflict to the user.
        const std::wstring top = JoinPath(staging, std::to_wstring(i));
        std::wstring dir = top;
        CreateDirectoryW(top.c_str(), nullptr);
        if (req.ownFolder) {
            std::wstring name = ArchiveStem(FileNameOf(archive));
            while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) {
                name.pop_back();
            }
            dir = JoinPath(top, IsValidFileName(name) ? name : std::wstring(T(S::ArcDefaultName)));
            CreateDirectoryW(dir.c_str(), nullptr);
        }
        ArcError e;
        size_t skipped = 0;
        if (req.tool == ArcTool::BuiltIn) {
            e = ExtractBuiltIn(req, archive, dir, progress, ask, &skipped);
        } else {
            e.status = ExtractWithTool(req, archive, dir);
            // .tar.gz: the first pass may only give the .tar.
            const auto files = Children(dir);
            const std::wstring lower = [&] {
                std::wstring s = archive;
                CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
                return s;
            }();
            if (e.Ok() && files.size() == 1 && (lower.ends_with(L".tar.gz") || lower.ends_with(L".tgz")) &&
                _wcsicmp(PathFindExtensionW(files[0].c_str()), L".tar") == 0) {
                const std::wstring tar = JoinPath(staging, L"inner.tar");
                MoveFileW(files[0].c_str(), tar.c_str());
                e.status = ExtractWithTool(req, tar, dir);
                DeleteFileW(tar.c_str());
            }
            if (e.status == ArcStatus::Cancelled) {
                progress.cancel = true;
            }
        }
        if (!e.Ok()) {
            RemoveTree(top);
            if (e.status != ArcStatus::Cancelled) {
                AddMessage(&r.message, FileNameOf(archive) + L"\n" +
                                           (req.tool == ArcTool::BuiltIn ? e.Text() : std::wstring(T(S::ArcToolFailed))));
            }
            continue;
        }
        if (skipped > 0) {
            AddMessage(&r.message, FileNameOf(archive) + L"\n" + Fmt(S::ArcSkippedFmt, skipped));
        }
        CopyInternetMark(archive, dir);
        for (auto& c : Children(top)) {
            r.extracted.push_back(std::move(c));
        }
    }
    if (progress.cancel) {
        r.cancelled = true;
        r.message.clear();
        r.extracted.clear();
    }
    if (open) {
        if (r.extracted.size() == 1) {
            r.created = r.extracted[0];
            // Read-only: changes would be lost when the application exits.
            SetFileAttributesW(r.created.c_str(), GetFileAttributesW(r.created.c_str()) | FILE_ATTRIBUTE_READONLY);
        }
        r.extracted.clear();
        return;
    }
    if (r.extracted.empty()) {
        RemoveTree(staging);
    } else {
        r.stagingDir = staging;
    }
}

void RunCreate(ArcJobResult& r, ArcProgress& progress, const std::function<void(const std::wstring&)>& onFile) {
    const ArcJobRequest& req = r.request;
    const bool rar = req.tool == ArcTool::WinRar;
    const bool builtIn = req.tool == ArcTool::BuiltIn;
    std::wstring list;
    if (!builtIn) {
        list = WriteListFile(req.sources);
        if (list.empty()) {
            r.message = ArcError{ArcStatus::Failed, ERROR_CANNOT_MAKE, {}}.Text();
            return;
        }
    }
    if (req.kind == ArcJobKind::CreateDialog) {
        const ArcStatus s =
            rar ? RunTool(req.programs.winRar, {L"a", L"-ep1", L"-scfl", L"-iext", L"--", L".", L"@" + list}, req.destDir)
                : RunTool(req.programs.sevenZipGui,
                          {L"a", L"-ad", L"-saa", L"-scsUTF-8", L"-i@" + list, L"--", JoinPath(req.destDir, req.baseName)},
                          req.destDir);
        DeleteFileW(list.c_str());
        r.cancelled = s == ArcStatus::Cancelled;  // errors were shown by the program
        return;
    }

    const std::wstring temp = JoinPath(req.destDir, TempName() + req.extension);
    onFile(req.baseName + req.extension);
    if (builtIn) {
        const ArcError e = CreateArchive(req.programs.sevenZipDll, req.extension == L".7z" ? ArcFormat::SevenZip : ArcFormat::Zip,
                                         req.sources, temp, progress);
        r.cancelled = e.status == ArcStatus::Cancelled;
        if (!e.Ok() && !r.cancelled) {
            r.message = e.Text();
        }
        if (!e.Ok()) {
            return;
        }
    } else {
        std::vector<std::wstring> args = {L"a", L"-ep1", L"-scfl", L"-cfg-"};
        if (req.extension == L".zip") {
            args.push_back(L"-afzip");
        }
        args.insert(args.end(), {L"--", temp, L"@" + list});
        const ArcStatus s = RunTool(req.programs.winRar, args, req.destDir);
        DeleteFileW(list.c_str());
        if (s != ArcStatus::Ok || GetFileAttributesW(temp.c_str()) == INVALID_FILE_ATTRIBUTES) {
            DeleteFileW(temp.c_str());
            r.cancelled = s == ArcStatus::Cancelled;
            if (!r.cancelled) {
                r.message = T(S::ArcToolFailed);
            }
            return;
        }
    }
    // The name may have been taken in the meantime: never replace a file.
    for (int attempt = 0; attempt < 5; ++attempt) {
        const std::wstring final = FreeName(req.destDir, req.baseName, req.extension);
        if (MoveFileExW(temp.c_str(), final.c_str(), 0)) {
            r.created = final;
            SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, final.c_str(), nullptr);
            return;
        }
    }
    r.message = ArcError{ArcStatus::Failed, GetLastError(), temp}.Text();
}

}  // namespace

std::unique_ptr<ArcJobResult> RunArchiveJob(ArcJobRequest request, ArcProgress& progress, const AskPassword& ask,
                                            const std::function<void(const std::wstring&)>& onFile) {
    auto r = std::make_unique<ArcJobResult>();
    r->request = std::move(request);
    if (r->request.kind == ArcJobKind::Extract || r->request.kind == ArcJobKind::Open) {
        RunExtract(*r, progress, ask, onFile);
    } else {
        RunCreate(*r, progress, onFile);
    }
    return r;
}

// =================================================================================================
// Windows
// =================================================================================================

namespace {

constexpr UINT WM_JOB_FILE = WM_APP + 1;      // lParam: const std::wstring* (sent)
constexpr UINT WM_JOB_PASSWORD = WM_APP + 2;  // lParam: PasswordQuery* (sent)
constexpr UINT WM_JOB_DONE = WM_APP + 3;      // lParam: ArcJobResult* (posted)
constexpr UINT_PTR kShowTimer = 1;
constexpr UINT_PTR kProgressTimer = 2;

struct PasswordQuery {
    HINSTANCE instance = nullptr;
    const std::wstring* archive = nullptr;
    bool wrong = false;
    const Palette* pal = nullptr;
    std::wstring* password = nullptr;
};

INT_PTR CALLBACK PasswordProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* q = reinterpret_cast<PasswordQuery*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (q) {
        if (const LRESULT brush = DialogColors(msg, wParam, *q->pal)) {
            return brush;
        }
    }
    switch (msg) {
    case WM_INITDIALOG: {
        q = reinterpret_cast<PasswordQuery*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
        SetWindowTextW(hwnd, T(S::PwdTitle));
        SetDlgItemTextW(hwnd, IDC_PWD_TEXT, Fmt(S::PwdAskFmt, q->archive->c_str()).c_str());
        SetDlgItemTextW(hwnd, IDC_PWD_WRONG, q->wrong ? T(S::PwdWrong) : L"");
        SetDlgItemTextW(hwnd, IDOK, T(S::BtnOk));
        SetDlgItemTextW(hwnd, IDCANCEL, T(S::BtnCancel));
        SendDlgItemMessageW(hwnd, IDC_PWD_EDIT, EM_SETLIMITTEXT, 1000, 0);
        ThemeDialog(hwnd, *q->pal);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK && q) {
            HWND edit = GetDlgItem(hwnd, IDC_PWD_EDIT);
            std::wstring text(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
            const int n = GetWindowTextW(edit, text.data(), static_cast<int>(text.size()));
            if (n == 0) {
                MessageBeep(MB_OK);
                return TRUE;
            }
            q->password->assign(text, 0, static_cast<size_t>(n));
            ClearSecret(text);
            SetWindowTextW(edit, L"");
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

struct JobWindow {
    HWND hwnd = nullptr;
    HWND owner = nullptr;
    HINSTANCE instance = nullptr;
    Palette pal{};
    ArcJobRequest request;  // moved to the thread when it starts
    bool creating = false;
    ArcProgress progress;
};

unsigned __stdcall JobThread(void* p) {
    auto* w = static_cast<JobWindow*>(p);  // lives until WM_JOB_DONE
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HWND hwnd = w->hwnd;
    auto ask = [hwnd](const std::wstring& archive, bool wrong, std::wstring* password) {
        PasswordQuery q;
        q.archive = &archive;
        q.wrong = wrong;
        q.password = password;
        return SendMessageW(hwnd, WM_JOB_PASSWORD, 0, reinterpret_cast<LPARAM>(&q)) == IDOK;
    };
    auto onFile = [hwnd](const std::wstring& name) { SendMessageW(hwnd, WM_JOB_FILE, 0, reinterpret_cast<LPARAM>(&name)); };
    auto result = RunArchiveJob(std::move(w->request), w->progress, ask, onFile);
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    // The main window, and this one with it, is never destroyed while a job is running.
    if (PostMessageW(hwnd, WM_JOB_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
        result.release();
    }
    return 0;
}

INT_PTR CALLBACK JobProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* w = reinterpret_cast<JobWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (w) {
        if (const LRESULT brush = DialogColors(msg, wParam, w->pal)) {
            return brush;
        }
    }
    switch (msg) {
    case WM_INITDIALOG:
        w = reinterpret_cast<JobWindow*>(lParam);
        w->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
        MarkAsDialog(hwnd);
        SetWindowTextW(hwnd, T(S::ArcMenu));
        SetDlgItemTextW(hwnd, IDCANCEL, T(S::BtnCancel));
        SendDlgItemMessageW(hwnd, IDC_JOB_BAR, PBM_SETRANGE32, 0, 1000);
        ThemeDialog(hwnd, w->pal);
        return TRUE;
    case WM_TIMER:
        if (wParam == kShowTimer) {
            KillTimer(hwnd, kShowTimer);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            SetTimer(hwnd, kProgressTimer, 100, nullptr);
        } else if (w) {
            const std::uint64_t total = w->progress.total;
            const std::uint64_t done = std::min(w->progress.done.load(), total);
            SendDlgItemMessageW(hwnd, IDC_JOB_BAR, PBM_SETPOS,
                                total ? static_cast<WPARAM>(static_cast<double>(done) / static_cast<double>(total) * 1000) : 0, 0);
        }
        return TRUE;
    case WM_JOB_FILE:
        SetDlgItemTextW(hwnd, IDC_JOB_TEXT,
                        Fmt(w->creating ? S::ArcJobCreateFmt : S::ArcJobExtractFmt,
                            reinterpret_cast<const std::wstring*>(lParam)->c_str())
                            .c_str());
        return TRUE;
    case WM_JOB_PASSWORD: {
        auto* q = reinterpret_cast<PasswordQuery*>(lParam);
        const bool ok = PromptPassword(w->owner, w->instance, *q->archive, q->wrong, w->pal, q->password);
        SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, ok ? IDOK : IDCANCEL);
        return TRUE;
    }
    case WM_JOB_DONE: {
        HWND owner = w->owner;
        DestroyWindow(hwnd);
        if (!PostMessageW(owner, WM_ARCHIVE_DONE, 0, lParam)) {
            delete reinterpret_cast<ArcJobResult*>(lParam);
        }
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL && w) {  // button, Esc or close box
            w->progress.cancel = true;
            EnableWindow(GetDlgItem(hwnd, IDCANCEL), FALSE);
            SetDlgItemTextW(hwnd, IDC_JOB_TEXT, T(S::ArcJobCancelling));
        }
        return TRUE;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete w;
        return TRUE;
    default:
        return FALSE;
    }
}

}  // namespace

bool PromptPassword(HWND owner, HINSTANCE instance, const std::wstring& archive, bool wrong, const Palette& pal,
                    std::wstring* password) {
    PasswordQuery q;
    q.archive = &archive;
    q.wrong = wrong;
    q.pal = &pal;
    q.password = password;
    return DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PASSWORD), owner, PasswordProc, reinterpret_cast<LPARAM>(&q)) ==
           IDOK;
}

bool StartArchiveJob(HWND owner, HINSTANCE instance, ArcJobRequest request, const Palette& pal) {
    auto* w = new JobWindow();
    w->owner = owner;
    w->instance = instance;
    w->pal = pal;
    const bool builtIn = request.tool == ArcTool::BuiltIn;
    w->creating = request.kind == ArcJobKind::Create;
    w->request = std::move(request);
    HWND hwnd = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_ARCHIVE_JOB), owner, JobProc, reinterpret_cast<LPARAM>(w));
    if (!hwnd) {
        if (!w->hwnd) {
            delete w;  // otherwise already deleted with the window
        }
        return false;
    }
    const uintptr_t th = _beginthreadex(nullptr, 0, JobThread, w, 0, nullptr);
    if (!th) {
        DestroyWindow(hwnd);
        return false;
    }
    CloseHandle(reinterpret_cast<HANDLE>(th));
    if (builtIn) {
        SetTimer(hwnd, kShowTimer, 500, nullptr);  // short jobs show nothing; external programs have their own window
    }
    return true;
}
