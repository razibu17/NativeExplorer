#include "ExplorerWindow.h"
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

// Chemin de départ : premier argument. Accepte aussi la syntaxe de l'Explorateur
// ("/select,chemin", "/e,chemin", "/root,chemin") pour pouvoir le remplacer.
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

// Raccourcis autorisés même quand le focus est dans une zone de saisie.
bool AllowAcceleratorInEdit(const MSG& msg) {
    if (msg.message == WM_SYSKEYDOWN) {
        return true;  // Alt+… (Précédent, Suivant, Aperçu…)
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
    HRESULT hr = OleInitialize(nullptr);
    if (FAILED(hr)) {
        return 1;
    }

    // Les DLL ne sont chargées que depuis System32 (pas depuis le dossier courant).
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    // Pas de boîte système « Il n'y a pas de disque dans le lecteur » en touchant un lecteur
    // de cartes ou un DVD vide : l'appel échoue simplement (géré par l'application).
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

    // Allouée sur le tas : l'objet doit survivre à la fenêtre (messages tardifs).
    auto window = std::make_unique<ExplorerWindow>();
    if (!window->Create(instance, show, StartPathFromCommandLine())) {
        OleUninitialize();
        return 1;
    }

    HACCEL accel = LoadAcceleratorsW(instance, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND focus = GetFocus();
        wchar_t cls[32]{};
        if (focus) {
            GetClassNameW(focus, cls, 32);
        }
        // Liste des lecteurs : Échap, Entrée et les lettres doivent rester à la liste déroulante.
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

    OleUninitialize();
    return static_cast<int>(msg.wParam);
}
