#include "ExplorerWindow.h"
#include "ArchiveHost.h"
#include "Dialogs.h"
#include "MenuHost.h"
#include "Theme.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

// Process-wide hardening, done before anything else can load a DLL. Every call is best effort:
// a failure (older Windows build) never prevents the application from starting.
void HardenProcess() {
    // DLLs are searched in System32 only: never in the executable's folder (Downloads…) nor in
    // the current directory. The non-KnownDLL imports are delay-loaded (see the vcxproj), so
    // they too are loaded after this call.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetDllDirectoryW(L"");  // removes the current directory from the legacy LoadLibrary search
    // SearchPath: the current directory is searched last, never first.
    SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);
    // Terminate on heap corruption instead of continuing with a corrupted heap.
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    // Image loads: no DLL from a network share or written by a low-integrity process (sandboxed
    // browser download), and System32 wins over any DLL of the same name elsewhere.
    // Stricter policies (dynamic code, extension points, signed images only) are deliberately not
    // used: they break legitimate third-party shell extensions loaded in process.
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY image{};
    image.NoRemoteImages = 1;
    image.NoLowMandatoryLabelImages = 1;
    image.PreferSystem32Images = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &image, sizeof(image));
}

// Start path: first argument. Also accepts Explorer's syntax
// ("/select,path", "/e,path", "/root,path") so it can replace it.
std::wstring StartPathFromCommandLine() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring path;
    if (argv) {
        for (int i = 1; i < argc && path.empty(); ++i) {
            std::wstring arg = argv[i];
            for (const wchar_t* prefix : {L"/select,", L"/e,", L"/root,", L"/n,"}) {
                const size_t len = wcslen(prefix);
                if (arg.size() >= len && _wcsnicmp(arg.c_str(), prefix, len) == 0) {
                    arg = arg.substr(len);
                }
            }
            if (!arg.empty() && arg[0] != L'/' && arg.rfind(L"::", 0) != 0) {
                path = arg;
            }
        }
        LocalFree(argv);
    }
    return path;
}

// Shortcuts allowed even when the focus is in an edit box.
bool AllowAcceleratorInEdit(const MSG& msg) {
    if (msg.message == WM_SYSKEYDOWN) {
        return true;  // Alt+… (Back, Forward, Preview…)
    }
    if (msg.message != WM_KEYDOWN) {
        return false;
    }
    if (msg.wParam == VK_F5 || msg.wParam == VK_F9) {
        return true;
    }
    if (GetKeyState(VK_CONTROL) < 0) {
        switch (msg.wParam) {
        case 'T':
        case 'W':
        case 'L':
        case 'E':
        case 'F':
        case VK_TAB:
            return true;
        default:
            break;
        }
    }
    return false;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    HardenProcess();
    // Hidden modes: helper process that shows the Windows context menu for another instance, and sandboxed
    // reader of archives.
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1 && wcscmp(argv[1], kMenuHostArg) == 0) {
            return RunMenuHost(instance, argc, argv);
        }
        if (argc > 1 && wcscmp(argv[1], kArchiveHostArg) == 0) {
            return RunArchiveHost(argc, argv);
        }
        if (argc > 1 && wcscmp(argv[1], kPictureHostArg) == 0) {
            return RunPictureHost(argc, argv);
        }
        LocalFree(argv);
    }
    HRESULT hr = OleInitialize(nullptr);
    if (FAILED(hr)) {
        return 1;
    }

    // No system "There is no disk in the drive" box when touching an empty card
    // reader or DVD drive: the call simply fails (handled by the application).
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES |
                ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);
    theme::Init();

    if (!ExplorerWindow::RegisterClassOnce(instance)) {
        OleUninitialize();
        return 1;
    }

    // Allocated on the heap: the object must outlive the window (late messages).
    auto window = std::make_unique<ExplorerWindow>();
    if (!window->Create(instance, show, StartPathFromCommandLine())) {
        OleUninitialize();
        return 1;
    }

    HACCEL accel = LoadAcceleratorsW(instance, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // Secondary windows: Tab, Enter and Esc work, and the main window's shortcuts do not apply.
        const HWND root = msg.hwnd ? GetAncestor(msg.hwnd, GA_ROOT) : nullptr;
        if (IsMarkedDialog(root)) {
            if (!IsDialogMessageW(root, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            continue;
        }
        HWND focus = GetFocus();
        wchar_t cls[32]{};
        if (focus) {
            GetClassNameW(focus, cls, 32);
        }
        // Drive dropdown: Esc, Enter and letters must stay with the dropdown.
        const bool inEdit = _wcsicmp(cls, L"Edit") == 0 || _wcsicmp(cls, L"ComboBox") == 0;
        bool translated = false;
        if (accel && IsWindow(window->Hwnd()) && (!inEdit || AllowAcceleratorInEdit(msg))) {
            translated = TranslateAcceleratorW(window->Hwnd(), accel, &msg) != 0;
        }
        if (!translated) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CleanArchiveTemp();
    OleUninitialize();
    return static_cast<int>(msg.wParam);
}
