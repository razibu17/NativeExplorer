#include "MenuHost.h"

#include "Theme.h"

#include <process.h>

namespace {

constexpr DWORD kMaxMessage = 64u << 20;
constexpr std::uint32_t kMaxPaths = 200000;
constexpr int kMaxDepth = 4;  // submenus of our own entries

// Messages of the helper: a type, then the size of the data, then the data.
constexpr DWORD kMsgReady = 1;
constexpr DWORD kMsgShown = 2;
constexpr DWORD kMsgResult = 3;
constexpr DWORD kMsgRequest = 4;  // the only one sent to the helper

// --- Wire format ------------------------------------------------------------------------------

class Writer {
public:
    void U32(std::uint32_t v) { Raw(&v, sizeof(v)); }
    void U64(std::uint64_t v) { Raw(&v, sizeof(v)); }
    void Text(const std::wstring& s) {
        U32(static_cast<std::uint32_t>(s.size()));
        Raw(s.data(), s.size() * sizeof(wchar_t));
    }
    void Extras(const std::vector<ContextMenuExtra>& extras) {
        U32(static_cast<std::uint32_t>(extras.size()));
        for (const auto& e : extras) {
            U32(e.id);
            U32(e.heading ? 1 : 0);
            Text(e.text);
            Extras(e.children);
        }
    }
    std::vector<BYTE> bytes;

private:
    void Raw(const void* p, size_t n) {
        const auto* b = static_cast<const BYTE*>(p);
        bytes.insert(bytes.end(), b, b + n);
    }
};

class Reader {
public:
    explicit Reader(const std::vector<BYTE>& bytes) : bytes_(bytes) {}
    bool U32(std::uint32_t* v) { return Raw(v, sizeof(*v)); }
    bool U64(std::uint64_t* v) { return Raw(v, sizeof(*v)); }
    bool Flag(bool* v) {
        std::uint32_t n = 0;
        if (!U32(&n) || n > 1) {
            return false;
        }
        *v = n == 1;
        return true;
    }
    bool Text(std::wstring* s) {
        std::uint32_t n = 0;
        if (!U32(&n) || n > (bytes_.size() - at_) / sizeof(wchar_t)) {
            return false;
        }
        s->resize(n);
        return Raw(s->data(), n * sizeof(wchar_t));
    }
    bool Extras(std::vector<ContextMenuExtra>* extras, int depth) {
        std::uint32_t n = 0;
        if (!U32(&n) || n > 1000 || (n > 0 && depth >= kMaxDepth)) {
            return false;
        }
        for (std::uint32_t i = 0; i < n; ++i) {
            ContextMenuExtra e;
            if (!U32(&e.id) || !Flag(&e.heading) || !Text(&e.text) || !Extras(&e.children, depth + 1)) {
                return false;
            }
            extras->push_back(std::move(e));
        }
        return true;
    }
    bool AtEnd() const { return at_ == bytes_.size(); }

private:
    bool Raw(void* p, size_t n) {
        if (n > bytes_.size() - at_) {
            return false;
        }
        if (n > 0) {
            memcpy(p, bytes_.data() + at_, n);
        }
        at_ += n;
        return true;
    }
    const std::vector<BYTE>& bytes_;
    size_t at_ = 0;
};

// --- Pipes --------------------------------------------------------------------------------------

bool ReadAll(HANDLE pipe, void* p, DWORD n) {
    auto* b = static_cast<BYTE*>(p);
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe, b, n, &got, nullptr) || got == 0) {
            return false;
        }
        b += got;
        n -= got;
    }
    return true;
}

bool WriteAll(HANDLE pipe, const void* p, DWORD n) {
    const auto* b = static_cast<const BYTE*>(p);
    while (n > 0) {
        DWORD put = 0;
        if (!WriteFile(pipe, b, n, &put, nullptr) || put == 0) {
            return false;
        }
        b += put;
        n -= put;
    }
    return true;
}

bool SendMsg(HANDLE pipe, DWORD type, const std::vector<BYTE>& data = {}) {
    if (data.size() > kMaxMessage) {
        return false;
    }
    const DWORD head[2] = {type, static_cast<DWORD>(data.size())};
    return WriteAll(pipe, head, sizeof(head)) && WriteAll(pipe, data.data(), head[1]);
}

bool ReceiveMsg(HANDLE pipe, DWORD* type, std::vector<BYTE>* data) {
    DWORD head[2]{};
    if (!ReadAll(pipe, head, sizeof(head)) || head[1] > kMaxMessage) {
        return false;
    }
    *type = head[0];
    data->resize(head[1]);
    return ReadAll(pipe, data->data(), head[1]);
}

// --- Helper process -------------------------------------------------------------------------------

constexpr UINT WM_HOST_REQUEST = WM_APP + 1;  // lParam: MenuRequest*
constexpr UINT WM_HOST_CLOSED = WM_APP + 2;   // the application has closed its end of the pipe
constexpr UINT WM_HOST_WARM_UP = WM_APP + 3;
constexpr UINT_PTR kTimerExit = 1;

struct HostState {
    HWND hwnd = nullptr;
    HANDLE in = nullptr;
    HANDLE out = nullptr;
    LONG threadRef = 0;  // used by the Shell while its own threads are working
    bool closing = false;
    bool busy = false;
    int quiet = 0;       // consecutive checks without any window or work
};
HostState g_host;

#ifdef _DEBUG
// Test switch (Debug build only): NE_MENU_TEST=hang | crash-build | crash-open | crash-run.
void TestPoint(const wchar_t* where) {
    wchar_t mode[32]{};
    GetEnvironmentVariableW(L"NE_MENU_TEST", mode, static_cast<DWORD>(std::size(mode)));
    if (wcscmp(mode, where) == 0) {
        if (wcscmp(mode, L"hang") == 0) {
            Sleep(INFINITE);
        }
        TerminateProcess(GetCurrentProcess(), 3);
    }
}
#else
void TestPoint(const wchar_t*) {}
#endif

// The application gets the focus back, unless something else (a window opened by the command,
// or another program the user clicked) is in front.
void GiveFocusBack(HWND app) {
    if (GetForegroundWindow() == g_host.hwnd && IsWindow(app)) {
        SetForegroundWindow(app);
    }
}

void ShowRequestedMenu(const MenuRequest& request) {
    const HWND app = reinterpret_cast<HWND>(static_cast<UINT_PTR>(request.app));
    theme::SetAppDark(request.dark);
    theme::AllowDarkForWindow(g_host.hwnd, request.dark);
    TestPoint(L"hang");
    TestPoint(L"crash-build");
    // Invisible window placed where the click was: owner of the menu and of the dialogs of its commands.
    SetWindowPos(g_host.hwnd, nullptr, request.pt.x, request.pt.y, 1, 1, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ContextMenuHooks hooks;
    hooks.extended = request.extended;
    hooks.beforeShow = [] {
        SetForegroundWindow(g_host.hwnd);
        if (!SendMsg(g_host.out, kMsgShown)) {
            return false;  // the application is gone
        }
#ifdef _DEBUG
        SetTimer(g_host.hwnd, 2, 700, [](HWND, UINT, UINT_PTR, DWORD) { TestPoint(L"crash-open"); });
#endif
        return true;
    };
    hooks.chosen = [app](const ContextMenuResult& result) {
        if (!result.invoked) {
            GiveFocusBack(app);
        }
        SendMsg(g_host.out, kMsgResult, EncodeMenuResult(result));
        if (result.invoked) {
            TestPoint(L"crash-run");
        }
    };
    ShowShellContextMenu(g_host.hwnd, request.paths, request.pt, request.folder, request.background, request.extras, hooks);
    GiveFocusBack(app);
    ShowWindow(g_host.hwnd, SW_HIDE);
}

// Builds a menu that is never shown: the extensions are then loaded before the first click.
void WarmUp() {
    wchar_t windows[MAX_PATH]{};
    if (GetWindowsDirectoryW(windows, MAX_PATH)) {
        ContextMenuHooks hooks;
        hooks.beforeShow = [] { return false; };
        ShowShellContextMenu(g_host.hwnd, {JoinPath(windows, L"win.ini")}, POINT{}, windows, false, {}, hooks);
    }
}

bool HasVisibleWindow() {
    bool found = false;
    EnumWindows(
        [](HWND h, LPARAM p) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId() && h != g_host.hwnd && IsWindowVisible(h)) {
                *reinterpret_cast<bool*>(p) = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

LRESULT CALLBACK HostProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT handled = 0;
    if (HandleContextMenuMessage(msg, wParam, lParam, &handled)) {
        return handled;
    }
    switch (msg) {
    case WM_HOST_REQUEST: {
        const std::unique_ptr<MenuRequest> request(reinterpret_cast<MenuRequest*>(lParam));
        g_host.busy = true;
        ShowRequestedMenu(*request);
        g_host.busy = false;
        SendMsg(g_host.out, kMsgReady);
        return 0;
    }
    case WM_HOST_WARM_UP:
        WarmUp();
        return 0;
    case WM_HOST_CLOSED:
        // What a command is still doing (copy of "Send to", Properties window…) is never cut short.
        g_host.closing = true;
        SetTimer(hwnd, kTimerExit, 250, nullptr);
        return 0;
    case WM_TIMER:
        if (wParam == kTimerExit) {
            const bool working = g_host.busy || g_host.threadRef > 1 || HasVisibleWindow();
            g_host.quiet = working ? 0 : g_host.quiet + 1;
            if (g_host.quiet >= 8) {
                PostQuitMessage(0);
            }
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

unsigned __stdcall ReadRequests(void*) {
    DWORD type = 0;
    std::vector<BYTE> data;
    while (ReceiveMsg(g_host.in, &type, &data)) {
        auto request = std::make_unique<MenuRequest>();
        if (type != kMsgRequest || !DecodeMenuRequest(data, request.get())) {
            break;
        }
        if (PostMessageW(g_host.hwnd, WM_HOST_REQUEST, 0, reinterpret_cast<LPARAM>(request.get()))) {
            request.release();
        }
    }
    PostMessageW(g_host.hwnd, WM_HOST_CLOSED, 0, 0);
    return 0;
}

HANDLE PipeFromArg(const wchar_t* arg) {
    const HANDLE h = reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(_wcstoui64(arg, nullptr, 16)));
    return h && GetFileType(h) == FILE_TYPE_PIPE ? h : nullptr;
}

}  // namespace

std::vector<BYTE> EncodeMenuRequest(const MenuRequest& r) {
    Writer w;
    w.U32(static_cast<std::uint32_t>(r.pt.x));
    w.U32(static_cast<std::uint32_t>(r.pt.y));
    w.U32(r.background);
    w.U32(r.extended);
    w.U32(r.dark);
    w.U64(r.app);
    w.Text(r.folder);
    w.U32(static_cast<std::uint32_t>(r.paths.size()));
    for (const auto& p : r.paths) {
        w.Text(p);
    }
    w.Extras(r.extras);
    return std::move(w.bytes);
}

bool DecodeMenuRequest(const std::vector<BYTE>& bytes, MenuRequest* r) {
    Reader in(bytes);
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t count = 0;
    if (!in.U32(&x) || !in.U32(&y) || !in.Flag(&r->background) || !in.Flag(&r->extended) || !in.Flag(&r->dark) ||
        !in.U64(&r->app) || !in.Text(&r->folder) || !in.U32(&count) || count > kMaxPaths) {
        return false;
    }
    r->pt = POINT{static_cast<LONG>(x), static_cast<LONG>(y)};
    for (std::uint32_t i = 0; i < count; ++i) {
        std::wstring path;
        if (!in.Text(&path)) {
            return false;
        }
        r->paths.push_back(std::move(path));
    }
    return in.Extras(&r->extras, 0) && in.AtEnd();
}

std::vector<BYTE> EncodeMenuResult(const ContextMenuResult& r) {
    Writer w;
    w.U32(r.invoked);
    w.U32(r.shift);
    w.U32(r.extraCommand);
    w.Text(r.verb);
    return std::move(w.bytes);
}

bool DecodeMenuResult(const std::vector<BYTE>& bytes, ContextMenuResult* r) {
    Reader in(bytes);
    return in.Flag(&r->invoked) && in.Flag(&r->shift) && in.U32(&r->extraCommand) && in.Text(&r->verb) && in.AtEnd();
}

int RunMenuHost(HINSTANCE instance, int argc, LPWSTR* argv) {
    if (argc != 4) {
        return 1;
    }
    g_host.in = PipeFromArg(argv[2]);
    g_host.out = PipeFromArg(argv[3]);
    if (!g_host.in || !g_host.out) {
        return 1;
    }
    // A crash of an extension ends this process silently: the application notices and carries on.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    if (FAILED(OleInitialize(nullptr))) {
        return 1;
    }
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    theme::Init();

    ComPtr<IUnknown> threadRef;
    if (SUCCEEDED(SHCreateThreadRef(&g_host.threadRef, threadRef.Put()))) {
        SHSetThreadRef(threadRef.Get());
        SHSetInstanceExplorer(threadRef.Get());
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = HostProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = L"NativeExplorerMenuHost";
    RegisterClassW(&wc);
    g_host.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED, wc.lpszClassName, L"Native Explorer", WS_POPUP, 0, 0,
                                  1, 1, nullptr, nullptr, instance, nullptr);
    if (!g_host.hwnd) {
        return 1;
    }
    SetLayeredWindowAttributes(g_host.hwnd, 0, 0, LWA_ALPHA);  // fully transparent
    const uintptr_t reader = _beginthreadex(nullptr, 0, ReadRequests, nullptr, 0, nullptr);
    if (!reader || !SendMsg(g_host.out, kMsgReady)) {
        return 1;
    }
    CloseHandle(reinterpret_cast<HANDLE>(reader));
    PostMessageW(g_host.hwnd, WM_HOST_WARM_UP, 0, 0);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    SHSetInstanceExplorer(nullptr);
    SHSetThreadRef(nullptr);
    threadRef.Reset();
    OleUninitialize();
    return 0;
}

// --- Main window side ---------------------------------------------------------------------------

struct MenuHost::Link {
    HWND notify = nullptr;
    std::uint64_t id = 0;
    HANDLE process = nullptr;
    HANDLE toHost = nullptr;
    HANDLE fromHost = nullptr;
    HANDLE wake = nullptr;    // a request is ready, or the link is abandoned
    HANDLE thread = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<BYTE> request;
    std::atomic<bool> abandoned{false};

    ~Link() {
        for (HANDLE h : {process, toHost, fromHost, wake, thread}) {
            if (h) {
                CloseHandle(h);
            }
        }
    }
};

struct MenuHost::Message {
    std::uint64_t link = 0;
    DWORD type = 0;  // 0: the helper is gone
    std::vector<BYTE> data;
};

// One thread per helper: the main window never waits for a pipe.
unsigned __stdcall MenuHost::Talk(void* p) {
    const std::unique_ptr<std::shared_ptr<Link>> holder(static_cast<std::shared_ptr<Link>*>(p));
    Link& link = **holder;
    auto post = [&link](DWORD type, std::vector<BYTE> data) {
        auto m = std::make_unique<Message>();
        m->link = link.id;
        m->type = type;
        m->data = std::move(data);
        if (PostMessageW(link.notify, WM_MENU_HOST, 0, reinterpret_cast<LPARAM>(m.get()))) {
            m.release();
        }
    };
    while (!link.abandoned) {
        DWORD type = 0;
        std::vector<BYTE> data;
        if (!ReceiveMsg(link.fromHost, &type, &data)) {
            break;
        }
        post(type, std::move(data));
        if (type != kMsgReady) {
            continue;
        }
        WaitForSingleObject(link.wake, INFINITE);
        if (link.abandoned) {
            break;
        }
        AcquireSRWLockExclusive(&link.lock);
        const std::vector<BYTE> request = std::move(link.request);
        ReleaseSRWLockExclusive(&link.lock);
        if (!SendMsg(link.toHost, kMsgRequest, request)) {
            break;
        }
    }
    if (!link.abandoned) {
        post(0, {});
    }
    return 0;
}

MenuHost::~MenuHost() {
    Detach();
}

bool MenuHost::Launch(HWND notify) {
    wchar_t exe[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (n == 0 || n >= std::size(exe)) {
        return false;
    }
    auto link = std::make_shared<Link>();
    link->notify = notify;
    link->id = nextLink_++;
    link->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE hostIn = nullptr;
    HANDLE hostOut = nullptr;
    if (!link->wake || !CreatePipe(&hostIn, &link->toHost, nullptr, 0)) {
        return false;
    }
    if (!CreatePipe(&link->fromHost, &hostOut, nullptr, 0)) {
        CloseHandle(hostIn);
        return false;
    }
    SetHandleInformation(hostIn, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(hostOut, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    // Only these two handles are inherited, whatever else is inheritable in this process.
    HANDLE inherited[2] = {hostIn, hostOut};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> buffer(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    bool ok = false;
    PROCESS_INFORMATION pi{};
    if (InitializeProcThreadAttributeList(attributes, 1, 0, &size)) {
        if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                      nullptr, nullptr)) {
            STARTUPINFOEXW si{};
            si.StartupInfo.cb = sizeof(si);
            si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
            si.lpAttributeList = attributes;
            wchar_t args[80]{};
            swprintf_s(args, L"%s %llx %llx", kMenuHostArg, static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(hostIn)),
                       static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(hostOut)));
            std::wstring command = L"\"" + std::wstring(exe) + L"\" " + args;
            // Started in the Windows folder, so that it does not keep the current folder in use.
            wchar_t windows[MAX_PATH]{};
            GetWindowsDirectoryW(windows, MAX_PATH);
            ok = CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                windows, &si.StartupInfo, &pi) != FALSE;
        }
        DeleteProcThreadAttributeList(attributes);
    }
    CloseHandle(hostIn);
    CloseHandle(hostOut);
    if (!ok) {
        return false;
    }
    CloseHandle(pi.hThread);
    link->process = pi.hProcess;
    auto* arg = new std::shared_ptr<Link>(link);
    const uintptr_t thread = _beginthreadex(nullptr, 0, Talk, arg, 0, nullptr);
    if (!thread) {
        delete arg;
        return false;  // closing the pipes ends the helper
    }
    link->thread = reinterpret_cast<HANDLE>(thread);
    link_ = std::move(link);
    pid_ = pi.dwProcessId;
    state_ = State::Starting;
    return true;
}

// Leaves the helper to itself: it ends once the command it is running is finished.
void MenuHost::Detach() {
    if (link_) {
        link_->abandoned = true;
        SetEvent(link_->wake);
        CancelSynchronousIo(link_->thread);
        link_.reset();
    }
    state_ = State::None;
    pid_ = 0;
}

void MenuHost::Prepare(HWND notify) {
    if (state_ == State::None) {
        Launch(notify);
    }
}

void MenuHost::Send() {
    AcquireSRWLockExclusive(&link_->lock);
    link_->request = EncodeMenuRequest(*queued_);
    ReleaseSRWLockExclusive(&link_->lock);
    queued_.reset();
    SetEvent(link_->wake);
}

bool MenuHost::Show(HWND notify, MenuRequest request) {
    if (state_ == State::Building) {
        return true;  // the menu already asked for is on its way
    }
    if (state_ == State::Running) {
        Detach();  // its command still has a window open, for instance
    }
    if (state_ == State::None && !Launch(notify)) {
        return false;
    }
    AllowSetForegroundWindow(pid_);
    queued_ = std::move(request);
    if (state_ == State::Ready) {
        Send();
        state_ = State::Building;
    } else if (state_ == State::Starting) {
        state_ = State::Building;  // sent as soon as the helper is ready
    }
    // Open: the click is closing that menu; its answer is about to arrive.
    return true;
}

void MenuHost::GiveUp() {
    if (state_ != State::Building) {
        return;
    }
    TerminateProcess(link_->process, 1);  // it is only building a menu
    queued_.reset();
    Detach();
}

MenuHost::Event MenuHost::OnMessage(LPARAM lParam) {
    const std::unique_ptr<Message> m(reinterpret_cast<Message*>(lParam));
    Event event;
    if (!link_ || m->link != link_->id) {
        return event;  // from a helper left behind
    }
    switch (m->type) {
    case kMsgReady:
        if (queued_) {
            Send();
            state_ = State::Building;
        } else {
            event.failed = state_ == State::Building;  // no menu could be built for these items
            state_ = State::Ready;
        }
        break;
    case kMsgShown:
        state_ = State::Open;
        break;
    case kMsgResult:
        state_ = State::Running;
        event.answered = DecodeMenuResult(m->data, &event.result);
        break;
    default: {
        event.failed = Busy();
        const bool again = queued_.has_value() && !event.failed;
        std::optional<MenuRequest> request = again ? std::move(queued_) : std::nullopt;
        const HWND notify = link_->notify;
        queued_.reset();
        Detach();
        if (request) {
            Show(notify, std::move(*request));
        }
        break;
    }
    }
    return event;
}
