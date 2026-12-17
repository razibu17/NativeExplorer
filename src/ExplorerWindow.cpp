#include "ExplorerWindow.h"

#include "ShellOps.h"

#include <process.h>
#include <dbt.h>

#include <cwctype>
#include <unordered_set>

namespace {

constexpr wchar_t kClassName[] = L"NativeExplorerWnd";
constexpr wchar_t kRegKey[] = L"Software\\NativeExplorer";

constexpr int kColName = 0;
constexpr int kColDate = 1;
constexpr int kColType = 2;
constexpr int kColSize = 3;
constexpr int kColLocation = 4;

constexpr UINT_PTR kTimerSelection = 1;
constexpr UINT_PTR kTimerSearch = 2;
constexpr UINT_PTR kTimerAutoRefresh = 3;
constexpr UINT_PTR kTimerTreeNav = 4;
constexpr UINT_PTR kTimerThumbRedraw = 5;
constexpr UINT_PTR kTimerDriveNav = 6;
constexpr UINT_PTR kTimerFlash = 7;
constexpr UINT_PTR kTimerDevice = 8;

constexpr int kThumbLarge = 96;   // "Grandes icônes" (comme l'Explorateur)
constexpr int kThumbMedium = 48;  // "Icônes moyennes"
constexpr int kMaxThumbImages = 3000;

constexpr UINT kCmdNewTab = 0x8001;
constexpr UINT kCmdOtherPane = 0x8002;
constexpr UINT kCmdOpenLocation = 0x8003;
constexpr UINT kCmdFolderSize = 0x8004;
// Menu propre pour les résultats de recherche venant de plusieurs dossiers.
constexpr UINT kMfOpen = 0x8101;
constexpr UINT kMfOpenLocation = 0x8102;
constexpr UINT kMfCut = 0x8103;
constexpr UINT kMfCopy = 0x8104;
constexpr UINT kMfDelete = 0x8105;
constexpr UINT kMfCopyPath = 0x8106;
constexpr UINT kMfProperties = 0x8107;
constexpr UINT kMfFolderSize = 0x8108;

constexpr size_t kMaxUndo = 20;

constexpr size_t kMaxSearchResults = 50000;
constexpr size_t kMaxOpenAtOnce = 20;

enum TreeKind { kTreeFavorites = 1, kTreeThisPC = 2, kTreeFolder = 3, kTreeLoading = 4 };

struct TreeNode {
    std::uint64_t id = 0;
    std::wstring path;
    int kind = kTreeFolder;
    bool populated = false;
    bool loading = false;  // sous-dossiers en cours d'énumération (thread)
};

TreeNode* NodeOf(HWND tree, HTREEITEM item) {
    if (!item) {
        return nullptr;
    }
    TVITEMW tv{};
    tv.mask = TVIF_PARAM | TVIF_HANDLE;
    tv.hItem = item;
    if (!TreeView_GetItem(tree, &tv)) {
        return nullptr;
    }
    return reinterpret_cast<TreeNode*>(tv.lParam);
}

// --- Travaux en arrière-plan -----------------------------------------------------------------

struct EnumJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::wstring path;
    bool showHidden = false;
};

struct EnumResult {
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::wstring path;
    std::vector<FileItem> items;
    DWORD error = 0;
    bool hasSpace = false;
    std::uint64_t freeBytes = 0;
    std::uint64_t diskBytes = 0;
};

struct SearchJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::wstring root;
    std::wstring query;
    bool regex = false;
    bool showHidden = false;
    std::shared_ptr<std::atomic<bool>> cancel;
};

struct DirSizeJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::vector<std::wstring> dirs;
    std::shared_ptr<std::atomic<bool>> cancel;
};

struct DirSizeResult {
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::wstring path;
    std::uint64_t bytes = 0;
    bool incomplete = false;
};

struct DrivesResult {
    std::uint64_t gen = 0;
    std::vector<DriveInfo> drives;
};

struct SearchChunk {
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::vector<FileItem> items;
    std::uint64_t dirs = 0;
};

struct SearchDone {
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    SearchStats stats;
};

unsigned __stdcall EnumThread(void* p) {
    std::unique_ptr<EnumJob> job(static_cast<EnumJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto result = std::make_unique<EnumResult>();
    result->tabId = job->tabId;
    result->gen = job->gen;
    result->path = job->path;
    result->items = EnumerateDirectory(job->path, job->showHidden, &result->error);
    // Icônes et types calculés ici et non sur le thread UI (SHGetFileInfo peut lire le fichier).
    for (auto& item : result->items) {
        FillShellInfo(item);
    }
    ULARGE_INTEGER freeToCaller{}, total{};
    if (result->error == ERROR_SUCCESS && GetDiskFreeSpaceExW(job->path.c_str(), &freeToCaller, &total, nullptr)) {
        result->hasSpace = true;
        result->freeBytes = freeToCaller.QuadPart;
        result->diskBytes = total.QuadPart;
    }
    if (PostMessageW(job->hwnd, WM_ENUM_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
        result.release();
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    return 0;
}

unsigned __stdcall SearchThread(void* p) {
    std::unique_ptr<SearchJob> job(static_cast<SearchJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SearchStats stats;
    const auto& cancel = *job->cancel;
    const NameMatcher matcher(job->query, job->regex);
    SearchTree(
        job->root, matcher, job->showHidden, cancel, kMaxSearchResults,
        [&](std::vector<FileItem>&& items) {
            if (cancel.load()) {
                return;
            }
            auto chunk = std::make_unique<SearchChunk>();
            chunk->tabId = job->tabId;
            chunk->gen = job->gen;
            chunk->items = std::move(items);
            chunk->dirs = stats.scannedDirs;
            if (PostMessageW(job->hwnd, WM_SEARCH_CHUNK, 0, reinterpret_cast<LPARAM>(chunk.get()))) {
                chunk.release();
            }
        },
        &stats);
    if (!cancel.load()) {
        auto done = std::make_unique<SearchDone>();
        done->tabId = job->tabId;
        done->gen = job->gen;
        done->stats = stats;
        if (PostMessageW(job->hwnd, WM_SEARCH_DONE, 0, reinterpret_cast<LPARAM>(done.get()))) {
            done.release();
        }
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    return 0;
}

unsigned __stdcall DirSizeThread(void* p) {
    std::unique_ptr<DirSizeJob> job(static_cast<DirSizeJob*>(p));
    const auto& cancel = *job->cancel;
    for (const auto& dir : job->dirs) {
        if (cancel.load()) {
            break;
        }
        auto r = std::make_unique<DirSizeResult>();
        r->tabId = job->tabId;
        r->gen = job->gen;
        r->path = dir;
        std::uint64_t files = 0;
        ComputeDirSize(dir, cancel, &r->bytes, &files, &r->incomplete);
        if (cancel.load()) {
            break;
        }
        if (PostMessageW(job->hwnd, WM_DIRSIZE_DONE, 0, reinterpret_cast<LPARAM>(r.get()))) {
            r.release();
        }
    }
    return 0;
}

struct DrivesJob {
    HWND hwnd = nullptr;
    std::uint64_t gen = 0;
};

unsigned __stdcall DrivesThread(void* p) {
    std::unique_ptr<DrivesJob> job(static_cast<DrivesJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto r = std::make_unique<DrivesResult>();
    r->gen = job->gen;
    r->drives = QueryDrives();
    if (PostMessageW(job->hwnd, WM_DRIVES_DONE, 0, reinterpret_cast<LPARAM>(r.get()))) {
        r.release();
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    return 0;
}

bool StartThread(unsigned(__stdcall* fn)(void*), void* arg) {
    const uintptr_t th = _beginthreadex(nullptr, 0, fn, arg, 0, nullptr);
    if (!th) {
        return false;
    }
    CloseHandle(reinterpret_cast<HANDLE>(th));
    return true;
}

// --- Utilitaires -------------------------------------------------------------------------------

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::wstring Trim(const std::wstring& s) {
    const size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) {
        return {};
    }
    const size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::wstring WindowText(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) {
        return {};
    }
    std::wstring s(static_cast<size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(h, s.data(), len + 1);
    s.resize(static_cast<size_t>(std::max(got, 0)));
    return s;
}

std::wstring ErrorText(DWORD error) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring s = buf ? Trim(buf) : (L"Erreur " + std::to_wstring(error));
    LocalFree(buf);
    return L"Impossible d'ouvrir le dossier : " + s;
}

// Dossier cible d'un raccourci .lnk (pour l'ouvrir dans l'application plutôt que dans l'Explorateur).
std::wstring ShortcutFolderTarget(const std::wstring& path) {
    if (_wcsicmp(PathFindExtensionW(path.c_str()), L".lnk") != 0) {
        return {};
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.Put()))) || !link) {
        return {};
    }
    ComPtr<IPersistFile> file;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(file.Put()))) || FAILED(file->Load(path.c_str(), STGM_READ))) {
        return {};
    }
    wchar_t target[MAX_PATH * 4]{};
    if (FAILED(link->GetPath(target, static_cast<int>(std::size(target)), nullptr, 0)) || !target[0]) {
        return {};
    }
    const DWORD attr = GetFileAttributesW(target);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return {};
    }
    return target;
}

bool FontExists(const wchar_t* face) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, face);
    bool found = false;
    HDC hdc = GetDC(nullptr);
    EnumFontFamiliesExW(
        hdc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM l) -> int {
            *reinterpret_cast<bool*>(l) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, hdc);
    return found;
}

// --- Registre ----------------------------------------------------------------------------------

DWORD RegReadDword(HKEY key, const wchar_t* name, DWORD def) {
    DWORD v = 0;
    DWORD size = sizeof(v);
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) {
        return def;
    }
    return v;
}

void RegWriteDword(HKEY key, const wchar_t* name, DWORD v) {
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
}

std::vector<std::wstring> RegReadMulti(HKEY key, const wchar_t* name) {
    std::vector<std::wstring> out;
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0 ||
        size > 256 * 1024) {
        return out;
    }
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS) {
        return out;
    }
    for (const wchar_t* p = buf.data(); *p && out.size() < 32; p += wcslen(p) + 1) {
        out.emplace_back(p);
    }
    return out;
}

void RegWriteMulti(HKEY key, const wchar_t* name, const std::vector<std::wstring>& values) {
    std::wstring data;
    for (const auto& v : values) {
        if (!v.empty()) {
            data += v;
            data += L'\0';
        }
    }
    data += L'\0';
    RegSetValueExW(key, name, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(data.c_str()),
                   static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
}

bool IsDirectory(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

// --- Résolution des chemins en arrière-plan ------------------------------------------------------
// Toute vérification d'un chemin (existence, variables d'environnement, raccourci .lnk) se fait
// ici : sur un partage réseau injoignable, elle peut prendre des dizaines de secondes.

enum class NavOutcome { Folder, OpenFile, NotFound };

struct NavJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t navGen = 0;
    std::vector<std::wstring> candidates;  // un chemin, ou les entrées d'historique à essayer dans l'ordre
    bool history = false;
    NavFileMode fileMode = NavFileMode::Open;
};

struct NavResult {
    std::uint64_t tabId = 0;
    std::uint64_t navGen = 0;
    NavOutcome outcome = NavOutcome::NotFound;
    std::wstring path;    // dossier (normalisé) ou fichier à ouvrir
    std::wstring select;  // élément à sélectionner (fichier passé en mode Select)
    size_t candidate = 0; // index du candidat retenu
    DWORD error = 0;
};

void ResolveOne(const std::wstring& raw, NavFileMode fileMode, NavResult* r) {
    std::wstring full = raw;
    DWORD attr = GetFileAttributesW(full.c_str());
    DWORD error = attr == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0;
    if (attr == INVALID_FILE_ATTRIBUTES) {
        wchar_t expanded[MAX_PATH * 4];
        const DWORD n = ExpandEnvironmentStringsW(full.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
        if (n > 0 && n <= std::size(expanded) && full != expanded) {
            full = expanded;
            attr = GetFileAttributesW(full.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                error = GetLastError();
            }
        }
    }
    if (attr == INVALID_FILE_ATTRIBUTES) {
        r->outcome = NavOutcome::NotFound;
        r->path = raw;
        r->error = error;
        return;
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        r->outcome = NavOutcome::Folder;
        r->path = NormalizePath(full);
        return;
    }
    if (fileMode == NavFileMode::Select) {
        r->outcome = NavOutcome::Folder;
        r->select = NormalizePath(full);
        r->path = ParentPath(r->select);
        return;
    }
    const std::wstring target = ShortcutFolderTarget(full);  // vérifie aussi que la cible est un dossier
    if (!target.empty()) {
        r->outcome = NavOutcome::Folder;
        r->path = NormalizePath(target);
        return;
    }
    r->outcome = NavOutcome::OpenFile;
    r->path = full;
}

unsigned __stdcall NavThread(void* p) {
    std::unique_ptr<NavJob> job(static_cast<NavJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto r = std::make_unique<NavResult>();
    r->tabId = job->tabId;
    r->navGen = job->navGen;
    if (job->history) {
        // Précédent / Suivant : premier dossier de l'historique qui existe encore.
        for (size_t i = 0; i < job->candidates.size(); ++i) {
            if (IsDirectory(job->candidates[i])) {
                r->outcome = NavOutcome::Folder;
                r->path = job->candidates[i];
                r->candidate = i;
                break;
            }
        }
    } else if (!job->candidates.empty()) {
        ResolveOne(job->candidates[0], job->fileMode, r.get());
    }
    if (PostMessageW(job->hwnd, WM_NAV_RESOLVED, 0, reinterpret_cast<LPARAM>(r.get()))) {
        r.release();
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    return 0;
}

// --- Sous-dossiers de l'arborescence en arrière-plan ---------------------------------------------

struct TreeJob {
    HWND hwnd = nullptr;
    std::uint64_t nodeId = 0;
    std::wstring path;
    bool showHidden = false;
};

struct TreeResult {
    std::uint64_t nodeId = 0;
    std::wstring path;
    std::vector<std::pair<std::wstring, std::wstring>> dirs;  // nom, chemin (triés)
};

unsigned __stdcall TreeThread(void* p) {
    std::unique_ptr<TreeJob> job(static_cast<TreeJob*>(p));
    auto r = std::make_unique<TreeResult>();
    r->nodeId = job->nodeId;
    r->path = job->path;
    auto entries = EnumerateDirectory(job->path, job->showHidden);
    std::sort(entries.begin(), entries.end(),
              [](const FileItem& a, const FileItem& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; });
    for (auto& e : entries) {
        if (e.isDir) {
            r->dirs.emplace_back(std::move(e.name), std::move(e.path));
        }
    }
    if (PostMessageW(job->hwnd, WM_TREE_CHILDREN, 0, reinterpret_cast<LPARAM>(r.get()))) {
        r.release();
    }
    return 0;
}

}  // namespace

// =================================================================================================
// Création
// =================================================================================================

bool ExplorerWindow::RegisterClassOnce(HINSTANCE instance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ExplorerWindow::WndProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;  // fond peint par la fenêtre (thème)
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MAINMENU);
    wc.lpszClassName = kClassName;
    wc.hIconSm = wc.hIcon;
    return RegisterClassExW(&wc) != 0;
}

bool ExplorerWindow::Create(HINSTANCE instance, int show, const std::wstring& startPath) {
    instance_ = instance;
    startPath_ = startPath;
    LoadSettings();
    hwnd_ = CreateWindowExW(0, kClassName, L"Native Explorer", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                            CW_USEDEFAULT, 1280, 800, nullptr, nullptr, instance, this);
    if (!hwnd_) {
        return false;
    }

    HKEY key = nullptr;
    bool placed = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        WINDOWPLACEMENT wp{};
        DWORD size = sizeof(wp);
        if (RegGetValueW(key, nullptr, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &size) == ERROR_SUCCESS &&
            size == sizeof(wp) && wp.length == sizeof(wp)) {
            const bool maximized = wp.showCmd == SW_SHOWMAXIMIZED;
            wp.showCmd = SW_HIDE;
            if (SetWindowPlacement(hwnd_, &wp)) {
                placed = true;
                ShowWindow(hwnd_, (maximized && show == SW_SHOWNORMAL) ? SW_SHOWMAXIMIZED : show);
            }
        }
        RegCloseKey(key);
    }
    if (!placed) {
        ShowWindow(hwnd_, show);
    }
    UpdateWindow(hwnd_);
    SetFocus(panes_[0].list);
    return true;
}

LRESULT CALLBACK ExplorerWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ExplorerWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<ExplorerWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ExplorerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->Handle(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ExplorerWindow::CreateChildren() {
    iconFontOk_ = FontExists(L"Segoe Fluent Icons") || FontExists(L"Segoe MDL2 Assets");
    ApplyFonts();

    auto makeButton = [&](int id, const wchar_t* glyph, const wchar_t* fallback, DWORD extraStyle = 0) {
        return CreateWindowExW(0, L"BUTTON", iconFontOk_ ? glyph : fallback,
                               WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | extraStyle, 0, 0, 0, 0, hwnd_,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    };
    btnBack_ = makeButton(IDC_BTN_BACK, L"", L"←");
    btnFwd_ = makeButton(IDC_BTN_FWD, L"", L"→");
    btnUp_ = makeButton(IDC_BTN_UP, L"", L"↑");
    btnRefresh_ = makeButton(IDC_BTN_REFRESH, L"", L"↻");
    btnView_ = makeButton(IDC_BTN_VIEW, L"", L"▦");
    btnDual_ = makeButton(IDC_BTN_DUAL, L"", L"◫");
    btnPreview_ = makeButton(IDC_BTN_PREVIEW, L"", L"▤");
    btnTree_ = makeButton(IDC_BTN_TREE, L"", L"☰");
    chkRecursive_ = CreateWindowExW(0, L"BUTTON", L"Sous-dossiers", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | BS_PUSHLIKE,
                                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_CHK_RECURSIVE), instance_, nullptr);
    Button_SetCheck(chkRecursive_, recursive_ ? BST_CHECKED : BST_UNCHECKED);
    chkRegex_ = CreateWindowExW(0, L"BUTTON", L".*", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | BS_PUSHLIKE, 0, 0, 0, 0,
                                hwnd_, reinterpret_cast<HMENU>(IDC_CHK_REGEX), instance_, nullptr);
    Button_SetCheck(chkRegex_, regex_ ? BST_CHECKED : BST_UNCHECKED);

    address_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0,
                               0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_ADDRESS), instance_, nullptr);
    search_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0,
                              0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH), instance_, nullptr);
    SendMessageW(address_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Chemin"));
    SendMessageW(search_, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(recursive_ ? (regex_ ? L"Regex dans les sous-dossiers" : L"Rechercher dans les sous-dossiers")
                                                     : (regex_ ? L"Filtrer par regex" : L"Filtrer le dossier (*.jpg;*.png)")));
    SendMessageW(search_, EM_LIMITTEXT, 200, 0);
    SHAutoComplete(address_, SHACF_FILESYS_DIRS | SHACF_AUTOSUGGEST_FORCE_ON | SHACF_AUTOAPPEND_FORCE_OFF);
    SetWindowSubclass(address_, EditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(search_, EditSubclassProc, 2, reinterpret_cast<DWORD_PTR>(this));

    tree_ = CreateWindowExW(0, WC_TREEVIEWW, L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS |
                                TVS_TRACKSELECT,
                            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_TREE), instance_, nullptr);
    TreeView_SetExtendedStyle(tree_, TVS_EX_DOUBLEBUFFER | TVS_EX_FADEINOUTEXPANDOS | TVS_EX_AUTOHSCROLL,
                              TVS_EX_DOUBLEBUFFER | TVS_EX_FADEINOUTEXPANDOS | TVS_EX_AUTOHSCROLL);

    preview_.Create(hwnd_, instance_, IDC_PREVIEW);
    CreatePane(0);
    CreatePane(1);

    // Infobulles de la barre d'outils.
    tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, instance_,
                               nullptr);
    const std::pair<HWND, const wchar_t*> tips[] = {
        {btnBack_, L"Précédent (Alt+Gauche)"},
        {btnFwd_, L"Suivant (Alt+Droite)"},
        {btnUp_, L"Dossier parent (Alt+Haut)"},
        {btnRefresh_, L"Actualiser (F5)"},
        {btnTree_, L"Arborescence des dossiers (Ctrl+Maj+E)"},
        {btnView_, L"Mode d'affichage (Ctrl+molette)"},
        {btnDual_, L"Double panneau (F9)"},
        {btnPreview_, L"Volet d'aperçu (Alt+P)"},
        {chkRecursive_, L"Rechercher aussi dans les sous-dossiers (Ctrl+Maj+F)"},
        {chkRegex_, L"Expressions régulières (Ctrl+Maj+R)"},
        {panes_[0].drives, L"Lecteur du panneau gauche (Alt+F1)"},
        {panes_[1].drives, L"Lecteur du panneau droit (Alt+F2)"},
    };
    for (const auto& [h, text] : tips) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(h);
        ti.lpszText = const_cast<LPWSTR>(text);
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    ApplyFonts();
}

void ExplorerWindow::CreatePane(int index) {
    Pane& p = panes_[index];
    p.tabs.Create(hwnd_, instance_, index == 0 ? IDC_TABS : IDC_TABS_RIGHT);
    p.drives = CreateWindowExW(0, WC_COMBOBOXW, L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST |
                                   CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
                               0, 0, 0, 0, hwnd_,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(index == 0 ? IDC_DRIVES : IDC_DRIVES_RIGHT)),
                               instance_, nullptr);
    p.list = CreateWindowExW(0, WC_LISTVIEWW, L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                                 LVS_EDITLABELS | LVS_SHAREIMAGELISTS,
                             0, 0, 0, 0, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(index == 0 ? IDC_LIST : IDC_LIST_RIGHT)),
                             instance_, nullptr);
    InitList(p.list);
    SetWindowSubclass(p.list, ListSubclassProc, static_cast<UINT_PTR>(index) + 1, reinterpret_cast<DWORD_PTR>(this));
    p.dropTarget = CreateFileDropTarget(this, index);
    RegisterDragDrop(p.list, p.dropTarget);
}

void ExplorerWindow::ApplyFonts() {
    HFONT oldFont = font_;
    HFONT oldIcon = iconFont_;
    const UINT dpi = GetDpiForWindow(hwnd_);
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
        font_ = CreateFontIndirectW(&ncm.lfMessageFont);
    } else {
        LOGFONTW lf{};
        lf.lfHeight = -Scale(12);
        wcscpy_s(lf.lfFaceName, L"Segoe UI");
        font_ = CreateFontIndirectW(&lf);
    }
    LOGFONTW lf{};
    lf.lfHeight = -Scale(iconFontOk_ ? 14 : 16);
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lf.lfFaceName, !iconFontOk_                      ? L"Segoe UI Symbol"
                            : FontExists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons"
                                                                : L"Segoe MDL2 Assets");
    iconFont_ = CreateFontIndirectW(&lf);

    // Réapplique la police à tous les enfants AVANT de supprimer l'ancienne
    // (auparavant, l'ancienne police était détruite alors que les contrôles l'utilisaient encore).
    const HWND withText[] = {address_,       search_,         tree_,     panes_[0].list,  panes_[1].list,
                             chkRecursive_,  chkRegex_,       tooltip_,  panes_[0].drives, panes_[1].drives};
    for (HWND h : withText) {
        if (h) {
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        }
    }
    panes_[0].tabs.SetFont(font_);
    panes_[1].tabs.SetFont(font_);
    preview_.SetFont(font_);
    if (oldFont) {
        DeleteObject(oldFont);
    }
    if (oldIcon) {
        DeleteObject(oldIcon);
    }
}

// =================================================================================================
// Boucle de messages
// =================================================================================================

LRESULT ExplorerWindow::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT handled = 0;
    if (pal_ && theme::HandleMenuBar(hwnd_, msg, wParam, lParam, *pal_, nullptr, &handled)) {
        return handled;
    }
    if (msg == WM_MEASUREITEM && OnDriveMeasureItem(reinterpret_cast<MEASUREITEMSTRUCT*>(lParam))) {
        return TRUE;
    }
    if (msg == WM_DRAWITEM && OnDriveDrawItem(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam))) {
        return TRUE;
    }
    if (HandleContextMenuMessage(msg, wParam, lParam, &handled)) {
        return handled;
    }

    switch (msg) {
    case WM_CREATE: {
        pal_ = &theme::Get(false);
        thumbs_.Start(hwnd_);
        CreateChildren();
        // Liste provisoire (lettres seules) immédiatement, détails en arrière-plan.
        for (const auto& d : EnumDrives()) {
            DriveInfo info;
            info.root = d;
            info.label = d.substr(0, 2);
            info.type = GetDriveTypeW(d.c_str());
            info.icon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
            drives_.push_back(std::move(info));
        }
        RebuildDriveCombos();
        RefreshDrives();
        InitTree();
        ApplyTheme();

        // Onglets : chemin de la ligne de commande, sinon ceux de la dernière session. Les chemins
        // sont vérifiés en arrière-plan : un onglet dont le dossier a disparu (ou un partage réseau
        // injoignable) est retiré à la réponse, sans bloquer l'ouverture de la fenêtre.
        for (int i = 0; i < 2; ++i) {
            std::vector<std::wstring> paths;
            const bool fromCommandLine = i == 0 && !startPath_.empty();
            if (fromCommandLine) {
                paths.push_back(startPath_);  // un fichier : ouvrir son dossier et le sélectionner
                savedActive_[0] = 0;
            } else {
                for (const auto& s : savedTabs_[i]) {
                    if (!s.empty()) {
                        paths.push_back(s);
                    }
                }
            }
            if (paths.empty()) {
                paths.push_back(KnownFolder(FOLDERID_Profile));
            }
            const int active = std::clamp(savedActive_[i], 0, static_cast<int>(paths.size()) - 1);
            for (size_t t = 0; t < paths.size(); ++t) {
                auto tab = std::make_unique<Tab>();
                tab->id = nextTabId_++;
                tab->view = defaultView_;
                panes_[i].tabList.push_back(std::move(tab));
            }
            panes_[i].active = active;
            for (size_t t = 0; t < paths.size(); ++t) {
                NavigateTab(*panes_[i].tabList[t], paths[t], true, {},
                            fromCommandLine ? NavFileMode::Select : NavFileMode::Open);
            }
            ShowTab(i);
        }
        activePane_ = 0;
        panes_[0].tabs.SetPaneActive(true);
        if (previewVisible_) {
            ShowWindow(preview_.Hwnd(), SW_SHOW);
        }
        Layout();
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
        UpdateWatches();
        return 0;
    }
    case WM_SIZE:
        Layout();
        return 0;
    case WM_ACTIVATE:
        // Sans ceci, revenir dans la fenêtre (Alt+Tab, barre des tâches) donnait le focus à la
        // fenêtre principale : Suppr, Ctrl+C, F2… ne faisaient plus rien avant un clic dans la liste.
        if (LOWORD(wParam) == WA_INACTIVE) {
            const HWND f = GetFocus();
            if (f && IsChild(hwnd_, f)) {
                lastFocus_ = f;
            }
        } else if (!HIWORD(wParam)) {  // pas si la fenêtre est réduite
            const HWND target = (lastFocus_ && IsWindow(lastFocus_) && IsChild(hwnd_, lastFocus_) &&
                                 IsWindowVisible(lastFocus_))
                                    ? lastFocus_
                                    : ActivePane().list;
            SetFocus(target);
        }
        return 0;
    case WM_SETFOCUS:
        if (!panes_[activePane_].tabList.empty()) {
            SetFocus(ActivePane().list);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = Scale(640);
        mmi->ptMinTrackSize.y = Scale(400);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ApplyFonts();
        for (int i = 0; i < 2; ++i) {
            panes_[i].appliedView = -1;  // recrée les listes de vignettes à la nouvelle taille
            ApplyView(i);
        }
        Layout();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lParam && CompareStringOrdinal(reinterpret_cast<const wchar_t*>(lParam), -1, L"ImmersiveColorSet", -1,
                                           TRUE) == CSTR_EQUAL) {
            if (themeMode_ == ThemeMode::System) {
                ApplyTheme();
            }
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        OnPaint();
        return 0;
    case WM_CTLCOLOREDIT:
        if (pal_) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, pal_->text);
            SetBkColor(hdc, pal_->edit);
            return reinterpret_cast<LRESULT>(theme::Brush(pal_->edit));
        }
        break;
    case WM_CTLCOLORLISTBOX:  // liste déroulante des lecteurs
        if (pal_) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, pal_->text);
            SetBkColor(hdc, pal_->window);
            return reinterpret_cast<LRESULT>(theme::Brush(pal_->window));
        }
        break;
    case WM_DEVICECHANGE:
        // Clé USB, carte mémoire… : regroupe les notifications (plusieurs par périphérique).
        if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE) {
            const auto* hdr = reinterpret_cast<const DEV_BROADCAST_HDR*>(lParam);
            if (hdr && hdr->dbch_devicetype == DBT_DEVTYP_VOLUME) {
                SetTimer(hwnd_, kTimerDevice, 500, nullptr);
            }
        }
        return TRUE;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wParam) == hwnd_ && LOWORD(lParam) == HTCLIENT) {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hwnd_, &pt);
            if (SplitterAt(pt) != Splitter::None) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        dragSplitter_ = SplitterAt(pt);
        if (dragSplitter_ != Splitter::None) {
            SetCapture(hwnd_);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (dragSplitter_ != Splitter::None) {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            const int x = GET_X_LPARAM(lParam);
            const int dpi = static_cast<int>(GetDpiForWindow(hwnd_));
            switch (dragSplitter_) {
            case Splitter::Tree:
                treeWidth_ = std::clamp(MulDiv(x, 96, dpi), 120, 1200);
                break;
            case Splitter::Preview:
                previewWidth_ = std::clamp(MulDiv(static_cast<int>(rc.right) - x, 96, dpi), 160, 1600);
                break;
            case Splitter::Panes: {
                const int left = rcSplitTree_.right;
                const int right = previewVisible_ ? rcSplitPreview_.left : rc.right;
                if (right - left > 0) {
                    paneRatio_ = std::clamp((x - left) * 1000 / (right - left), 150, 850);
                }
                break;
            }
            default:
                break;
            }
            Layout();
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (dragSplitter_ != Splitter::None) {
            dragSplitter_ = Splitter::None;
            ReleaseCapture();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        dragSplitter_ = Splitter::None;
        break;
    case WM_COMMAND:
        OnCommand(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
        return 0;
    case WM_NOTIFY:
        return OnNotify(reinterpret_cast<NMHDR*>(lParam));
    case WM_CONTEXTMENU:
        OnContextMenu(reinterpret_cast<HWND>(wParam), POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
    case WM_APPCOMMAND:
        switch (GET_APPCOMMAND_LPARAM(lParam)) {
        case APPCOMMAND_BROWSER_BACKWARD:
            GoBack();
            return TRUE;
        case APPCOMMAND_BROWSER_FORWARD:
            GoForward();
            return TRUE;
        case APPCOMMAND_BROWSER_REFRESH:
            Refresh(activePane_, ActiveTab());
            return TRUE;
        default:
            break;
        }
        break;
    case WM_INITMENU:
        UpdateMenuChecks();
        break;
    case WM_TIMER:
        OnTimer(wParam);
        return 0;
    case WM_ENUM_DONE:
        OnEnumDone(lParam);
        return 0;
    case WM_SEARCH_CHUNK:
        OnSearchChunk(lParam);
        return 0;
    case WM_SEARCH_DONE:
        OnSearchDone(lParam);
        return 0;
    case WM_THUMB_DONE:
        OnThumbDone(lParam);
        return 0;
    case WM_FILEOP_DONE:
        OnFileOpDone(lParam);
        return 0;
    case WM_DIRSIZE_DONE:
        OnDirSizeDone(lParam);
        return 0;
    case WM_DRIVES_DONE:
        OnDrivesDone(lParam);
        return 0;
    case WM_NAV_RESOLVED:
        OnNavResolved(lParam);
        return 0;
    case WM_TREE_CHILDREN:
        OnTreeChildren(lParam);
        return 0;
    case WM_SHELL_CHANGE: {
        PIDLIST_ABSOLUTE* pidls = nullptr;
        LONG event = 0;
        HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wParam), static_cast<DWORD>(lParam), &pidls,
                                                &event);
        if (lock) {
            SHChangeNotification_Unlock(lock);
        }
        // Pas de réarmement à chaque événement : un fichier écrit en continu ne doit pas
        // repousser l'actualisation indéfiniment.
        if (!autoRefreshPending_) {
            autoRefreshPending_ = true;
            SetTimer(hwnd_, kTimerAutoRefresh, 400, nullptr);
        }
        return 0;
    }
    case WM_CLOSE: {
        // Sécurité : quitter tuerait les threads de copie en plein travail (fichiers partiels).
        if (closePrompt_ || closeWhenIdle_) {
            return 0;  // question déjà affichée, ou fermeture déjà programmée
        }
        const int running = fileOps_.Running();
        if (running > 0) {
            const std::wstring text = std::to_wstring(running) +
                                      L" opération(s) sur des fichiers en cours.\n\n"
                                      L"La fenêtre sera fermée automatiquement une fois les opérations terminées.\n"
                                      L"Fermer à la fin des opérations ?";
            closePrompt_ = true;
            const int answer = MessageBoxW(hwnd_, text.c_str(), L"Native Explorer", MB_ICONQUESTION | MB_YESNO);
            closePrompt_ = false;
            if (answer == IDYES) {
                SaveSettings();
                // Les opérations ont pu se terminer pendant la question (leur fin est traitée par la
                // boucle du dialogue) : sans ce test, la fenêtre restait cachée sans jamais se fermer.
                if (fileOps_.Running() == 0) {
                    DestroyWindow(hwnd_);
                    return 0;
                }
                closeWhenIdle_ = true;
                ShowWindow(hwnd_, SW_HIDE);
            }
            return 0;
        }
        SaveSettings();
        DestroyWindow(hwnd_);
        return 0;
    }
    case WM_QUERYENDSESSION:
        return fileOps_.Running() > 0 ? FALSE : TRUE;
    case WM_DESTROY:
        for (auto& p : panes_) {
            for (auto& t : p.tabList) {
                CancelSearch(*t);
                CancelDirSizes(*t);
            }
            if (p.list) {
                RevokeDragDrop(p.list);
            }
            if (p.dropTarget) {
                p.dropTarget->Release();
                p.dropTarget = nullptr;
            }
        }
        if (notifyId_) {
            SHChangeNotifyDeregister(notifyId_);
            notifyId_ = 0;
        }
        thumbs_.Stop();
        for (auto& p : panes_) {
            if (p.thumbList) {
                ListView_SetImageList(p.list, nullptr, LVSIL_NORMAL);
                ImageList_Destroy(p.thumbList);
                p.thumbList = nullptr;
            }
        }
        preview_.Destroy();
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY:
        if (font_) {
            DeleteObject(font_);
            font_ = nullptr;
        }
        if (iconFont_) {
            DeleteObject(iconFont_);
            iconFont_ = nullptr;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

LRESULT CALLBACK ExplorerWindow::ListSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<ExplorerWindow*>(ref);
    const int pane = static_cast<int>(id) - 1;
    switch (m) {
    case WM_NOTIFY: {
        auto* hdr = reinterpret_cast<NMHDR*>(l);
        if (hdr->code == NM_CUSTOMDRAW && hdr->hwndFrom == ListView_GetHeader(h) && self->pal_ && self->pal_->dark) {
            auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(l);
            if (cd->dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                SetTextColor(cd->hdc, self->pal_->text);
                return CDRF_DODEFAULT;
            }
        }
        break;
    }
    case WM_CTLCOLOREDIT:
        if (self->pal_) {
            HDC hdc = reinterpret_cast<HDC>(w);
            SetTextColor(hdc, self->pal_->text);
            SetBkColor(hdc, self->pal_->edit);
            return reinterpret_cast<LRESULT>(theme::Brush(self->pal_->edit));
        }
        break;
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(w) & MK_CONTROL) {
            self->CycleView(pane, GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1);
            return 0;
        }
        break;
    case WM_MBUTTONUP: {
        // Clic du milieu sur un dossier : l'ouvrir dans un nouvel onglet.
        LVHITTESTINFO hit{};
        hit.pt = POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const int idx = ListView_HitTest(h, &hit);
        Tab& t = self->panes_[pane].Cur();
        if (idx >= 0 && idx < static_cast<int>(t.viewItems.size()) && t.viewItems[static_cast<size_t>(idx)].isDir) {
            self->NewTab(pane, t.viewItems[static_cast<size_t>(idx)].path, false);
        }
        return 0;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, ListSubclassProc, id);
        break;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

LRESULT CALLBACK ExplorerWindow::EditSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<ExplorerWindow*>(ref);
    const bool isAddress = id == 1;
    switch (m) {
    case WM_KEYDOWN:
        if (w == VK_RETURN) {
            if (isAddress) {
                self->Navigate(self->activePane_, WindowText(h), true);
                SetFocus(self->ActivePane().list);
            } else if (self->recursive_) {
                KillTimer(self->hwnd_, kTimerSearch);
                Tab& t = self->ActiveTab();
                if (!t.filter.empty()) {
                    self->StartSearch(self->activePane_, t, t.filter);
                }
            } else {
                SetFocus(self->ActivePane().list);
            }
            return 0;
        }
        if (w == VK_ESCAPE) {
            if (isAddress) {
                self->UpdateAddress();
                SetFocus(self->ActivePane().list);
            } else if (GetWindowTextLengthW(h) > 0) {
                SetWindowTextW(h, L"");
            } else {
                SetFocus(self->ActivePane().list);
            }
            return 0;
        }
        if (w == VK_DOWN && !isAddress) {
            SetFocus(self->ActivePane().list);
            return 0;
        }
        break;
    case WM_CHAR:
        if (w == L'\r' || w == 27) {
            return 0;  // évite le bip des contrôles EDIT mono-ligne
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, EditSubclassProc, id);
        break;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

void ExplorerWindow::OnCommand(int id, int code, HWND ctrl) {
    if (ctrl && ctrl == search_) {
        if (code == EN_CHANGE && !suppressSearchChange_) {
            OnSearchTextChanged();
        }
        return;
    }
    if (ctrl && ctrl == address_) {
        return;
    }
    if (ctrl && ctrl == chkRecursive_) {
        if (code == BN_CLICKED) {
            SetRecursive(Button_GetCheck(chkRecursive_) == BST_CHECKED);
        }
        return;
    }
    if (ctrl && ctrl == chkRegex_) {
        if (code == BN_CLICKED) {
            SetRegex(Button_GetCheck(chkRegex_) == BST_CHECKED);
        }
        return;
    }
    for (int i = 0; i < 2; ++i) {
        if (!ctrl || ctrl != panes_[i].drives) {
            continue;
        }
        const bool dropped = SendMessageW(ctrl, CB_GETDROPPEDSTATE, 0, 0) != 0;
        switch (code) {
        case CBN_DROPDOWN:
            SetActivePane(i, false);
            RefreshDrives();  // lecteurs réseau connectés depuis, etc.
            break;
        case CBN_SELENDOK:
            if (dropped) {  // choix dans la liste ouverte : navigation immédiate
                KillTimer(hwnd_, kTimerDriveNav);
                NavigateToDrive(i, ComboBox_GetCurSel(ctrl));
                SetFocus(panes_[i].list);
            }
            break;
        case CBN_SELCHANGE:
            if (!dropped) {
                // Flèches sur la liste fermée : navigation différée (comme dans l'arborescence).
                pendingDrivePane_ = i;
                SetTimer(hwnd_, kTimerDriveNav, 300, nullptr);
            }
            break;
        case CBN_CLOSEUP:
            if (drivesDirty_) {
                drivesDirty_ = false;
                RebuildDriveCombos();
            }
            break;
        case CBN_SELENDCANCEL:
            UpdateDriveCombo(i);
            break;
        default:
            break;
        }
        return;
    }

    Pane& pane = ActivePane();
    Tab& tab = pane.Cur();
    switch (id) {
    case IDC_BTN_BACK:
    case IDM_GO_BACK:
        GoBack();
        break;
    case IDC_BTN_FWD:
    case IDM_GO_FORWARD:
        GoForward();
        break;
    case IDC_BTN_UP:
    case IDM_GO_UP:
        GoUp();
        break;
    case IDC_BTN_REFRESH:
    case IDM_REFRESH:
        Refresh(activePane_, tab);
        break;
    case IDC_BTN_VIEW: {
        RECT r{};
        GetWindowRect(btnView_, &r);
        HMENU menu = CreatePopupMenu();
        const wchar_t* names[] = {L"Grandes icônes", L"Icônes moyennes", L"Petites icônes", L"Liste", L"Détails"};
        for (int i = 0; i < 5; ++i) {
            AppendMenuW(menu, MF_STRING | (static_cast<int>(tab.view) == i ? MF_CHECKED : 0),
                        static_cast<UINT_PTR>(IDM_VIEW_LARGE + i), names[i]);
        }
        TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_TOPALIGN, r.right, r.bottom, hwnd_, nullptr);
        DestroyMenu(menu);
        break;
    }
    case IDC_BTN_TREE:
    case IDM_TOGGLE_TREE:
        SetTreeVisible(!treeVisible_);
        break;
    case IDC_BTN_DUAL:
    case IDM_TOGGLE_DUAL:
        SetDualPane(!dual_);
        break;
    case IDC_BTN_PREVIEW:
    case IDM_TOGGLE_PREVIEW:
        SetPreviewVisible(!previewVisible_);
        break;
    case IDM_VIEW_LARGE:
    case IDM_VIEW_MEDIUM:
    case IDM_VIEW_SMALL:
    case IDM_VIEW_LIST:
    case IDM_VIEW_DETAILS:
        SetView(static_cast<ViewMode>(id - IDM_VIEW_LARGE));
        break;
    case IDM_THEME_SYSTEM:
    case IDM_THEME_LIGHT:
    case IDM_THEME_DARK:
        themeMode_ = static_cast<ThemeMode>(id - IDM_THEME_SYSTEM);
        ApplyTheme();
        break;
    case IDM_EXIT:
        SendMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    case IDM_TOGGLE_HIDDEN:
        showHidden_ = !showHidden_;
        UpdateMenuChecks();
        RefreshAll();
        break;
    case IDM_FOCUS_ADDRESS:
        SetFocus(address_);
        SendMessageW(address_, EM_SETSEL, 0, -1);
        break;
    case IDM_FOCUS_SEARCH:
    case IDM_FOCUS_FILTER:
        SetFocus(search_);
        SendMessageW(search_, EM_SETSEL, 0, -1);
        break;
    case IDM_SEARCH:
        SetRecursive(true);
        SetFocus(search_);
        SendMessageW(search_, EM_SETSEL, 0, -1);
        break;
    case IDM_SELECT_ALL:
        ListView_SetItemState(pane.list, -1, LVIS_SELECTED, LVIS_SELECTED);
        break;
    case IDM_DELETE:
        DeleteSelection(false);
        break;
    case IDM_DELETE_PERMANENT:
        DeleteSelection(true);
        break;
    case IDM_RENAME:
        RenameSelection();
        break;
    case IDM_COPY:
        CopySelection(false);
        break;
    case IDM_CUT:
        CopySelection(true);
        break;
    case IDM_PASTE:
        Paste();
        break;
    case IDM_PROPERTIES: {
        auto paths = SelectedPaths(activePane_);
        if (paths.size() > 1) {
            ComPtr<IDataObject> data;
            if (SUCCEEDED(CreateDataObjectForPaths(hwnd_, paths, data.Put())) && data) {
                SHMultiFileProperties(data.Get(), 0);
            }
        } else if (paths.size() == 1) {
            ShowProperties(hwnd_, paths[0]);
        } else if (!tab.path.empty()) {
            ShowProperties(hwnd_, tab.path);
        }
        break;
    }
    case IDM_COPY_PATH: {
        auto paths = SelectedPaths(activePane_);
        if (paths.empty() && !tab.path.empty()) {
            paths.push_back(tab.path);
        }
        std::wstring text;
        for (size_t i = 0; i < paths.size(); ++i) {
            if (i) {
                text += L"\r\n";
            }
            text += paths[i];
        }
        if (!text.empty()) {
            CopyTextToClipboard(hwnd_, text);
        }
        break;
    }
    case IDM_NEW_FOLDER:
        NewFolder();
        break;
    case IDM_OPEN_TERMINAL:
        OpenTerminalHere(tab.path);
        break;
    case IDM_NEW_TAB:
        NewTab(activePane_, tab.path, true);
        break;
    case IDM_CLOSE_TAB:
        CloseTab(activePane_, pane.active);
        break;
    case IDM_NEXT_TAB:
    case IDM_PREV_TAB: {
        const int n = static_cast<int>(pane.tabList.size());
        if (n > 1) {
            SelectTab(activePane_, (pane.active + (id == IDM_NEXT_TAB ? 1 : n - 1)) % n);
        }
        break;
    }
    case IDM_SWITCH_PANE:
        if (dual_) {
            SetActivePane(OtherPaneIndex(), true);
        } else {
            SetFocus((GetFocus() == tree_ || !treeVisible_) ? pane.list : tree_);
        }
        break;
    case IDM_COPY_OTHER:
        TransferToOtherPane(false);
        break;
    case IDM_MOVE_OTHER:
        TransferToOtherPane(true);
        break;
    case IDM_UNDO:
        UndoLast();
        break;
    case IDM_DRIVE_LEFT:
        OpenDriveList(0);
        break;
    case IDM_DRIVE_RIGHT:
        OpenDriveList(1);
        break;
    case IDM_FOLDER_SIZES: {
        if (tab.searchMode) {
            MessageBeep(MB_OK);
            break;
        }
        std::vector<std::wstring> dirs;
        for (const auto& it : tab.viewItems) {
            if (it.isDir) {
                dirs.push_back(it.path);
            }
        }
        StartDirSizes(activePane_, tab, dirs);
        break;
    }
    case IDM_TOGGLE_REGEX:
        SetRegex(!regex_);
        break;
    case IDM_HELP_SHORTCUTS:
    case IDM_HELP_SEARCH:
    case IDM_HELP_ABOUT:
        ShowHelp(id);
        break;
    case IDM_ESCAPE:
        if (tab.searching) {
            CancelSearch(tab);
            UpdateStatus();
        } else if (tab.searchMode || !tab.filter.empty()) {
            SetWindowTextW(search_, L"");  // EN_CHANGE => sortie de la recherche
        }
        break;
    default:
        break;
    }
}

LRESULT ExplorerWindow::OnNotify(NMHDR* hdr) {
    for (int i = 0; i < 2; ++i) {
        Pane& p = panes_[i];
        if (hdr->hwndFrom == p.list) {
            return OnListNotify(i, hdr);
        }
        if (hdr->hwndFrom == p.tabs.Hwnd()) {
            const auto* nm = reinterpret_cast<NMTABSTRIP*>(hdr);
            SetActivePane(i, false);
            switch (hdr->code) {
            case TSN_SELECT:
                SelectTab(i, nm->index);
                break;
            case TSN_CLOSE:
                CloseTab(i, nm->index);
                break;
            case TSN_NEW:
                NewTab(i, p.Cur().path, true);
                break;
            default:
                break;
            }
            SetFocus(p.list);
            return 0;
        }
    }
    if (hdr->hwndFrom == tree_) {
        return OnTreeNotify(hdr);
    }
    if (hdr->code == NM_CUSTOMDRAW) {
        const HWND buttons[] = {btnBack_, btnFwd_,     btnUp_,   btnRefresh_,   btnView_,
                                btnDual_, btnPreview_, btnTree_, chkRecursive_, chkRegex_};
        for (HWND b : buttons) {
            if (hdr->hwndFrom == b) {
                return OnButtonCustomDraw(reinterpret_cast<NMCUSTOMDRAW*>(hdr));
            }
        }
    }
    return 0;
}

LRESULT ExplorerWindow::OnListNotify(int paneIndex, NMHDR* hdr) {
    Pane& p = panes_[paneIndex];
    Tab& t = p.Cur();
    switch (hdr->code) {
    case LVN_GETDISPINFOW: {
        auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
        const int i = di->item.iItem;
        if (i < 0 || i >= static_cast<int>(t.viewItems.size())) {
            return 0;
        }
        const FileItem& it = t.viewItems[static_cast<size_t>(i)];
        if (di->item.mask & LVIF_IMAGE) {
            // Seuls les éléments visibles passent par ici : les vignettes sont demandées à la volée.
            di->item.iImage = UsesThumbnails(paneIndex) ? ImageFor(paneIndex, it) : it.iconIndex;
        }
        if (di->item.mask & LVIF_STATE) {
            UINT state = 0;
            if (i == p.dropHighlight) {
                state |= LVIS_DROPHILITED;
            }
            if (it.attributes & FILE_ATTRIBUTE_HIDDEN) {
                state |= LVIS_CUT;  // éléments cachés grisés, comme dans l'Explorateur
            }
            di->item.state = (di->item.state & ~di->item.stateMask) | (state & di->item.stateMask);
        }
        if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0) {
            std::wstring text;
            switch (di->item.iSubItem) {
            case kColName:
                text = it.name;
                break;
            case kColDate:
                text = FormatFileTime(it.modified);
                break;
            case kColType:
                text = it.typeName;
                break;
            case kColSize:
                if (!it.isDir) {
                    text = FormatSize(it.size);
                } else if (it.dirSizeState == 1) {
                    text = L"…";
                } else if (it.dirSizeState == 2) {
                    text = FormatSize(it.size);
                } else if (it.dirSizeState == 3) {
                    text = L"≥ " + FormatSize(it.size);  // certains sous-dossiers illisibles
                }
                break;
            case kColLocation:
                text = it.location;
                break;
            default:
                break;
            }
            wcsncpy_s(di->item.pszText, static_cast<size_t>(di->item.cchTextMax), text.c_str(), _TRUNCATE);
        }
        return 0;
    }
    case LVN_ODFINDITEMW: {
        auto* fi = reinterpret_cast<NMLVFINDITEMW*>(hdr);
        if ((fi->lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) && fi->lvfi.psz) {
            return FindItem(paneIndex, fi->iStart, fi->lvfi.psz, (fi->lvfi.flags & LVFI_PARTIAL) != 0);
        }
        return -1;
    }
    case NM_SETFOCUS:
        SetActivePane(paneIndex, false);
        return 0;
    case LVN_ITEMACTIVATE:
        // Seul LVN_ITEMACTIVATE ouvre l'élément : traiter aussi NM_DBLCLK / Entrée l'ouvrait deux fois.
        SetActivePane(paneIndex, false);
        OpenSelection();
        return 0;
    case LVN_KEYDOWN: {
        auto* kd = reinterpret_cast<NMLVKEYDOWN*>(hdr);
        if (kd->wVKey == VK_BACK) {
            GoUp();
        }
        return 0;
    }
    case LVN_COLUMNCLICK: {
        auto* lv = reinterpret_cast<NMLISTVIEW*>(hdr);
        if (t.sortCol == lv->iSubItem) {
            t.sortAsc = !t.sortAsc;
        } else {
            t.sortCol = lv->iSubItem;
            t.sortAsc = true;
        }
        UpdateSortHeader(paneIndex);
        ApplyFilterAndSort(paneIndex, t, nullptr);
        return 0;
    }
    case LVN_ITEMCHANGED:
        if (paneIndex == activePane_) {
            SetTimer(hwnd_, kTimerSelection, 60, nullptr);
        }
        return 0;
    case LVN_BEGINDRAG:
    case LVN_BEGINRDRAG:
        BeginDrag(paneIndex, hdr->code == LVN_BEGINRDRAG);
        return 0;
    case LVN_BEGINLABELEDITW: {
        auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
        const int i = di->item.iItem;
        if (i < 0 || i >= static_cast<int>(t.viewItems.size())) {
            return TRUE;
        }
        HWND edit = ListView_GetEditControl(p.list);
        if (edit) {
            SendMessageW(edit, EM_LIMITTEXT, 255, 0);
            theme::ApplyControl(edit, dark_, nullptr, L"DarkMode_CFD");
            const FileItem& it = t.viewItems[static_cast<size_t>(i)];
            const size_t dot = it.name.find_last_of(L'.');
            if (!it.isDir && dot != std::wstring::npos && dot > 0) {
                // Comme l'Explorateur : sélectionner le nom sans l'extension.
                PostMessageW(edit, EM_SETSEL, 0, static_cast<LPARAM>(dot));
            }
        }
        return FALSE;
    }
    case LVN_ENDLABELEDITW: {
        auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
        const int i = di->item.iItem;
        if (!di->item.pszText || i < 0 || i >= static_cast<int>(t.viewItems.size())) {
            return FALSE;
        }
        // Copies et non références : RenameItem fait tourner une boucle de messages pendant
        // laquelle viewItems peut être réalloué (résultats de recherche, actualisation).
        const std::wstring oldName = t.viewItems[static_cast<size_t>(i)].name;
        const std::wstring oldPath = t.viewItems[static_cast<size_t>(i)].path;
        const std::uint64_t tabId = t.id;
        const std::wstring name = Trim(di->item.pszText);
        if (name.empty() || name == oldName) {
            return FALSE;
        }
        // Sécurité : un nom contenant "\" ou "..\" déplaçait auparavant le fichier ailleurs (MoveFileW).
        if (!IsValidFileName(name)) {
            MessageBoxW(hwnd_,
                        L"Nom invalide.\n\nUn nom de fichier ne peut pas contenir les caractères suivants :\n"
                        L"\\ / : * ? \" < > |\net ne peut pas se terminer par un espace ou un point.",
                        L"Renommer", MB_ICONWARNING | MB_OK);
            return FALSE;
        }
        if (!RenameItem(hwnd_, oldPath, name)) {
            return FALSE;
        }
        const std::wstring newPath = JoinPath(ParentPath(oldPath), name);
        UndoRecord undo;
        undo.type = UndoType::MoveBack;
        undo.label = L"le renommage de « " + oldName + L" »";
        undo.items.push_back(FileOpItem{newPath, ParentPath(oldPath), oldName, {}});
        PushUndo(std::move(undo));
        // L'onglet peut avoir été fermé ou rechargé entre-temps : on le retrouve par son identifiant.
        int pi = 0;
        Tab* tab = nullptr;
        if (!FindTab(tabId, &pi, &tab)) {
            return FALSE;
        }
        auto update = [&](std::vector<FileItem>& list) {
            for (auto& f : list) {
                if (EqualsPath(f.path, oldPath)) {
                    f.name = name;
                    f.path = newPath;
                    FillShellInfo(f);
                    return;
                }
            }
        };
        update(tab->viewItems);
        update(tab->allItems);
        if (IsDisplayed(pi, *tab)) {
            InvalidateRect(panes_[pi].list, nullptr, FALSE);
        }
        return TRUE;
    }
    default:
        break;
    }
    return 0;
}

LRESULT ExplorerWindow::OnTreeNotify(NMHDR* hdr) {
    switch (hdr->code) {
    case TVN_ITEMEXPANDINGW: {
        auto* tv = reinterpret_cast<NMTREEVIEWW*>(hdr);
        if (tv->action & TVE_EXPAND) {
            PopulateTreeChildren(tv->itemNew.hItem);
        }
        return 0;
    }
    case TVN_SELCHANGEDW: {
        if (ignoreTreeSel_) {
            return 0;
        }
        auto* tv = reinterpret_cast<NMTREEVIEWW*>(hdr);
        const auto* node = reinterpret_cast<TreeNode*>(tv->itemNew.lParam);
        if (!node || node->path.empty()) {
            return 0;
        }
        if (tv->action == TVC_BYKEYBOARD) {
            // Navigation différée au clavier : parcourir l'arbre avec les flèches ne doit pas
            // lancer une énumération (éventuellement réseau) à chaque touche.
            pendingTreeNav_ = tv->itemNew.hItem;
            SetTimer(hwnd_, kTimerTreeNav, 300, nullptr);
        } else {
            Navigate(activePane_, node->path, true);
        }
        return 0;
    }
    case TVN_DELETEITEMW: {
        auto* tv = reinterpret_cast<NMTREEVIEWW*>(hdr);
        if (tv->itemOld.hItem == pendingTreeNav_) {
            pendingTreeNav_ = nullptr;
        }
        auto* node = reinterpret_cast<TreeNode*>(tv->itemOld.lParam);
        if (node) {
            treeItems_.erase(node->id);
        }
        delete node;
        return 0;
    }
    default:
        break;
    }
    return 0;
}

LRESULT ExplorerWindow::OnButtonCustomDraw(NMCUSTOMDRAW* cd) {
    if (cd->dwDrawStage != CDDS_PREERASE && cd->dwDrawStage != CDDS_PREPAINT) {
        return CDRF_DODEFAULT;
    }
    const Palette& pal = pal_ ? *pal_ : theme::Get(false);
    HWND b = cd->hdr.hwndFrom;
    const bool hot = (cd->uItemState & CDIS_HOT) != 0;
    const bool pressed = (cd->uItemState & CDIS_SELECTED) != 0;
    const bool disabled = (cd->uItemState & CDIS_DISABLED) != 0;
    const bool checked = ((b == chkRecursive_ || b == chkRegex_) && Button_GetCheck(b) == BST_CHECKED) ||
                         (b == btnDual_ && dual_) ||
                         (b == btnPreview_ && previewVisible_) || (b == btnTree_ && treeVisible_);

    RECT r = cd->rc;
    FillRect(cd->hdc, &r, theme::Brush(pal.chrome));
    COLORREF bg = pal.chrome;
    if (!disabled) {
        if (pressed) {
            bg = pal.pressed;
        } else if (hot) {
            bg = pal.hover;
        } else if (checked) {
            bg = pal.hover;
        }
    }
    if (bg != pal.chrome) {
        HGDIOBJ oldBrush = SelectObject(cd->hdc, theme::Brush(bg));
        HGDIOBJ oldPen = SelectObject(cd->hdc, GetStockObject(NULL_PEN));
        RoundRect(cd->hdc, r.left, r.top, r.right + 1, r.bottom + 1, Scale(8), Scale(8));
        SelectObject(cd->hdc, oldPen);
        SelectObject(cd->hdc, oldBrush);
    }
    if (checked) {
        RECT bar{r.left + Scale(8), r.bottom - Scale(3), r.right - Scale(8), r.bottom - Scale(1)};
        FillRect(cd->hdc, &bar, theme::Brush(pal.accent));
    }
    const std::wstring text = WindowText(b);
    HGDIOBJ oldFont = SelectObject(cd->hdc, (b == chkRecursive_ || b == chkRegex_) ? font_ : iconFont_);
    SetBkMode(cd->hdc, TRANSPARENT);
    SetTextColor(cd->hdc, disabled ? pal.border : (checked ? pal.accent : pal.text));
    DrawTextW(cd->hdc, text.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(cd->hdc, oldFont);
    return CDRF_SKIPDEFAULT;
}

void ExplorerWindow::OnContextMenu(HWND from, POINT screenPt) {
    if (from == tree_) {
        HTREEITEM item = nullptr;
        if (screenPt.x == -1 && screenPt.y == -1) {
            item = TreeView_GetSelection(tree_);
            RECT r{};
            if (item && TreeView_GetItemRect(tree_, item, &r, TRUE)) {
                screenPt = POINT{r.left, r.bottom};
                ClientToScreen(tree_, &screenPt);
            }
        } else {
            TVHITTESTINFO hit{};
            hit.pt = screenPt;
            ScreenToClient(tree_, &hit.pt);
            item = TreeView_HitTest(tree_, &hit);
        }
        const std::wstring path = TreeItemPath(item);
        if (!path.empty() && !ParentPath(path).empty()) {
            const ContextMenuResult res = ShowShellContextMenu(hwnd_, {path}, screenPt, ParentPath(path), false);
            if (res.verb == L"copy" || res.verb == L"cut") {
                CopyPathsToClipboard(hwnd_, {path}, res.verb == L"cut");
            } else if (res.verb == L"paste") {
                PasteInto(path);
            } else if (res.verb == L"delete") {
                StartDelete({path}, res.shift);
            }
        }
        return;
    }

    int paneIndex = -1;
    for (int i = 0; i < 2; ++i) {
        if (from == panes_[i].list) {
            paneIndex = i;
        }
    }
    if (paneIndex < 0) {
        return;
    }
    SetActivePane(paneIndex, false);
    Pane& p = panes_[paneIndex];
    Tab& t = p.Cur();

    if (screenPt.x == -1 && screenPt.y == -1) {
        // Touche Menu / Maj+F10 : menu à la position de l'élément ciblé.
        const int focus = ListView_GetNextItem(p.list, -1, LVNI_FOCUSED | LVNI_SELECTED);
        RECT r{};
        if (focus >= 0 && ListView_GetItemRect(p.list, focus, &r, LVIR_LABEL)) {
            screenPt = POINT{r.left, r.bottom};
        } else {
            screenPt = POINT{Scale(8), Scale(8)};
        }
        ClientToScreen(p.list, &screenPt);
    } else {
        LVHITTESTINFO hit{};
        hit.pt = screenPt;
        ScreenToClient(p.list, &hit.pt);
        const int idx = ListView_HitTest(p.list, &hit);
        if (idx < 0) {
            ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED);
        } else if ((ListView_GetItemState(p.list, idx, LVIS_SELECTED) & LVIS_SELECTED) == 0) {
            ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(p.list, idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }

    const auto idx = SelectedIndices(paneIndex);
    const auto paths = SelectedPaths(paneIndex);
    const bool background = paths.empty();
    if (!background && ShowMultiFolderMenu(paneIndex, paths, screenPt)) {
        return;
    }
    std::vector<std::wstring> selectedDirs;
    for (int i : idx) {
        if (t.viewItems[static_cast<size_t>(i)].isDir) {
            selectedDirs.push_back(t.viewItems[static_cast<size_t>(i)].path);
        }
    }
    const std::uint64_t tabId = t.id;
    std::vector<ContextMenuExtra> extras;
    if (idx.size() == 1 && t.viewItems[static_cast<size_t>(idx[0])].isDir) {
        extras.push_back({kCmdNewTab, L"Ouvrir dans un nouvel onglet"});
        if (dual_) {
            extras.push_back({kCmdOtherPane, L"Ouvrir dans l'autre panneau"});
        }
    }
    if (idx.size() == 1 && t.searchMode) {
        extras.push_back({kCmdOpenLocation, L"Ouvrir l'emplacement"});
    }
    if (!selectedDirs.empty()) {
        extras.push_back({kCmdFolderSize, L"Calculer la taille"});
    }
    const std::wstring folder = t.path;
    const ContextMenuResult res = ShowShellContextMenu(hwnd_, paths, screenPt, t.path, background, extras);
    if (res.verb == L"rename") {
        RenameSelection();
    } else if (res.verb == L"copy" || res.verb == L"cut") {
        CopyPathsToClipboard(hwnd_, paths, res.verb == L"cut");
    } else if (res.verb == L"paste") {
        // "Coller" sur un dossier colle dedans, sur le fond de la liste dans le dossier courant.
        PasteInto(paths.size() == 1 && selectedDirs.size() == 1 ? paths[0] : folder);
    } else if (res.verb == L"delete") {
        StartDelete(paths, res.shift);
    } else if (res.extraCommand == kCmdFolderSize) {
        int pi = 0;
        Tab* tab = nullptr;
        if (FindTab(tabId, &pi, &tab)) {
            StartDirSizes(pi, *tab, selectedDirs);
        }
    } else if (res.extraCommand == kCmdNewTab && !paths.empty()) {
        NewTab(paneIndex, paths[0], true);
    } else if (res.extraCommand == kCmdOtherPane && !paths.empty()) {
        Navigate(OtherPaneIndex(), paths[0], true);
    } else if (res.extraCommand == kCmdOpenLocation && !paths.empty()) {
        Navigate(paneIndex, ParentPath(paths[0]), true, paths[0]);
    } else if (res.invoked && !autoRefreshPending_) {
        autoRefreshPending_ = true;
        SetTimer(hwnd_, kTimerAutoRefresh, 500, nullptr);
    }
}

void ExplorerWindow::OnTimer(UINT_PTR id) {
    switch (id) {
    case kTimerSelection:
        KillTimer(hwnd_, kTimerSelection);
        UpdateStatus();
        UpdatePreview();
        break;
    case kTimerSearch: {
        KillTimer(hwnd_, kTimerSearch);
        Tab& t = ActiveTab();
        if (recursive_ && !t.filter.empty()) {
            StartSearch(activePane_, t, t.filter);
        }
        break;
    }
    case kTimerAutoRefresh: {
        // Ne pas recharger la liste pendant un renommage (l'éditeur serait détruit).
        for (auto& p : panes_) {
            if (ListView_GetEditControl(p.list)) {
                return;  // le minuteur reste actif : nouvel essai plus tard
            }
        }
        KillTimer(hwnd_, kTimerAutoRefresh);
        autoRefreshPending_ = false;
        for (int i = 0; i < 2; ++i) {
            Pane& p = panes_[i];
            for (int k = 0; k < static_cast<int>(p.tabList.size()); ++k) {
                Tab& t = *p.tabList[static_cast<size_t>(k)];
                if (t.searchMode || t.path.empty()) {
                    continue;
                }
                if (k == p.active && (i == 0 || dual_)) {
                    if (!t.loading) {
                        BeginEnum(i, t);
                    }
                } else {
                    t.stale = true;
                }
            }
        }
        break;
    }
    case kTimerThumbRedraw:
        KillTimer(hwnd_, kTimerThumbRedraw);
        thumbRedrawPending_ = false;
        for (int i = 0; i < 2; ++i) {
            if (UsesThumbnails(i) && IsWindowVisible(panes_[i].list)) {
                InvalidateRect(panes_[i].list, nullptr, FALSE);
            }
        }
        break;
    case kTimerDriveNav:
        KillTimer(hwnd_, kTimerDriveNav);
        if (pendingDrivePane_ >= 0) {
            const int pane = pendingDrivePane_;
            pendingDrivePane_ = -1;
            NavigateToDrive(pane, ComboBox_GetCurSel(panes_[pane].drives));
        }
        break;
    case kTimerFlash:
        KillTimer(hwnd_, kTimerFlash);
        flash_.clear();
        UpdateStatus();
        break;
    case kTimerDevice:
        KillTimer(hwnd_, kTimerDevice);
        RefreshDrives();
        break;
    case kTimerTreeNav: {
        KillTimer(hwnd_, kTimerTreeNav);
        const std::wstring path = TreeItemPath(pendingTreeNav_);
        pendingTreeNav_ = nullptr;
        if (!path.empty()) {
            Navigate(activePane_, path, true);
        }
        break;
    }
    default:
        break;
    }
}

void ExplorerWindow::OnPaint() {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    const Palette& pal = pal_ ? *pal_ : theme::Get(false);
    FillRect(hdc, &ps.rcPaint, theme::Brush(pal.chrome));

    RECT line{rcToolbar_.left, rcToolbar_.bottom - 1, rcToolbar_.right, rcToolbar_.bottom};
    FillRect(hdc, &line, theme::Brush(pal.border));
    const RECT* splits[] = {&rcSplitTree_, &rcSplitPanes_, &rcSplitPreview_};
    for (const RECT* s : splits) {
        if (s->right > s->left) {
            const int mid = (s->left + s->right) / 2;
            RECT r{mid, s->top, mid + 1, s->bottom};
            FillRect(hdc, &r, theme::Brush(pal.border));
        }
    }
    RECT statusLine{rcStatus_.left, rcStatus_.top, rcStatus_.right, rcStatus_.top + 1};
    FillRect(hdc, &statusLine, theme::Brush(pal.border));

    HGDIOBJ oldFont = SelectObject(hdc, font_);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, pal.subtext);
    RECT text = rcStatus_;
    text.left += Scale(10);
    text.right -= Scale(10);
    DrawTextW(hdc, statusRight_.c_str(), -1, &text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    RECT measure{};
    DrawTextW(hdc, statusRight_.c_str(), -1, &measure, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    text.right -= (measure.right - measure.left) + Scale(16);
    DrawTextW(hdc, statusText_.c_str(), -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
    EndPaint(hwnd_, &ps);
}

// =================================================================================================
// Mise en page, thème, réglages
// =================================================================================================

void ExplorerWindow::Layout() {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (rc.right <= 0 || rc.bottom <= 0 || !panes_[0].list) {
        return;
    }
    const int pad = Scale(6);
    const int btn = Scale(30);
    const int gap = Scale(2);
    const int editH = Scale(28);
    const int y = pad;
    const int editY = y + (btn - editH) / 2;

    int x = pad;
    for (HWND b : {btnBack_, btnFwd_, btnUp_, btnRefresh_}) {
        MoveWindow(b, x, y, btn, btn, TRUE);
        x += btn + gap;
    }
    x += pad;

    int rx = rc.right - pad;
    for (HWND b : {btnPreview_, btnDual_, btnView_, btnTree_}) {
        rx -= btn;
        MoveWindow(b, rx, y, btn, btn, TRUE);
        rx -= gap;
    }
    rx -= pad;
    const int regexW = Scale(34);
    rx -= regexW;
    MoveWindow(chkRegex_, rx, y, regexW, btn, TRUE);
    rx -= gap;
    const int recW = Scale(110);
    rx -= recW;
    MoveWindow(chkRecursive_, rx, y, recW, btn, TRUE);
    rx -= gap * 2;
    const int searchW = std::clamp(static_cast<int>(rc.right) / 4, Scale(160), Scale(320));
    rx -= searchW;
    MoveWindow(search_, rx, editY, searchW, editH, TRUE);
    rx -= pad;
    MoveWindow(address_, x, editY, std::max(Scale(100), rx - x), editH, TRUE);

    rcToolbar_ = RECT{0, 0, rc.right, btn + pad * 2};
    const int statusH = Scale(26);
    rcStatus_ = RECT{0, rc.bottom - statusH, rc.right, rc.bottom};
    const int top = rcToolbar_.bottom;
    const int bottom = rcStatus_.top;
    const int height = std::max(0, bottom - top);
    const int spl = Scale(5);

    int left = 0;
    if (treeVisible_) {
        const int treeW =
            std::clamp(Scale(treeWidth_), Scale(120), std::max(Scale(120), static_cast<int>(rc.right) / 2));
        rcTree_ = RECT{0, top, treeW, bottom};
        MoveWindow(tree_, rcTree_.left, top, treeW, height, TRUE);
        rcSplitTree_ = RECT{treeW, top, treeW + spl, bottom};
        left = treeW + spl;
    } else {
        rcTree_ = RECT{};
        rcSplitTree_ = RECT{0, top, 0, bottom};  // largeur nulle : pas de séparateur
    }
    ShowWindow(tree_, treeVisible_ ? SW_SHOW : SW_HIDE);
    int right = rc.right;

    if (previewVisible_) {
        const int pw = std::clamp(Scale(previewWidth_), Scale(160), std::max(Scale(160), static_cast<int>(rc.right) / 2));
        rcPreview_ = RECT{rc.right - pw, top, rc.right, bottom};
        rcSplitPreview_ = RECT{rc.right - pw - spl, top, rc.right - pw, bottom};
        right = rcSplitPreview_.left;
        MoveWindow(preview_.Hwnd(), rcPreview_.left, top, pw, height, TRUE);
    } else {
        rcPreview_ = RECT{};
        rcSplitPreview_ = RECT{};
    }
    ShowWindow(preview_.Hwnd(), previewVisible_ ? SW_SHOW : SW_HIDE);

    const int areaW = std::max(0, right - left);
    RECT paneRects[2]{};
    if (dual_) {
        const int w0 = (areaW - spl) * paneRatio_ / 1000;
        paneRects[0] = RECT{left, top, left + w0, bottom};
        rcSplitPanes_ = RECT{left + w0, top, left + w0 + spl, bottom};
        paneRects[1] = RECT{rcSplitPanes_.right, top, right, bottom};
    } else {
        paneRects[0] = RECT{left, top, right, bottom};
        rcSplitPanes_ = RECT{};
    }
    for (int i = 0; i < 2; ++i) {
        Pane& p = panes_[i];
        const bool visible = i == 0 || dual_;
        if (visible) {
            const RECT& r = paneRects[i];
            const int w = r.right - r.left;
            const int tabsH = p.tabs.PreferredHeight();
            // Liste des lecteurs à gauche de la barre d'onglets (hauteur alignée sur celle-ci).
            const int comboW = std::min(Scale(78), std::max(0, w / 3));
            const int fieldH = std::max(Scale(16), tabsH - Scale(8));
            SendMessageW(p.drives, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), fieldH);
            RECT cr{};
            GetWindowRect(p.drives, &cr);
            const int comboH = std::max(1, static_cast<int>(cr.bottom - cr.top));
            MoveWindow(p.drives, r.left + Scale(2), top + std::max(0, (tabsH - comboH) / 2), comboW - Scale(4),
                       Scale(320), TRUE);
            p.rcTabs = RECT{r.left + comboW, top, r.right, top + tabsH};
            p.rcList = RECT{r.left, top + tabsH, r.right, bottom};
            MoveWindow(p.tabs.Hwnd(), r.left + comboW, top, std::max(0, w - comboW), tabsH, TRUE);
            MoveWindow(p.list, r.left, top + tabsH, w, std::max(0, height - tabsH), TRUE);
        }
        ShowWindow(p.drives, visible ? SW_SHOW : SW_HIDE);
        ShowWindow(p.tabs.Hwnd(), visible ? SW_SHOW : SW_HIDE);
        ShowWindow(p.list, visible ? SW_SHOW : SW_HIDE);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

ExplorerWindow::Splitter ExplorerWindow::SplitterAt(POINT pt) const {
    auto hit = [&](const RECT& r) {
        if (r.right <= r.left) {
            return false;
        }
        RECT g = r;
        InflateRect(&g, 2, 0);
        return PtInRect(&g, pt) != FALSE;
    };
    if (hit(rcSplitTree_)) {
        return Splitter::Tree;
    }
    if (dual_ && hit(rcSplitPanes_)) {
        return Splitter::Panes;
    }
    if (previewVisible_ && hit(rcSplitPreview_)) {
        return Splitter::Preview;
    }
    return Splitter::None;
}

void ExplorerWindow::ApplyTheme() {
    dark_ = theme::Resolve(themeMode_);
    pal_ = &theme::Get(dark_);
    const Palette& pal = *pal_;

    theme::SetAppDark(dark_);
    theme::ApplyTitleBar(hwnd_, dark_);
    theme::ApplyControl(address_, dark_, nullptr, L"DarkMode_CFD");
    theme::ApplyControl(search_, dark_, nullptr, L"DarkMode_CFD");
    theme::ApplyControl(tooltip_, dark_, nullptr, L"DarkMode_Explorer");
    theme::ApplyControl(tree_, dark_, L"Explorer", L"DarkMode_Explorer");
    TreeView_SetBkColor(tree_, pal.window);
    TreeView_SetTextColor(tree_, pal.text);
    for (auto& p : panes_) {
        // "DarkMode_Explorer" : seule classe qui assombrit aussi les barres de défilement de la ListView.
        theme::ApplyControl(p.list, dark_, L"Explorer", L"DarkMode_Explorer");
        theme::ApplyControl(ListView_GetHeader(p.list), dark_, L"ItemsView", L"DarkMode_ItemsView");
        ListView_SetBkColor(p.list, pal.window);
        ListView_SetTextBkColor(p.list, pal.window);
        ListView_SetTextColor(p.list, pal.text);
        p.tabs.SetPalette(pal_);
        theme::ApplyControl(p.drives, dark_, L"Explorer", L"DarkMode_CFD");
        InvalidateRect(p.drives, nullptr, TRUE);
    }
    preview_.SetPalette(pal_);
    for (HWND b : {btnBack_, btnFwd_, btnUp_, btnRefresh_, btnView_, btnDual_, btnPreview_, btnTree_, chkRecursive_,
                   chkRegex_}) {
        theme::AllowDarkForWindow(b, dark_);
    }
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    DrawMenuBar(hwnd_);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    UpdateMenuChecks();
}

void ExplorerWindow::UpdateMenuChecks() {
    HMENU m = GetMenu(hwnd_);
    if (!m || !panes_[activePane_].tabList.size()) {
        return;
    }
    const int view = static_cast<int>(ActiveTab().view);
    for (int i = 0; i < 5; ++i) {
        CheckMenuItem(m, static_cast<UINT>(IDM_VIEW_LARGE + i), MF_BYCOMMAND | (view == i ? MF_CHECKED : MF_UNCHECKED));
    }
    CheckMenuItem(m, IDM_TOGGLE_TREE, MF_BYCOMMAND | (treeVisible_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_DUAL, MF_BYCOMMAND | (dual_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_PREVIEW, MF_BYCOMMAND | (previewVisible_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_HIDDEN, MF_BYCOMMAND | (showHidden_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_REGEX, MF_BYCOMMAND | (regex_ ? MF_CHECKED : MF_UNCHECKED));
    const std::wstring undoText =
        undo_.empty() ? std::wstring(L"Annuler\tCtrl+Z") : (L"Annuler " + undo_.back().label + L"\tCtrl+Z");
    ModifyMenuW(m, IDM_UNDO, MF_BYCOMMAND | MF_STRING | (undo_.empty() ? MF_GRAYED : MF_ENABLED), IDM_UNDO,
                undoText.c_str());
    ModifyMenuW(m, IDM_HELP_VERSION, MF_BYCOMMAND | MF_STRING | MF_GRAYED, IDM_HELP_VERSION,
                L"Version " APP_VERSION_WSTR);
    for (int i = 0; i < 3; ++i) {
        CheckMenuItem(m, static_cast<UINT>(IDM_THEME_SYSTEM + i),
                      MF_BYCOMMAND | (static_cast<int>(themeMode_) == i ? MF_CHECKED : MF_UNCHECKED));
    }
    const bool canPaste = IsClipboardFormatAvailable(CF_HDROP) && !ActiveTab().searchMode;
    EnableMenuItem(m, IDM_PASTE, MF_BYCOMMAND | (canPaste ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_COPY_OTHER, MF_BYCOMMAND | (dual_ ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_MOVE_OTHER, MF_BYCOMMAND | (dual_ ? MF_ENABLED : MF_GRAYED));
}

void ExplorerWindow::LoadSettings() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return;
    }
    themeMode_ = static_cast<ThemeMode>(std::min<DWORD>(RegReadDword(key, L"Theme", 0), 2));
    dual_ = RegReadDword(key, L"Dual", 0) != 0;
    treeVisible_ = RegReadDword(key, L"Tree", 1) != 0;
    previewVisible_ = RegReadDword(key, L"Preview", 0) != 0;
    showHidden_ = RegReadDword(key, L"Hidden", 0) != 0;
    recursive_ = RegReadDword(key, L"Recursive", 0) != 0;
    regex_ = RegReadDword(key, L"Regex", 0) != 0;
    defaultView_ = static_cast<ViewMode>(std::min<DWORD>(RegReadDword(key, L"View", 4), 4));
    treeWidth_ = std::clamp(static_cast<int>(RegReadDword(key, L"TreeWidth", 240)), 120, 1200);
    previewWidth_ = std::clamp(static_cast<int>(RegReadDword(key, L"PreviewWidth", 320)), 160, 1600);
    paneRatio_ = std::clamp(static_cast<int>(RegReadDword(key, L"PaneRatio", 500)), 150, 850);
    savedTabs_[0] = RegReadMulti(key, L"Tabs0");
    savedTabs_[1] = RegReadMulti(key, L"Tabs1");
    savedActive_[0] = static_cast<int>(std::min<DWORD>(RegReadDword(key, L"Active0", 0), 31));
    savedActive_[1] = static_cast<int>(std::min<DWORD>(RegReadDword(key, L"Active1", 0), 31));
    RegCloseKey(key);
}

void ExplorerWindow::SaveSettings() {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        return;
    }
    RegWriteDword(key, L"Theme", static_cast<DWORD>(themeMode_));
    RegWriteDword(key, L"Dual", dual_ ? 1 : 0);
    RegWriteDword(key, L"Tree", treeVisible_ ? 1 : 0);
    RegWriteDword(key, L"Preview", previewVisible_ ? 1 : 0);
    RegWriteDword(key, L"Hidden", showHidden_ ? 1 : 0);
    RegWriteDword(key, L"Recursive", recursive_ ? 1 : 0);
    RegWriteDword(key, L"Regex", regex_ ? 1 : 0);
    RegWriteDword(key, L"View", static_cast<DWORD>(defaultView_));
    RegWriteDword(key, L"TreeWidth", static_cast<DWORD>(treeWidth_));
    RegWriteDword(key, L"PreviewWidth", static_cast<DWORD>(previewWidth_));
    RegWriteDword(key, L"PaneRatio", static_cast<DWORD>(paneRatio_));
    for (int i = 0; i < 2; ++i) {
        std::vector<std::wstring> paths;
        for (const auto& t : panes_[i].tabList) {
            const std::wstring& path = t->path.empty() ? t->navTarget : t->path;  // onglet encore en vérification
            if (!path.empty()) {
                paths.push_back(path);
            }
        }
        RegWriteMulti(key, i == 0 ? L"Tabs0" : L"Tabs1", paths);
        RegWriteDword(key, i == 0 ? L"Active0" : L"Active1", static_cast<DWORD>(panes_[i].active));
    }
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (GetWindowPlacement(hwnd_, &wp)) {
        RegSetValueExW(key, L"Placement", 0, REG_BINARY, reinterpret_cast<const BYTE*>(&wp), sizeof(wp));
    }
    RegCloseKey(key);
}

// =================================================================================================
// Volets et onglets
// =================================================================================================

void ExplorerWindow::SetActivePane(int index, bool focusList) {
    if (!dual_) {
        index = 0;
    }
    if (activePane_ != index) {
        activePane_ = index;
        panes_[0].tabs.SetPaneActive(index == 0);
        panes_[1].tabs.SetPaneActive(index == 1);
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
        SetTimer(hwnd_, kTimerSelection, 60, nullptr);
    }
    if (focusList) {
        SetFocus(panes_[index].list);
    }
}

Tab* ExplorerWindow::NewTab(int paneIndex, const std::wstring& path, bool activate) {
    Pane& p = panes_[paneIndex];
    if (p.tabList.size() >= 32) {
        MessageBeep(MB_ICONWARNING);
        return nullptr;
    }
    auto tab = std::make_unique<Tab>();
    tab->id = nextTabId_++;
    tab->view = p.tabList.empty() ? defaultView_ : p.Cur().view;
    Tab* raw = tab.get();
    // Le chemin est vérifié en arrière-plan ; l'onglet est retiré à la réponse s'il n'existe pas.
    NavigateTab(*raw, path, true);
    if (!raw->navPending) {
        return nullptr;
    }
    const int index = p.tabList.empty() ? 0 : p.active + 1;
    p.tabList.insert(p.tabList.begin() + index, std::move(tab));
    if (activate) {
        if (index != p.active && static_cast<size_t>(p.active) < p.tabList.size() && p.tabList.size() > 1) {
            Tab& old = *p.tabList[static_cast<size_t>(index > p.active ? p.active : p.active + 1)];
            old.saved = CaptureSelection(paneIndex);
            old.hasSaved = true;
        }
        p.active = index;
        ShowTab(paneIndex);
        SetActivePane(paneIndex, true);
        if (paneIndex == activePane_) {
            UpdateChrome();
        }
    } else {
        UpdateTabStrip(paneIndex);
    }
    return raw;
}

void ExplorerWindow::CloseTab(int paneIndex, int tabIndex) {
    Pane& p = panes_[paneIndex];
    const int n = static_cast<int>(p.tabList.size());
    if (tabIndex < 0 || tabIndex >= n) {
        return;
    }
    if (n <= 1) {
        MessageBeep(MB_OK);
        return;
    }
    const bool wasActive = tabIndex == p.active;
    CancelSearch(*p.tabList[static_cast<size_t>(tabIndex)]);
    CancelDirSizes(*p.tabList[static_cast<size_t>(tabIndex)]);
    p.tabList.erase(p.tabList.begin() + tabIndex);
    if (wasActive) {
        p.active = std::min(tabIndex, static_cast<int>(p.tabList.size()) - 1);
        ShowTab(paneIndex);
    } else {
        if (tabIndex < p.active) {
            --p.active;
        }
        UpdateTabStrip(paneIndex);
    }
    if (paneIndex == activePane_) {
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
    }
    UpdateWatches();
}

void ExplorerWindow::SelectTab(int paneIndex, int tabIndex) {
    Pane& p = panes_[paneIndex];
    if (tabIndex < 0 || tabIndex >= static_cast<int>(p.tabList.size()) || tabIndex == p.active) {
        return;
    }
    Tab& old = p.Cur();
    old.saved = CaptureSelection(paneIndex);
    old.hasSaved = true;
    p.active = tabIndex;
    ShowTab(paneIndex);
    if (paneIndex == activePane_) {
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
    }
}

void ExplorerWindow::ShowTab(int paneIndex) {
    Pane& p = panes_[paneIndex];
    Tab& t = p.Cur();
    ApplyView(paneIndex);
    EnsureColumns(paneIndex);
    UpdateSortHeader(paneIndex);
    SetDropHighlight(paneIndex, -1);
    SelState restore;
    const SelState* rp = nullptr;
    if (t.hasSaved && !t.loading) {
        restore = std::move(t.saved);
        t.hasSaved = false;
        rp = &restore;
    }
    ReloadListView(paneIndex, rp);
    if (t.stale && !t.searchMode && !t.loading) {
        t.stale = false;
        BeginEnum(paneIndex, t);
    }
    UpdateTabStrip(paneIndex);
}

void ExplorerWindow::UpdateTabStrip(int paneIndex) {
    Pane& p = panes_[paneIndex];
    std::vector<std::wstring> titles;
    titles.reserve(p.tabList.size());
    for (const auto& t : p.tabList) {
        titles.push_back(TabTitle(*t));
    }
    p.tabs.SetTabs(titles, p.active);
    UpdateDriveCombo(paneIndex);
}

std::wstring ExplorerWindow::TabTitle(const Tab& tab) const {
    if (tab.searchMode) {
        return std::wstring(tab.searchRegex ? L"\U0001F50D /" : L"\U0001F50D ") + tab.searchQuery +
               (tab.searchRegex ? L"/" : L"");
    }
    if (tab.path.empty()) {
        return tab.navTarget.empty() ? std::wstring(L"…") : FileNameOf(tab.navTarget);
    }
    return FileNameOf(tab.path);
}

bool ExplorerWindow::FindTab(std::uint64_t id, int* paneIndex, Tab** tab) {
    for (int i = 0; i < 2; ++i) {
        for (auto& t : panes_[i].tabList) {
            if (t->id == id) {
                *paneIndex = i;
                *tab = t.get();
                return true;
            }
        }
    }
    return false;
}

bool ExplorerWindow::IsDisplayed(int paneIndex, const Tab& tab) const {
    const Pane& p = panes_[paneIndex];
    return !p.tabList.empty() && p.tabList[static_cast<size_t>(p.active)].get() == &tab;
}

void ExplorerWindow::SetDualPane(bool dual) {
    dual_ = dual;
    if (!dual_ && activePane_ == 1) {
        activePane_ = 0;
        panes_[0].tabs.SetPaneActive(true);
        panes_[1].tabs.SetPaneActive(false);
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
    }
    Layout();
    if (dual_) {
        Tab& t = panes_[1].Cur();
        if (t.stale && !t.searchMode && !t.loading) {
            t.stale = false;
            BeginEnum(1, t);
        }
    }
    InvalidateRect(btnDual_, nullptr, FALSE);
    UpdateMenuChecks();
    UpdateWatches();
}

void ExplorerWindow::SetPreviewVisible(bool visible) {
    previewVisible_ = visible;
    if (!visible) {
        preview_.Clear();
    }
    Layout();
    if (visible) {
        UpdatePreview();
    }
    InvalidateRect(btnPreview_, nullptr, FALSE);
    UpdateMenuChecks();
}

// =================================================================================================
// Navigation
// =================================================================================================

void ExplorerWindow::Navigate(int paneIndex, const std::wstring& path, bool addHistory, const std::wstring& selectPath) {
    NavigateTab(panes_[paneIndex].Cur(), path, addHistory, selectPath);
}

// Lance la vérification du chemin sur un thread : la fenêtre ne change qu'à la réponse
// (OnNavResolved), si aucune navigation plus récente n'a été demandée entre-temps.
void ExplorerWindow::NavigateTab(Tab& t, const std::wstring& rawPath, bool addHistory, const std::wstring& selectPath,
                                 NavFileMode fileMode) {
    std::wstring full = Trim(rawPath);
    if (full.size() >= 2 && full.front() == L'"' && full.back() == L'"') {
        full = full.substr(1, full.size() - 2);  // chemin collé entre guillemets
    }
    if (full.empty()) {
        if (&t == &ActiveTab()) {
            UpdateAddress();
        }
        return;
    }
    StartNavJob(t, {full}, false, addHistory, selectPath, fileMode);
}

void ExplorerWindow::StartNavJob(Tab& t, std::vector<std::wstring> candidates, bool history, bool addHistory,
                                 const std::wstring& selectPath, NavFileMode fileMode) {
    // Une nouvelle demande rend la précédente caduque (son résultat sera ignoré).
    t.navGen = nextNavGen_++;
    t.navPending = true;
    t.navHistory = history;
    t.navTarget = candidates.empty() ? std::wstring() : candidates.front();
    t.navBack = false;
    t.navAddHistory = addHistory;
    t.navSelect = selectPath;
    t.navHistoryIndices.clear();
    auto* job = new NavJob();
    job->hwnd = hwnd_;
    job->tabId = t.id;
    job->navGen = t.navGen;
    job->candidates = std::move(candidates);
    job->history = history;
    job->fileMode = fileMode;
    if (!StartThread(NavThread, job)) {
        delete job;
        t.navPending = false;
        MessageBeep(MB_ICONWARNING);
        return;
    }
    int paneIndex = 0;
    Tab* found = nullptr;
    if (FindTab(t.id, &paneIndex, &found) && paneIndex == activePane_ && IsDisplayed(paneIndex, t)) {
        UpdateStatus();  // « Ouverture de … » tant que le chemin n'est pas vérifié
    }
}

void ExplorerWindow::OnNavResolved(LPARAM lParam) {
    std::unique_ptr<NavResult> r(reinterpret_cast<NavResult*>(lParam));
    if (!r) {
        return;
    }
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!FindTab(r->tabId, &paneIndex, &t) || t->navGen != r->navGen || !t->navPending) {
        return;  // onglet fermé ou navigation plus récente demandée entre-temps
    }
    t->navPending = false;
    const bool history = t->navHistory;
    t->navHistory = false;
    const std::vector<size_t> historyIndices = std::move(t->navHistoryIndices);
    t->navHistoryIndices.clear();
    const std::uint64_t tabId = t->id;

    switch (r->outcome) {
    case NavOutcome::Folder: {
        std::wstring select = r->select.empty() ? t->navSelect : r->select;
        if (history) {
            if (r->candidate >= historyIndices.size() || historyIndices[r->candidate] >= t->history.size()) {
                return;
            }
            t->historyIndex = historyIndices[r->candidate];
            if (t->navBack && IsSameOrInside(r->path, t->path)) {
                select = t->path;  // revenir au parent : sélectionner le dossier d'où l'on vient
            }
        }
        CommitNavigation(paneIndex, *t, r->path, t->navAddHistory, select);
        if (FindTab(tabId, &paneIndex, &t) && paneIndex == activePane_ && t == &panes_[paneIndex].Cur()) {
            UpdateChrome();
            SyncTreeToPath(t->path);
        }
        UpdateWatches();
        return;
    }
    case NavOutcome::OpenFile:
        OpenPath(r->path, false);
        if (t->path.empty()) {
            NavigationFailed(paneIndex, *t, r->path, 0);  // nouvel onglet demandé sur un fichier : on le retire
        } else if (paneIndex == activePane_ && t == &panes_[paneIndex].Cur()) {
            UpdateAddress();
            UpdateStatus();
        }
        return;
    case NavOutcome::NotFound:
    default:
        MessageBeep(MB_ICONWARNING);
        NavigationFailed(paneIndex, *t, history ? std::wstring() : r->path, r->error);
        return;
    }
}

// Échec de la vérification : message, et retrait d'un onglet qui n'a jamais affiché de dossier
// (onglet restauré dont le dossier a disparu, nouvel onglet sur un chemin invalide).
void ExplorerWindow::NavigationFailed(int paneIndex, Tab& t, const std::wstring& path, DWORD error) {
    const bool current = paneIndex == activePane_ && &t == &panes_[paneIndex].Cur();
    if (!path.empty() && error != 0) {
        const bool driveRoot = path.size() <= 3 && path.size() >= 2 && path[1] == L':';
        if (error == ERROR_NOT_READY || (driveRoot && error != ERROR_ACCESS_DENIED)) {
            FlashStatus(L"Lecteur " + path.substr(0, 2) + L" non prêt (aucun support inséré ?)");
        } else {
            FlashStatus(L"Introuvable : " + path + L" — " + ErrorText(error));
        }
    }
    if (t.path.empty()) {
        Pane& p = panes_[paneIndex];
        int index = -1;
        for (size_t i = 0; i < p.tabList.size(); ++i) {
            if (p.tabList[i].get() == &t) {
                index = static_cast<int>(i);
            }
        }
        if (p.tabList.size() > 1 && index >= 0) {
            CloseTab(paneIndex, index);
            return;
        }
        // Seul onglet du volet : se replier sur le dossier personnel (une seule fois).
        const std::wstring profile = KnownFolder(FOLDERID_Profile);
        if (!profile.empty() && !EqualsPath(path, profile)) {
            NavigateTab(t, profile, true);
        }
        return;
    }
    UpdateTabStrip(paneIndex);  // remet aussi la liste des lecteurs sur le lecteur courant
    if (current) {
        UpdateAddress();
        UpdateStatus();
    }
}

void ExplorerWindow::CommitNavigation(int paneIndex, Tab& t, const std::wstring& resolved, bool addHistory,
                                      const std::wstring& selectPath) {
    const std::wstring full = resolved;

    CancelSearch(t);
    if (!EqualsPath(t.path, full)) {
        CancelDirSizes(t);
        t.dirSizes.clear();
        t.hasSpace = false;
    }
    t.searchMode = false;
    t.searchQuery.clear();
    t.filter.clear();
    t.filterError.clear();
    t.path = full;
    if (addHistory) {
        if (!t.history.empty() && t.historyIndex + 1 < t.history.size()) {
            t.history.erase(t.history.begin() + static_cast<std::ptrdiff_t>(t.historyIndex + 1), t.history.end());
        }
        if (t.history.empty() || !EqualsPath(t.history.back(), full)) {
            t.history.push_back(full);
            if (t.history.size() > 200) {
                t.history.erase(t.history.begin());
            }
        }
        t.historyIndex = t.history.size() - 1;
    }
    t.allItems.clear();
    t.viewItems.clear();
    t.error = 0;
    t.stale = false;
    ComputeCounts(t);
    t.saved = SelState{};
    t.saved.top = 0;
    if (!selectPath.empty()) {
        t.saved.selected.push_back(selectPath);
        t.saved.focused = selectPath;
    }
    t.hasSaved = true;

    if (IsDisplayed(paneIndex, t)) {
        EnsureColumns(paneIndex);
        SetDropHighlight(paneIndex, -1);
        ListView_SetItemState(panes_[paneIndex].list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemCountEx(panes_[paneIndex].list, 0, 0);
    }
    BeginEnum(paneIndex, t);
    UpdateTabStrip(paneIndex);
}

// Précédent / Suivant : les entrées dont le dossier a disparu sont sautées. La vérification se fait
// sur le thread de résolution ; deux appuis rapides reculent bien de deux crans.
void ExplorerWindow::GoBack() {
    Tab& t = ActiveTab();
    const size_t base = (t.navPending && t.navHistory) ? t.navHistoryFirst : t.historyIndex;
    if (base == 0 || t.history.empty() || base > t.history.size()) {
        MessageBeep(MB_OK);
        return;
    }
    std::vector<std::wstring> candidates;
    std::vector<size_t> indices;
    for (size_t i = base; i-- > 0;) {
        candidates.push_back(t.history[i]);
        indices.push_back(i);
    }
    StartNavJob(t, std::move(candidates), true, false, {}, NavFileMode::Open);
    if (t.navPending) {
        t.navHistoryFirst = indices.front();
        t.navHistoryIndices = std::move(indices);
        t.navBack = true;
    }
}

void ExplorerWindow::GoForward() {
    Tab& t = ActiveTab();
    const size_t base = (t.navPending && t.navHistory) ? t.navHistoryFirst : t.historyIndex;
    if (t.history.empty() || base + 1 >= t.history.size()) {
        MessageBeep(MB_OK);
        return;
    }
    std::vector<std::wstring> candidates;
    std::vector<size_t> indices;
    for (size_t i = base + 1; i < t.history.size(); ++i) {
        candidates.push_back(t.history[i]);
        indices.push_back(i);
    }
    StartNavJob(t, std::move(candidates), true, false, {}, NavFileMode::Open);
    if (t.navPending) {
        t.navHistoryFirst = indices.front();
        t.navHistoryIndices = std::move(indices);
    }
}

void ExplorerWindow::GoUp() {
    Tab& t = ActiveTab();
    const std::wstring parent = ParentPath(t.path);
    if (!parent.empty()) {
        Navigate(activePane_, parent, true, t.searchMode ? L"" : t.path);
    }
}

void ExplorerWindow::Refresh(int paneIndex, Tab& tab) {
    if (tab.searchMode) {
        StartSearch(paneIndex, tab, tab.searchQuery);
    } else if (!tab.path.empty()) {
        BeginEnum(paneIndex, tab);
    }
}

void ExplorerWindow::RefreshAll() {
    for (int i = 0; i < 2; ++i) {
        Pane& p = panes_[i];
        for (int k = 0; k < static_cast<int>(p.tabList.size()); ++k) {
            Tab& t = *p.tabList[static_cast<size_t>(k)];
            if (k == p.active && (i == 0 || dual_)) {
                Refresh(i, t);
            } else {
                t.stale = true;
            }
        }
    }
}

void ExplorerWindow::BeginEnum(int paneIndex, Tab& tab) {
    tab.gen = nextGen_++;
    tab.loading = true;
    auto* job = new EnumJob();
    job->hwnd = hwnd_;
    job->tabId = tab.id;
    job->gen = tab.gen;
    job->path = tab.path;
    job->showHidden = showHidden_;
    if (!StartThread(EnumThread, job)) {
        delete job;
        tab.loading = false;
        tab.error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (paneIndex == activePane_ && IsDisplayed(paneIndex, tab)) {
        UpdateStatus();
    }
}

void ExplorerWindow::OnEnumDone(LPARAM lParam) {
    std::unique_ptr<EnumResult> r(reinterpret_cast<EnumResult*>(lParam));
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!r || !FindTab(r->tabId, &paneIndex, &t) || t->gen != r->gen || t->searchMode || !EqualsPath(r->path, t->path)) {
        return;  // résultat périmé (navigation, recherche ou onglet fermé entre-temps)
    }
    t->loading = false;
    t->error = r->error;
    t->hasSpace = r->hasSpace;
    t->freeBytes = r->freeBytes;
    t->diskBytes = r->diskBytes;
    const bool displayed = IsDisplayed(paneIndex, *t);
    SelState restore;
    const SelState* rp = nullptr;
    if (displayed && t->hasSaved) {
        restore = std::move(t->saved);
        t->hasSaved = false;
        rp = &restore;
    }
    t->allItems = std::move(r->items);
    ApplyDirSizes(*t);  // tailles de dossiers déjà calculées : conservées après actualisation
    ApplyFilterAndSort(paneIndex, *t, rp);
    if (displayed && paneIndex == activePane_) {
        UpdateStatus();
        SetTimer(hwnd_, kTimerSelection, 60, nullptr);
    }
}

void ExplorerWindow::UpdateChrome() {
    if (panes_[activePane_].tabList.empty()) {
        return;
    }
    Tab& t = ActiveTab();
    UpdateAddress();
    UpdateNavButtons();
    SetSearchBoxText(t.filter);
    const std::wstring title =
        (t.searchMode ? L"Recherche : " + t.searchQuery : FileNameOf(t.path.empty() ? t.navTarget : t.path)) +
        L" - Native Explorer";
    SetWindowTextW(hwnd_, title.c_str());
    panes_[0].tabs.SetPaneActive(activePane_ == 0);
    panes_[1].tabs.SetPaneActive(activePane_ == 1);
    UpdateStatus();
    UpdateMenuChecks();
}

void ExplorerWindow::UpdateAddress() {
    const Tab& t = ActiveTab();
    SetWindowTextW(address_, (t.path.empty() ? t.navTarget : t.path).c_str());
}

void ExplorerWindow::UpdateNavButtons() {
    const Tab& t = ActiveTab();
    EnableWindow(btnBack_, t.historyIndex > 0 ? TRUE : FALSE);
    EnableWindow(btnFwd_, (!t.history.empty() && t.historyIndex + 1 < t.history.size()) ? TRUE : FALSE);
    EnableWindow(btnUp_, ParentPath(t.path).empty() ? FALSE : TRUE);
}

void ExplorerWindow::UpdateWatches() {
    std::vector<std::wstring> dirs;
    for (const auto& p : panes_) {
        for (const auto& t : p.tabList) {
            if (t->path.empty()) {
                continue;
            }
            const bool dup = std::any_of(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return EqualsPath(d, t->path); });
            if (!dup) {
                dirs.push_back(t->path);
            }
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) { return Lower(a) < Lower(b); });
    if (dirs.size() == watched_.size() &&
        std::equal(dirs.begin(), dirs.end(), watched_.begin(), [](const auto& a, const auto& b) { return EqualsPath(a, b); })) {
        return;
    }
    watched_ = dirs;
    if (notifyId_) {
        SHChangeNotifyDeregister(notifyId_);
        notifyId_ = 0;
    }
    std::vector<PIDLIST_ABSOLUTE> pidls;
    std::vector<SHChangeNotifyEntry> entries;
    for (const auto& d : dirs) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(d.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            pidls.push_back(pidl);
            entries.push_back(SHChangeNotifyEntry{pidl, FALSE});
        }
    }
    if (!entries.empty()) {
        notifyId_ = SHChangeNotifyRegister(
            hwnd_, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
            SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER |
                SHCNE_UPDATEITEM | SHCNE_UPDATEDIR | SHCNE_ATTRIBUTES,
            WM_SHELL_CHANGE, static_cast<int>(entries.size()), entries.data());
    }
    for (auto* pidl : pidls) {
        CoTaskMemFree(pidl);
    }
}

// =================================================================================================
// Liste
// =================================================================================================

void ExplorerWindow::InitList(HWND list) {
    ListView_SetExtendedListViewStyle(list, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP |
                                                LVS_EX_HEADERDRAGDROP);
    smallImages_ = GetShellImageList(SHIL_SMALL);
    ListView_SetImageList(list, smallImages_, LVSIL_SMALL);
    ListView_SetImageList(list, GetShellImageList(SHIL_EXTRALARGE), LVSIL_NORMAL);
    ListView_SetCallbackMask(list, LVIS_DROPHILITED | LVIS_CUT);

    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    col.fmt = LVCFMT_LEFT;
    col.pszText = const_cast<LPWSTR>(L"Nom");
    col.cx = Scale(300);
    ListView_InsertColumn(list, kColName, &col);
    col.pszText = const_cast<LPWSTR>(L"Modifié le");
    col.cx = Scale(150);
    ListView_InsertColumn(list, kColDate, &col);
    col.pszText = const_cast<LPWSTR>(L"Type");
    col.cx = Scale(150);
    ListView_InsertColumn(list, kColType, &col);
    col.fmt = LVCFMT_RIGHT;
    col.pszText = const_cast<LPWSTR>(L"Taille");
    col.cx = Scale(90);
    ListView_InsertColumn(list, kColSize, &col);
}

void ExplorerWindow::ApplyView(int paneIndex) {
    Pane& p = panes_[paneIndex];
    const int v = static_cast<int>(p.Cur().view);
    if (p.appliedView == v) {
        return;
    }
    switch (static_cast<ViewMode>(v)) {
    case ViewMode::Large:
        EnsureThumbList(paneIndex, Scale(kThumbLarge));
        ListView_SetView(p.list, LV_VIEW_ICON);
        ListView_SetIconSpacing(p.list, Scale(kThumbLarge + 36), Scale(kThumbLarge + 48));
        break;
    case ViewMode::Medium:
        EnsureThumbList(paneIndex, Scale(kThumbMedium));
        ListView_SetView(p.list, LV_VIEW_ICON);
        ListView_SetIconSpacing(p.list, Scale(kThumbMedium + 40), Scale(kThumbMedium + 44));
        break;
    case ViewMode::Small:
        ListView_SetView(p.list, LV_VIEW_SMALLICON);
        break;
    case ViewMode::List:
        ListView_SetView(p.list, LV_VIEW_LIST);
        break;
    case ViewMode::Details:
    default:
        ListView_SetView(p.list, LV_VIEW_DETAILS);
        break;
    }
    p.appliedView = v;
    InvalidateRect(p.list, nullptr, TRUE);
}

void ExplorerWindow::EnsureColumns(int paneIndex) {
    Pane& p = panes_[paneIndex];
    const bool want = p.Cur().searchMode;
    if (p.searchColumns == want) {
        return;
    }
    if (want) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = LVCFMT_LEFT;
        col.pszText = const_cast<LPWSTR>(L"Dossier");
        col.cx = Scale(320);
        ListView_InsertColumn(p.list, kColLocation, &col);
    } else {
        ListView_DeleteColumn(p.list, kColLocation);
        Tab& t = p.Cur();
        if (t.sortCol == kColLocation) {
            t.sortCol = kColName;
        }
    }
    p.searchColumns = want;
}

void ExplorerWindow::UpdateSortHeader(int paneIndex) {
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    HWND header = ListView_GetHeader(p.list);
    const int count = Header_GetItemCount(header);
    for (int i = 0; i < count; ++i) {
        HDITEMW hdi{};
        hdi.mask = HDI_FORMAT;
        if (!Header_GetItem(header, i, &hdi)) {
            continue;
        }
        hdi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == t.sortCol) {
            hdi.fmt |= t.sortAsc ? HDF_SORTUP : HDF_SORTDOWN;
        }
        Header_SetItem(header, i, &hdi);
    }
}

void ExplorerWindow::ApplyFilterAndSort(int paneIndex, Tab& tab, const SelState* restore) {
    const bool displayed = IsDisplayed(paneIndex, tab);
    SelState captured;
    if (displayed && !restore) {
        captured = CaptureSelection(paneIndex);  // avant de reconstruire viewItems (indices)
    }
    tab.viewItems.clear();
    tab.viewItems.reserve(tab.allItems.size());
    const bool filtering = !tab.searchMode && !tab.filter.empty();
    const NameMatcher matcher(filtering ? tab.filter : std::wstring(), regex_);
    if (!tab.searchMode) {
        tab.filterError = matcher.Error();
    }
    for (const auto& item : tab.allItems) {
        if (filtering && !matcher.Match(item.name.c_str(), item.isDir, item.size)) {
            continue;
        }
        tab.viewItems.push_back(item);
    }
    SortItems(tab);
    ComputeCounts(tab);
    if (displayed) {
        ReloadListView(paneIndex, restore ? restore : &captured);
        if (paneIndex == activePane_) {
            UpdateStatus();
        }
    }
}

void ExplorerWindow::SortItems(Tab& tab) {
    const int col = tab.sortCol;
    const bool asc = tab.sortAsc;
    std::stable_sort(tab.viewItems.begin(), tab.viewItems.end(), [&](const FileItem& a, const FileItem& b) {
        if (a.isDir != b.isDir) {
            return a.isDir;  // dossiers d'abord, quel que soit le sens
        }
        int cmp = 0;
        switch (col) {
        case kColDate:
            cmp = CompareFileTime(&a.modified, &b.modified);
            break;
        case kColType:
            cmp = CompareStringOrdinal(a.typeName.c_str(), -1, b.typeName.c_str(), -1, TRUE) - CSTR_EQUAL;
            break;
        case kColSize:
            cmp = (a.size > b.size) - (a.size < b.size);
            break;
        case kColLocation:
            cmp = StrCmpLogicalW(a.location.c_str(), b.location.c_str());
            break;
        default:
            break;
        }
        if (cmp == 0) {
            cmp = StrCmpLogicalW(a.name.c_str(), b.name.c_str());  // tri "naturel" : fichier2 < fichier10
        }
        return asc ? cmp < 0 : cmp > 0;
    });
}

void ExplorerWindow::ComputeCounts(Tab& tab) {
    tab.dirCount = 0;
    tab.fileCount = 0;
    tab.totalBytes = 0;
    for (const auto& it : tab.viewItems) {
        if (it.isDir) {
            ++tab.dirCount;
        } else {
            ++tab.fileCount;
            tab.totalBytes += it.size;
        }
    }
}

SelState ExplorerWindow::CaptureSelection(int paneIndex) {
    SelState s;
    const Tab& t = panes_[paneIndex].Cur();
    for (int i : SelectedIndices(paneIndex)) {
        if (i < static_cast<int>(t.viewItems.size())) {
            s.selected.push_back(t.viewItems[static_cast<size_t>(i)].path);
        }
    }
    const int focus = ListView_GetNextItem(panes_[paneIndex].list, -1, LVNI_FOCUSED);
    if (focus >= 0 && focus < static_cast<int>(t.viewItems.size())) {
        s.focused = t.viewItems[static_cast<size_t>(focus)].path;
    }
    return s;
}

void ExplorerWindow::RestoreSelection(int paneIndex, const SelState& state) {
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    const int count = static_cast<int>(t.viewItems.size());
    int focusIdx = -1;
    if (!state.selected.empty() || !state.focused.empty()) {
        std::unordered_set<std::wstring> wanted;
        for (const auto& s : state.selected) {
            wanted.insert(Lower(s));
        }
        const std::wstring focusKey = Lower(state.focused);
        size_t remaining = wanted.size();
        for (int i = 0; i < count && (remaining > 0 || (focusIdx < 0 && !focusKey.empty())); ++i) {
            const std::wstring key = Lower(t.viewItems[static_cast<size_t>(i)].path);
            if (wanted.count(key)) {
                ListView_SetItemState(p.list, i, LVIS_SELECTED, LVIS_SELECTED);
                --remaining;
            }
            if (focusIdx < 0 && key == focusKey) {
                focusIdx = i;
            }
        }
    }
    if (focusIdx >= 0) {
        ListView_SetItemState(p.list, focusIdx, LVIS_FOCUSED, LVIS_FOCUSED);
        ListView_SetSelectionMark(p.list, focusIdx);
    }
    if (state.top >= 0 && count > 0) {
        ListView_EnsureVisible(p.list, focusIdx >= 0 ? focusIdx : 0, FALSE);
    }
    if (state.editFocused && focusIdx >= 0) {
        SetFocus(p.list);
        ListView_EditLabel(p.list, focusIdx);
    }
}

void ExplorerWindow::ReloadListView(int paneIndex, const SelState* restore) {
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    CancelPendingThumbs(paneIndex);  // les vignettes encore utiles seront redemandées à l'affichage
    SendMessageW(p.list, WM_SETREDRAW, FALSE, 0);
    // Liste virtuelle : la ListView mémorise la sélection par indice, il faut la vider
    // avant de changer le contenu, puis la restaurer par chemin.
    ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(p.list, static_cast<int>(t.viewItems.size()), LVSICF_NOSCROLL);
    if (restore) {
        RestoreSelection(paneIndex, *restore);
    }
    SendMessageW(p.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(p.list, nullptr, TRUE);
}

std::vector<int> ExplorerWindow::SelectedIndices(int paneIndex) const {
    std::vector<int> idx;
    const Pane& p = panes_[paneIndex];
    const int count = static_cast<int>(p.tabList.empty() ? 0 : p.tabList[static_cast<size_t>(p.active)]->viewItems.size());
    int i = -1;
    while ((i = ListView_GetNextItem(p.list, i, LVNI_SELECTED)) != -1) {
        if (i < count) {
            idx.push_back(i);
        }
    }
    return idx;
}

std::vector<std::wstring> ExplorerWindow::SelectedPaths(int paneIndex) const {
    std::vector<std::wstring> paths;
    const Pane& p = panes_[paneIndex];
    const Tab& t = *p.tabList[static_cast<size_t>(p.active)];
    for (int i : SelectedIndices(paneIndex)) {
        paths.push_back(t.viewItems[static_cast<size_t>(i)].path);
    }
    return paths;
}

int ExplorerWindow::FindItem(int paneIndex, int start, const std::wstring& prefix, bool partial) const {
    const Pane& p = panes_[paneIndex];
    const Tab& t = *p.tabList[static_cast<size_t>(p.active)];
    const int n = static_cast<int>(t.viewItems.size());
    if (n == 0 || prefix.empty()) {
        return -1;
    }
    if (start < 0 || start >= n) {
        start = 0;
    }
    const int plen = static_cast<int>(prefix.size());
    for (int k = 0; k < n; ++k) {
        const int i = (start + k) % n;
        const std::wstring& name = t.viewItems[static_cast<size_t>(i)].name;
        if (partial) {
            if (static_cast<int>(name.size()) >= plen &&
                CompareStringOrdinal(name.c_str(), plen, prefix.c_str(), plen, TRUE) == CSTR_EQUAL) {
                return i;
            }
        } else if (CompareStringOrdinal(name.c_str(), -1, prefix.c_str(), -1, TRUE) == CSTR_EQUAL) {
            return i;
        }
    }
    return -1;
}

void ExplorerWindow::SetDropHighlight(int paneIndex, int index) {
    Pane& p = panes_[paneIndex];
    if (p.dropHighlight == index) {
        return;
    }
    const int old = p.dropHighlight;
    p.dropHighlight = index;
    if (old >= 0) {
        ListView_RedrawItems(p.list, old, old);
    }
    if (index >= 0) {
        ListView_RedrawItems(p.list, index, index);
    }
    UpdateWindow(p.list);
}

void ExplorerWindow::UpdateStatus() {
    if (panes_[activePane_].tabList.empty()) {
        return;
    }
    Pane& p = ActivePane();
    const Tab& t = p.Cur();
    std::wstring left;
    std::wstring right;
    wchar_t buf[512];
    if (t.navPending && !t.navTarget.empty()) {
        left = L"Ouverture de " + t.navTarget + L"…";
    } else if (t.navPending || (t.loading && t.allItems.empty())) {
        left = L"Chargement…";
    } else if (t.error && !t.searchMode) {
        left = ErrorText(t.error);
    } else {
        swprintf_s(buf, L"%d élément(s)  (%d dossier(s), %d fichier(s), %s)", t.dirCount + t.fileCount, t.dirCount,
                   t.fileCount, FormatSize(t.totalBytes).c_str());
        left = buf;
        const auto sel = SelectedIndices(activePane_);
        if (!sel.empty()) {
            std::uint64_t bytes = 0;
            for (int i : sel) {
                const FileItem& it = t.viewItems[static_cast<size_t>(i)];
                if (!it.isDir || it.dirSizeState >= 2) {  // dossiers : seulement si la taille a été calculée
                    bytes += it.size;
                }
            }
            swprintf_s(buf, L"   —   %zu sélectionné(s)", sel.size());
            left += buf;
            if (bytes > 0) {
                left += L"  (" + FormatSize(bytes) + L")";
            }
        }
    }
    if (!t.filterError.empty()) {
        right = t.filterError;  // regex invalide : prioritaire, y compris sur un onglet de recherche
    } else if (t.searchMode) {
        if (t.searching) {
            swprintf_s(buf, L"Recherche de « %.80s »…  %llu trouvé(s), %llu dossier(s) parcouru(s)",
                       t.searchQuery.c_str(), static_cast<unsigned long long>(t.searchFound),
                       static_cast<unsigned long long>(t.searchDirs));
        } else {
            swprintf_s(buf, L"%llu résultat(s) pour « %.80s » dans %llu dossier(s)%s",
                       static_cast<unsigned long long>(t.searchFound), t.searchQuery.c_str(),
                       static_cast<unsigned long long>(t.searchDirs),
                       t.searchTruncated ? L" — limite de 50 000 atteinte" : L"");
        }
        right = buf;
    } else if (!t.filter.empty()) {
        right = std::wstring(regex_ ? L"Filtre (regex)" : L"Filtre") + L" : « " + t.filter + L" »   (Échap pour effacer)";
    } else if (t.hasSpace && t.diskBytes > 0) {
        right = L"Libre : " + FormatSize(t.freeBytes) + L" sur " + FormatSize(t.diskBytes);
    }
    if (fileOps_.Running() > 0) {
        const int n = fileOps_.Running();
        right = std::to_wstring(n) + (n > 1 ? L" opérations en cours" : L" opération en cours") +
                (right.empty() ? L"" : L"   —   ") + right;
    }
    if (!flash_.empty()) {
        left = flash_;
    }
    if (left != statusText_ || right != statusRight_) {
        statusText_ = left;
        statusRight_ = right;
        InvalidateRect(hwnd_, &rcStatus_, FALSE);
    }
}

void ExplorerWindow::UpdatePreview() {
    if (!previewVisible_) {
        return;
    }
    const auto idx = SelectedIndices(activePane_);
    const Tab& t = ActiveTab();
    HWND focus = GetFocus();
    if (idx.size() == 1) {
        const FileItem& it = t.viewItems[static_cast<size_t>(idx[0])];
        preview_.ShowPath(it.path, it.isDir);
    } else {
        preview_.Clear();
    }
    // Certains gestionnaires d'aperçu prennent le focus : on le rend à la liste.
    if (focus && GetFocus() != focus && IsWindow(focus)) {
        SetFocus(focus);
    }
}

void ExplorerWindow::CycleView(int paneIndex, int delta) {
    SetActivePane(paneIndex, false);
    const int v = std::clamp(static_cast<int>(ActiveTab().view) + delta, 0, 4);
    SetView(static_cast<ViewMode>(v));
}

void ExplorerWindow::SetView(ViewMode mode) {
    ActiveTab().view = mode;
    defaultView_ = mode;
    ApplyView(activePane_);
    UpdateMenuChecks();
}

void ExplorerWindow::SetTreeVisible(bool visible) {
    treeVisible_ = visible;
    if (!visible && GetFocus() == tree_) {
        SetFocus(ActivePane().list);
    }
    Layout();
    if (visible) {
        SyncTreeToPath(ActiveTab().path);
    }
    InvalidateRect(btnTree_, nullptr, FALSE);
    UpdateMenuChecks();
}

// =================================================================================================
// Vignettes
// =================================================================================================

bool ExplorerWindow::UsesThumbnails(int paneIndex) const {
    const Pane& p = panes_[paneIndex];
    if (p.tabList.empty() || !p.thumbList) {
        return false;
    }
    const ViewMode v = p.tabList[static_cast<size_t>(p.active)]->view;
    return v == ViewMode::Large || v == ViewMode::Medium;
}

void ExplorerWindow::EnsureThumbList(int paneIndex, int size) {
    Pane& p = panes_[paneIndex];
    if (p.thumbList && p.thumbSize == size) {
        ListView_SetImageList(p.list, p.thumbList, LVSIL_NORMAL);
        return;
    }
    HIMAGELIST old = p.thumbList;
    p.thumbList = ImageList_Create(size, size, ILC_COLOR32, 64, 64);
    p.thumbSize = size;
    ListView_SetImageList(p.list, p.thumbList, LVSIL_NORMAL);
    if (old) {
        ImageList_Destroy(old);  // LVS_SHAREIMAGELISTS : c'est à nous de la détruire
    }
    thumbs_.Cancel(paneIndex);
    p.iconMap.clear();
    p.thumbMap.clear();
    ++p.thumbEpoch;  // les résultats en vol pour l'ancienne taille seront ignorés
}

void ExplorerWindow::ResetThumbs(int paneIndex) {
    Pane& p = panes_[paneIndex];
    if (!p.thumbList) {
        return;
    }
    thumbs_.Cancel(paneIndex);
    ImageList_RemoveAll(p.thumbList);
    p.iconMap.clear();
    p.thumbMap.clear();
    ++p.thumbEpoch;
    InvalidateRect(p.list, nullptr, FALSE);
}

void ExplorerWindow::CancelPendingThumbs(int paneIndex) {
    Pane& p = panes_[paneIndex];
    thumbs_.Cancel(paneIndex);
    for (auto it = p.thumbMap.begin(); it != p.thumbMap.end();) {
        if (it->second == -2) {
            it = p.thumbMap.erase(it);
        } else {
            ++it;
        }
    }
}

int ExplorerWindow::IconFor(int paneIndex, int systemIndex) {
    Pane& p = panes_[paneIndex];
    if (systemIndex < 0 || !p.thumbList) {
        return -1;
    }
    const auto found = p.iconMap.find(systemIndex);
    if (found != p.iconMap.end()) {
        return found->second;
    }
    // Recopie l'icône système à la taille de la cellule (la "jumbo" 256 px pour les grandes tailles).
    HIMAGELIST src = GetShellImageList(p.thumbSize > 48 ? SHIL_JUMBO : SHIL_EXTRALARGE);
    int index = -1;
    if (HICON icon = ImageList_GetIcon(src, systemIndex, ILD_TRANSPARENT)) {
        index = ImageList_AddIcon(p.thumbList, icon);
        DestroyIcon(icon);
    }
    p.iconMap[systemIndex] = index;
    return index;
}

int ExplorerWindow::ImageFor(int paneIndex, const FileItem& item) {
    Pane& p = panes_[paneIndex];
    if (ImageList_GetImageCount(p.thumbList) > kMaxThumbImages) {
        ResetThumbs(paneIndex);  // borne la mémoire sur les très gros dossiers
    }
    if (!item.isDir) {
        // La date de modification fait partie de la clé : une image modifiée est régénérée.
        const ULONGLONG stamp = (static_cast<ULONGLONG>(item.modified.dwHighDateTime) << 32) | item.modified.dwLowDateTime;
        std::wstring key = Lower(item.path) + L"|" + std::to_wstring(stamp);
        const auto found = p.thumbMap.find(key);
        if (found == p.thumbMap.end()) {
            ThumbRequest req;
            req.pane = paneIndex;
            req.epoch = p.thumbEpoch;
            req.path = item.path;
            req.size = p.thumbSize;
            // Fichiers OneDrive & co. non présents localement : vignette du cache uniquement,
            // sinon générer la vignette téléchargerait le fichier.
            req.cacheOnly = (item.attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
                                                FILE_ATTRIBUTE_RECALL_ON_OPEN)) != 0;
            req.key = key;
            p.thumbMap.emplace(std::move(key), -2);
            thumbs_.Request(std::move(req));
        } else if (found->second >= 0) {
            return found->second;
        }
    }
    return IconFor(paneIndex, item.iconIndex);
}

void ExplorerWindow::OnThumbDone(LPARAM lParam) {
    std::unique_ptr<ThumbResult> r(reinterpret_cast<ThumbResult*>(lParam));
    if (!r || r->pane < 0 || r->pane > 1) {
        if (r && r->bitmap) {
            DeleteObject(r->bitmap);
        }
        return;
    }
    Pane& p = panes_[r->pane];
    if (r->epoch != p.thumbEpoch || !p.thumbList) {
        if (r->bitmap) {
            DeleteObject(r->bitmap);
        }
        return;
    }
    if (r->dropped) {
        p.thumbMap.erase(r->key);  // sera redemandée si l'élément redevient visible
        return;
    }
    const auto found = p.thumbMap.find(r->key);
    if (found == p.thumbMap.end()) {
        if (r->bitmap) {
            DeleteObject(r->bitmap);  // annulée entre-temps
        }
        return;
    }
    if (r->bitmap) {
        found->second = ImageList_Add(p.thumbList, r->bitmap, nullptr);
        DeleteObject(r->bitmap);
        if (!thumbRedrawPending_) {
            thumbRedrawPending_ = true;
            SetTimer(hwnd_, kTimerThumbRedraw, 50, nullptr);  // regroupe les rafraîchissements
        }
    } else {
        found->second = -1;  // pas de vignette pour ce type : icône
    }
}

// =================================================================================================
// Recherche
// =================================================================================================

void ExplorerWindow::OnSearchTextChanged() {
    Tab& t = ActiveTab();
    t.filter = WindowText(search_);
    KillTimer(hwnd_, kTimerSearch);
    if (recursive_) {
        if (t.filter.empty()) {
            if (t.searchMode) {
                ExitSearch(activePane_, t);
            } else {
                ApplyFilterAndSort(activePane_, t, nullptr);
            }
        } else {
            SetTimer(hwnd_, kTimerSearch, 400, nullptr);  // attend la fin de la frappe
        }
    } else {
        if (t.searchMode) {
            ExitSearch(activePane_, t);
        } else {
            ApplyFilterAndSort(activePane_, t, nullptr);
        }
    }
    UpdateStatus();
}

void ExplorerWindow::StartSearch(int paneIndex, Tab& tab, const std::wstring& query) {
    if (query.empty()) {
        ExitSearch(paneIndex, tab);
        return;
    }
    if (tab.path.empty()) {
        return;
    }
    {
        const NameMatcher check(query, regex_);
        if (!check.Valid()) {
            // Regex invalide : on ne lance rien, l'erreur est affichée dans la barre d'état.
            tab.filterError = check.Error();
            if (paneIndex == activePane_) {
                UpdateStatus();
            }
            return;
        }
    }
    tab.filterError.clear();
    CancelSearch(tab);
    tab.searchMode = true;
    tab.searchRegex = regex_;
    tab.searching = true;
    tab.loading = false;
    tab.error = 0;
    tab.searchQuery = query;
    tab.filter = query;
    tab.gen = nextGen_++;
    tab.allItems.clear();
    tab.viewItems.clear();
    tab.searchFound = 0;
    tab.searchDirs = 0;
    tab.searchTruncated = false;
    ComputeCounts(tab);
    tab.cancel = std::make_shared<std::atomic<bool>>(false);

    auto* job = new SearchJob();
    job->hwnd = hwnd_;
    job->tabId = tab.id;
    job->gen = tab.gen;
    job->root = tab.path;
    job->query = query;
    job->regex = regex_;
    job->showHidden = showHidden_;
    job->cancel = tab.cancel;

    if (IsDisplayed(paneIndex, tab)) {
        EnsureColumns(paneIndex);
        UpdateSortHeader(paneIndex);
        ReloadListView(paneIndex, nullptr);
    }
    UpdateTabStrip(paneIndex);
    if (!StartThread(SearchThread, job)) {
        delete job;
        tab.searching = false;
    }
    if (paneIndex == activePane_) {
        UpdateChrome();
    }
}

void ExplorerWindow::CancelSearch(Tab& tab) {
    if (tab.cancel) {
        tab.cancel->store(true);
        tab.cancel.reset();
    }
    tab.searching = false;
}

void ExplorerWindow::ExitSearch(int paneIndex, Tab& tab) {
    CancelSearch(tab);
    if (!tab.searchMode) {
        return;
    }
    tab.searchMode = false;
    tab.searchQuery.clear();
    tab.allItems.clear();
    tab.viewItems.clear();
    ComputeCounts(tab);
    if (IsDisplayed(paneIndex, tab)) {
        EnsureColumns(paneIndex);
        UpdateSortHeader(paneIndex);
        ReloadListView(paneIndex, nullptr);
    }
    BeginEnum(paneIndex, tab);
    UpdateTabStrip(paneIndex);
    if (paneIndex == activePane_) {
        UpdateChrome();
    }
}

void ExplorerWindow::OnSearchChunk(LPARAM lParam) {
    std::unique_ptr<SearchChunk> c(reinterpret_cast<SearchChunk*>(lParam));
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!c || !FindTab(c->tabId, &paneIndex, &t) || t->gen != c->gen || !t->searchMode) {
        return;
    }
    t->searchDirs = c->dirs;
    if (!c->items.empty()) {
        for (auto& item : c->items) {
            if (item.isDir) {
                ++t->dirCount;
            } else {
                ++t->fileCount;
                t->totalBytes += item.size;
            }
            t->viewItems.push_back(item);
            t->allItems.push_back(std::move(item));
        }
        t->searchFound = t->allItems.size();
        if (IsDisplayed(paneIndex, *t)) {
            // Ajout en fin de liste sans re-trier pendant la recherche (la sélection reste stable).
            ListView_SetItemCountEx(panes_[paneIndex].list, static_cast<int>(t->viewItems.size()),
                                    LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
        }
    }
    if (paneIndex == activePane_ && IsDisplayed(paneIndex, *t)) {
        UpdateStatus();
    }
}

void ExplorerWindow::OnSearchDone(LPARAM lParam) {
    std::unique_ptr<SearchDone> d(reinterpret_cast<SearchDone*>(lParam));
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!d || !FindTab(d->tabId, &paneIndex, &t) || t->gen != d->gen || !t->searchMode) {
        return;
    }
    t->searching = false;
    t->cancel.reset();
    t->searchDirs = d->stats.scannedDirs;
    t->searchTruncated = d->stats.truncated;
    t->searchFound = t->allItems.size();
    ApplyFilterAndSort(paneIndex, *t, nullptr);
    if (paneIndex == activePane_) {
        UpdateStatus();
    }
}

void ExplorerWindow::SetRecursive(bool on) {
    recursive_ = on;
    Button_SetCheck(chkRecursive_, on ? BST_CHECKED : BST_UNCHECKED);
    InvalidateRect(chkRecursive_, nullptr, FALSE);
    SendMessageW(search_, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(on ? (regex_ ? L"Regex dans les sous-dossiers" : L"Rechercher dans les sous-dossiers")
                                             : (regex_ ? L"Filtrer par regex" : L"Filtrer le dossier (*.jpg;*.png)")));
    KillTimer(hwnd_, kTimerSearch);
    Tab& t = ActiveTab();
    if (on && !t.filter.empty()) {
        StartSearch(activePane_, t, t.filter);
    } else if (!on && t.searchMode) {
        ExitSearch(activePane_, t);
    }
}

void ExplorerWindow::SetRegex(bool on) {
    regex_ = on;
    Button_SetCheck(chkRegex_, on ? BST_CHECKED : BST_UNCHECKED);
    InvalidateRect(chkRegex_, nullptr, FALSE);
    UpdateMenuChecks();
    // Réapplique le filtre ou relance la recherche avec la nouvelle syntaxe.
    const bool searching = ActiveTab().searchMode;
    SetRecursive(recursive_);  // met à jour l'invite ; relance la recherche si besoin
    Tab& t = ActiveTab();
    if (!searching && !t.searchMode) {
        ApplyFilterAndSort(activePane_, t, nullptr);
    }
    UpdateStatus();
}

void ExplorerWindow::SetSearchBoxText(const std::wstring& text) {
    if (WindowText(search_) == text) {
        return;
    }
    suppressSearchChange_ = true;
    SetWindowTextW(search_, text.c_str());
    suppressSearchChange_ = false;
}

// =================================================================================================
// Arborescence
// =================================================================================================

void ExplorerWindow::InitTree() {
    TreeView_SetImageList(tree_, GetShellImageList(SHIL_SMALL), TVSIL_NORMAL);
    int pcIcon = 0;
    SHSTOCKICONINFO sii{};
    sii.cbSize = sizeof(sii);
    if (SUCCEEDED(SHGetStockIconInfo(SIID_DESKTOPPC, SHGSI_SYSICONINDEX | SHGSI_SMALLICON, &sii))) {
        pcIcon = sii.iSysImageIndex;
    }
    const std::wstring profile = KnownFolder(FOLDERID_Profile);
    const int favIcon = profile.empty() ? pcIcon : GetRealIconIndex(profile);
    HTREEITEM fav = AddTreeItem(TVI_ROOT, L"Favoris", L"", true, kTreeFavorites, favIcon);
    HTREEITEM pc = AddTreeItem(TVI_ROOT, L"Ce PC", L"", true, kTreeThisPC, pcIcon);
    TreeView_Expand(tree_, fav, TVE_EXPAND);
    TreeView_Expand(tree_, pc, TVE_EXPAND);
}

HTREEITEM ExplorerWindow::AddTreeItem(HTREEITEM parent, const std::wstring& title, const std::wstring& path,
                                      bool hasChildren, int kind, int icon, HTREEITEM insertAfter) {
    auto* node = new TreeNode();
    node->id = nextTreeNodeId_++;
    node->path = path;
    node->kind = kind;
    TVINSERTSTRUCTW ins{};
    ins.hParent = parent;
    ins.hInsertAfter = insertAfter;
    ins.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_CHILDREN;
    ins.item.pszText = const_cast<LPWSTR>(title.c_str());
    ins.item.lParam = reinterpret_cast<LPARAM>(node);
    ins.item.cChildren = hasChildren ? 1 : 0;  // peuplé à l'ouverture (TVN_ITEMEXPANDING)
    ins.item.iImage = icon;
    ins.item.iSelectedImage = icon;
    HTREEITEM item = TreeView_InsertItem(tree_, &ins);
    if (!item) {
        delete node;
    } else {
        treeItems_[node->id] = item;
    }
    return item;
}

void ExplorerWindow::PopulateTreeChildren(HTREEITEM item) {
    TreeNode* node = NodeOf(tree_, item);
    if (!node || node->populated) {
        return;
    }
    node->populated = true;
    static const int folderIcon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    int added = 0;
    if (node->kind == kTreeFavorites) {
        struct Fav {
            const KNOWNFOLDERID* id;
            const wchar_t* name;
        };
        const Fav favs[] = {{&FOLDERID_Profile, L"Dossier personnel"}, {&FOLDERID_Desktop, L"Bureau"},
                            {&FOLDERID_Downloads, L"Téléchargements"},   {&FOLDERID_Documents, L"Documents"},
                            {&FOLDERID_Pictures, L"Images"},             {&FOLDERID_Music, L"Musique"},
                            {&FOLDERID_Videos, L"Vidéos"}};
        for (const auto& f : favs) {
            const std::wstring p = KnownFolder(*f.id);
            if (!p.empty()) {
                AddTreeItem(item, f.name, p, true, kTreeFolder, GetRealIconIndex(p));
                ++added;
            }
        }
    } else if (node->kind == kTreeThisPC) {
        // Liste des lecteurs obtenue en arrière-plan (QueryDrives) ; mise à jour par UpdateTreeDrives.
        for (const auto& d : drives_) {
            AddTreeItem(item, d.label, d.root, true, kTreeFolder, d.icon);
            ++added;
        }
        if (added == 0) {
            return;  // liste pas encore reçue : garder le bouton d'expansion
        }
    } else if (node->kind == kTreeFolder) {
        // Sous-dossiers énumérés en arrière-plan (lecteur réseau lent, disque en veille…) :
        // « Chargement… » en attendant, remplacé dans OnTreeChildren.
        auto* job = new TreeJob();
        job->hwnd = hwnd_;
        job->nodeId = node->id;
        job->path = node->path;
        job->showHidden = showHidden_;
        if (!StartThread(TreeThread, job)) {
            delete job;
            node->populated = false;
            return;
        }
        node->loading = true;
        AddTreeItem(item, L"Chargement…", L"", false, kTreeLoading, folderIcon);
        return;
    }
    if (added == 0) {
        // Plus de bouton d'expansion sur un dossier sans sous-dossier.
        TVITEMW tv{};
        tv.mask = TVIF_CHILDREN | TVIF_HANDLE;
        tv.hItem = item;
        tv.cChildren = 0;
        TreeView_SetItem(tree_, &tv);
    }
}

void ExplorerWindow::OnTreeChildren(LPARAM lParam) {
    std::unique_ptr<TreeResult> r(reinterpret_cast<TreeResult*>(lParam));
    if (!r) {
        return;
    }
    const auto found = treeItems_.find(r->nodeId);
    if (found == treeItems_.end()) {
        return;  // nœud supprimé entre-temps (lecteur retiré…)
    }
    const HTREEITEM item = found->second;
    TreeNode* node = NodeOf(tree_, item);
    if (!node || node->id != r->nodeId || !node->loading) {
        return;
    }
    node->loading = false;
    static const int folderIcon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    ignoreTreeSel_ = true;  // retirer « Chargement… » ne doit pas déclencher de navigation
    SendMessageW(tree_, WM_SETREDRAW, FALSE, 0);
    std::vector<HTREEITEM> placeholders;
    for (HTREEITEM c = TreeView_GetChild(tree_, item); c; c = TreeView_GetNextSibling(tree_, c)) {
        const TreeNode* n = NodeOf(tree_, c);
        if (n && n->kind == kTreeLoading) {
            placeholders.push_back(c);
        }
    }
    for (const auto& [name, path] : r->dirs) {
        AddTreeItem(item, name, path, true, kTreeFolder, folderIcon);
    }
    for (HTREEITEM c : placeholders) {
        TreeView_DeleteItem(tree_, c);
    }
    if (r->dirs.empty()) {
        // Plus de bouton d'expansion sur un dossier sans sous-dossier.
        TVITEMW tv{};
        tv.mask = TVIF_CHILDREN | TVIF_HANDLE;
        tv.hItem = item;
        tv.cChildren = 0;
        TreeView_SetItem(tree_, &tv);
    }
    SendMessageW(tree_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(tree_, nullptr, TRUE);
    ignoreTreeSel_ = false;
    if (!treeSyncTarget_.empty()) {
        const std::wstring target = treeSyncTarget_;
        SyncTreeToPath(target);  // poursuit la descente vers le dossier courant
    }
}

HTREEITEM ExplorerWindow::FindChildByPath(HTREEITEM parent, const std::wstring& path) {
    HTREEITEM child = TreeView_GetChild(tree_, parent);
    while (child) {
        const TreeNode* n = NodeOf(tree_, child);
        if (n && EqualsPath(n->path, path)) {
            return child;
        }
        child = TreeView_GetNextSibling(tree_, child);
    }
    return nullptr;
}

std::wstring ExplorerWindow::TreeItemPath(HTREEITEM item) const {
    const TreeNode* n = NodeOf(tree_, item);
    return n ? n->path : std::wstring();
}

// Sélectionne le dossier courant dans l'arbre en dépliant ses parents. Les niveaux pas encore
// chargés le sont en arrière-plan : la descente reprend à chaque réponse (OnTreeChildren).
void ExplorerWindow::SyncTreeToPath(const std::wstring& path) {
    if (!treeVisible_) {
        treeSyncTarget_.clear();
        return;  // synchronisé quand l'arbre est réaffiché (évite d'énumérer pour rien)
    }
    treeSyncTarget_ = path;
    ignoreTreeSel_ = true;
    HTREEITEM fav = TreeView_GetRoot(tree_);
    HTREEITEM pc = fav ? TreeView_GetNextSibling(tree_, fav) : nullptr;
    HTREEITEM cur = nullptr;
    bool waiting = false;
    if (pc && path.size() >= 3 && path[1] == L':') {
        PopulateTreeChildren(pc);
        TreeView_Expand(tree_, pc, TVE_EXPAND);
        cur = FindChildByPath(pc, path.substr(0, 3));
        size_t start = 3;
        while (cur && start < path.size()) {
            PopulateTreeChildren(cur);
            TreeView_Expand(tree_, cur, TVE_EXPAND);
            const TreeNode* n = NodeOf(tree_, cur);
            if (n && n->loading) {
                waiting = true;  // reprise dans OnTreeChildren
                break;
            }
            size_t next = path.find(L'\\', start);
            if (next == std::wstring::npos) {
                next = path.size();
            }
            cur = FindChildByPath(cur, path.substr(0, next));
            start = next + 1;
        }
    }
    if (waiting) {
        TreeView_SelectItem(tree_, nullptr);  // pas de sélection obsolète pendant le chargement
    } else {
        treeSyncTarget_.clear();
        if (cur) {
            TreeView_SelectItem(tree_, cur);
            TreeView_EnsureVisible(tree_, cur);
        } else {
            TreeView_SelectItem(tree_, nullptr);  // pas de sélection obsolète dans l'arbre
        }
    }
    ignoreTreeSel_ = false;
}

// =================================================================================================
// Actions
// =================================================================================================

bool ExplorerWindow::ListHasFocus() const {
    return GetFocus() == panes_[activePane_].list;
}

void ExplorerWindow::OpenSelection() {
    const auto idx = SelectedIndices(activePane_);
    if (idx.empty()) {
        return;
    }
    Tab& t = ActiveTab();
    if (idx.size() == 1) {
        const FileItem it = t.viewItems[static_cast<size_t>(idx[0])];
        if (it.isDir) {
            Navigate(activePane_, it.path, true);
        } else if (_wcsicmp(PathFindExtensionW(it.path.c_str()), L".lnk") == 0) {
            // Raccourci : sa cible (éventuellement réseau) est vérifiée en arrière-plan ; un dossier
            // s'ouvre ici, tout autre raccourci est lancé normalement.
            Navigate(activePane_, it.path, true);
        } else {
            OpenPath(it.path, false);
        }
        return;
    }
    // Sélection multiple : dossiers dans de nouveaux onglets, fichiers avec leur application.
    std::vector<FileItem> items;
    for (int i : idx) {
        items.push_back(t.viewItems[static_cast<size_t>(i)]);
    }
    if (items.size() > kMaxOpenAtOnce &&
        MessageBoxW(hwnd_, (L"Ouvrir " + std::to_wstring(items.size()) + L" éléments ?").c_str(), L"Native Explorer",
                    MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }
    const int pane = activePane_;
    for (const auto& it : items) {
        if (it.isDir) {
            NewTab(pane, it.path, false);
        } else {
            OpenPath(it.path, false);
        }
    }
}

void ExplorerWindow::RenameSelection() {
    const auto idx = SelectedIndices(activePane_);
    if (idx.size() != 1) {
        MessageBeep(MB_OK);
        return;
    }
    SetFocus(ActivePane().list);
    ListView_EditLabel(ActivePane().list, idx[0]);
}

void ExplorerWindow::DeleteSelection(bool permanent) {
    // Les raccourcis agissaient sur la sélection de la liste même quand le focus était dans
    // l'arborescence (Suppr dans l'arbre supprimait les fichiers sélectionnés à droite).
    if (!ListHasFocus()) {
        MessageBeep(MB_OK);
        return;
    }
    const auto paths = SelectedPaths(activePane_);
    if (paths.empty()) {
        return;
    }
    StartDelete(paths, permanent);
}

void ExplorerWindow::CopySelection(bool cut) {
    std::vector<std::wstring> paths;
    if (GetFocus() == tree_) {
        const std::wstring p = TreeItemPath(TreeView_GetSelection(tree_));
        if (!p.empty()) {
            paths.push_back(p);
        }
    } else {
        paths = SelectedPaths(activePane_);
    }
    if (!paths.empty()) {
        CopyPathsToClipboard(hwnd_, paths, cut);
    }
}

void ExplorerWindow::Paste() {
    Tab& t = ActiveTab();
    if (t.searchMode || t.path.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    PasteInto(t.path);
}

void ExplorerWindow::NewFolder() {
    Tab& t = ActiveTab();
    if (t.searchMode || t.path.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    std::wstring created;
    if (!CreateNewFolder(t.path, &created)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    // Sélectionne le nouveau dossier et lance le renommage dès qu'il apparaît.
    t.saved = SelState{};
    t.saved.selected.push_back(created);
    t.saved.focused = created;
    t.saved.top = 0;
    t.saved.editFocused = true;
    t.hasSaved = true;
    BeginEnum(activePane_, t);
}

void ExplorerWindow::TransferToOtherPane(bool move) {
    if (!dual_) {
        MessageBeep(MB_OK);
        return;
    }
    Tab& dst = panes_[OtherPaneIndex()].Cur();
    const auto paths = SelectedPaths(activePane_);
    if (dst.searchMode || dst.path.empty() || paths.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    FileOpRequest req;
    req.kind = move ? FileOpKind::Move : FileOpKind::Copy;
    req.sources = paths;
    req.destDir = dst.path;
    StartFileOp(std::move(req));
}

void ExplorerWindow::BeginDrag(int paneIndex, bool /*rightButton*/) {
    const auto paths = SelectedPaths(paneIndex);
    if (paths.empty()) {
        return;
    }
    const Tab& t = panes_[paneIndex].Cur();
    dragSourcePane_ = paneIndex;
    dragSourceDir_ = t.searchMode ? L"" : t.path;
    dragPaths_ = paths;
    POINT pt{};
    GetCursorPos(&pt);
    DWORD effect = DROPEFFECT_NONE;
    DoFileDragDrop(panes_[paneIndex].list, paths, pt, &effect);
    dragSourcePane_ = -1;
    dragSourceDir_.clear();
    dragPaths_.clear();
    if (!autoRefreshPending_) {
        autoRefreshPending_ = true;
        SetTimer(hwnd_, kTimerAutoRefresh, 300, nullptr);
    }
}

// =================================================================================================
// IFileDropHost
// =================================================================================================

std::wstring ExplorerWindow::DropDirectory(int paneIndex, POINT screenPt) {
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    POINT cp = screenPt;
    ScreenToClient(p.list, &cp);
    LVHITTESTINFO hit{};
    hit.pt = cp;
    const int idx = ListView_HitTest(p.list, &hit);
    std::wstring dir;
    int highlight = -1;
    if (idx >= 0 && idx < static_cast<int>(t.viewItems.size()) && (hit.flags & LVHT_ONITEM)) {
        const FileItem& it = t.viewItems[static_cast<size_t>(idx)];
        if (it.isDir) {
            const bool isDragged = std::any_of(dragPaths_.begin(), dragPaths_.end(),
                                               [&](const std::wstring& d) { return EqualsPath(d, it.path); });
            if (!isDragged) {
                dir = it.path;
                highlight = idx;
            }
        }
    }
    if (dir.empty() && highlight < 0 && !t.searchMode) {
        dir = t.path;
    }
    // Déposer dans le dossier d'origine du glisser : rien à faire.
    if (highlight < 0 && dragSourcePane_ >= 0 && !dragSourceDir_.empty() && EqualsPath(dir, dragSourceDir_)) {
        dir.clear();
    }
    // Un dossier ne peut pas être déposé dans lui-même ni dans un de ses sous-dossiers.
    for (const auto& d : dragPaths_) {
        if (!dir.empty() && IsSameOrInside(d, dir)) {
            dir.clear();
            highlight = -1;
        }
    }
    SetDropHighlight(paneIndex, highlight);
    return dir;
}

void ExplorerWindow::DropLeave(int paneIndex) {
    SetDropHighlight(paneIndex, -1);
}

void ExplorerWindow::DropCompleted(int /*paneIndex*/) {
    if (!autoRefreshPending_) {
        autoRefreshPending_ = true;
        SetTimer(hwnd_, kTimerAutoRefresh, 300, nullptr);
    }
}

// =================================================================================================
// Opérations de fichiers en arrière-plan
// =================================================================================================

namespace {

std::wstring PathKey(const std::wstring& path) {
    return Lower(StripTrailingSlash(path));
}

}  // namespace

bool ExplorerWindow::StartFileOp(FileOpRequest request) {
    if (request.kind == FileOpKind::Copy || request.kind == FileOpKind::Move) {
        if (request.destDir.empty() || FilterSources(request.kind, request.sources, request.destDir).empty()) {
            MessageBeep(MB_OK);  // rien à faire (déplacement vers le même dossier, dossier dans lui-même)
            return false;
        }
    }
    if (request.sources.empty() && request.items.empty()) {
        return false;
    }
    if (!fileOps_.Start(hwnd_, std::move(request))) {
        MessageBoxW(hwnd_, L"Impossible de démarrer l'opération (ressources insuffisantes).", L"Native Explorer",
                    MB_ICONERROR | MB_OK);
        return false;
    }
    UpdateOpsState();
    return true;
}

void ExplorerWindow::UpdateOpsState() {
    // Windows prévient l'utilisateur au lieu de couper une copie en cours lors de l'arrêt.
    if (fileOps_.Running() > 0) {
        ShutdownBlockReasonCreate(hwnd_, L"Native Explorer : copie ou déplacement de fichiers en cours");
    } else {
        ShutdownBlockReasonDestroy(hwnd_);
    }
    UpdateStatus();
}

void ExplorerWindow::OnFileOpDone(LPARAM lParam) {
    std::unique_ptr<FileOpResult> r(reinterpret_cast<FileOpResult*>(lParam));
    fileOps_.Finished();
    if (r) {
        const FileOpRequest& req = r->request;
        const bool ok = SUCCEEDED(r->hr) && !r->aborted && !r->nothingToDo;

        // Couper/coller : vider le presse-papiers seulement s'il contient encore ce qui a été collé.
        if (req.kind == FileOpKind::Move && req.clipboardSeq != 0 && ok &&
            GetClipboardSequenceNumber() == req.clipboardSeq && OpenClipboard(hwnd_)) {
            EmptyClipboard();
            CloseClipboard();
        }

        if (!req.isUndo && r->undo.type != UndoType::None && !r->undo.items.empty()) {
            PushUndo(std::move(r->undo));
        }

        std::unordered_set<std::wstring> removed;
        for (const auto& p : r->removed) {
            removed.insert(PathKey(p));
        }
        for (int i = 0; i < 2; ++i) {
            Pane& p = panes_[i];
            for (int k = 0; k < static_cast<int>(p.tabList.size()); ++k) {
                Tab& t = *p.tabList[static_cast<size_t>(k)];
                if (t.searchMode) {
                    // Résultats de recherche : on retire seulement les éléments déplacés/supprimés.
                    if (!removed.empty()) {
                        const size_t before = t.allItems.size();
                        t.allItems.erase(std::remove_if(t.allItems.begin(), t.allItems.end(),
                                                        [&](const FileItem& f) { return removed.count(PathKey(f.path)) > 0; }),
                                         t.allItems.end());
                        if (t.allItems.size() != before) {
                            t.searchFound = t.allItems.size();
                            ApplyFilterAndSort(i, t, nullptr);
                        }
                    }
                    continue;
                }
                const bool touched = std::any_of(r->affected.begin(), r->affected.end(),
                                                 [&](const std::wstring& d) { return EqualsPath(d, t.path); });
                if (!touched || t.path.empty()) {
                    continue;
                }
                if (k == p.active && (i == 0 || dual_)) {
                    if (!t.loading) {
                        BeginEnum(i, t);
                    }
                } else {
                    t.stale = true;
                }
            }
        }

        if (r->aborted) {
            FlashStatus(L"Opération interrompue");
        } else if (FAILED(r->hr) && r->hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            wchar_t buf[96];
            swprintf_s(buf, L"Échec de l'opération (code 0x%08X)", static_cast<unsigned>(r->hr));
            FlashStatus(buf);
        }
    }
    UpdateOpsState();
    if (closeWhenIdle_ && fileOps_.Running() == 0) {
        DestroyWindow(hwnd_);
    }
}

void ExplorerWindow::PushUndo(UndoRecord record) {
    undo_.push_back(std::move(record));
    while (undo_.size() > kMaxUndo) {
        undo_.pop_front();
    }
    UpdateMenuChecks();
}

void ExplorerWindow::UndoLast() {
    if (undo_.empty()) {
        MessageBeep(MB_OK);
        FlashStatus(L"Rien à annuler");
        return;
    }
    const UndoRecord& rec = undo_.back();
    FileOpRequest req;
    req.isUndo = true;
    switch (rec.type) {
    case UndoType::RecycleCreated: {
        // Annuler une copie = mettre les copies à la Corbeille (jamais de suppression définitive).
        for (const auto& it : rec.items) {
            if (GetFileAttributesW(it.src.c_str()) != INVALID_FILE_ATTRIBUTES) {
                req.sources.push_back(it.src);
            }
        }
        if (req.sources.empty()) {
            undo_.pop_back();
            UpdateMenuChecks();
            FlashStatus(L"Les éléments copiés n'existent plus : rien à annuler");
            return;
        }
        const std::wstring text = L"Annuler " + rec.label + L" ?\n\n" + std::to_wstring(req.sources.size()) +
                                  L" élément(s) créé(s) par la copie seront placés dans la Corbeille.";
        if (MessageBoxW(hwnd_, text.c_str(), L"Annuler", MB_ICONQUESTION | MB_YESNO) != IDYES) {
            return;
        }
        req.kind = FileOpKind::Recycle;
        break;
    }
    case UndoType::MoveBack:
        req.kind = FileOpKind::MoveBack;
        req.items = rec.items;
        break;
    case UndoType::Restore:
        req.kind = FileOpKind::Restore;
        req.items = rec.items;
        break;
    default:
        undo_.pop_back();
        UpdateMenuChecks();
        return;
    }
    UndoRecord saved = std::move(undo_.back());
    undo_.pop_back();
    if (!StartFileOp(std::move(req))) {
        undo_.push_back(std::move(saved));
    }
    UpdateMenuChecks();
}

void ExplorerWindow::StartDelete(const std::vector<std::wstring>& paths, bool permanent) {
    if (paths.empty()) {
        return;
    }
    FileOpRequest req;
    req.kind = permanent ? FileOpKind::Delete : FileOpKind::Recycle;
    req.sources = paths;
    StartFileOp(std::move(req));
}

void ExplorerWindow::PasteInto(const std::wstring& dir) {
    std::vector<std::wstring> paths;
    bool move = false;
    DWORD seq = 0;
    if (dir.empty() || !ReadClipboardFiles(hwnd_, &paths, &move, &seq)) {
        MessageBeep(MB_OK);
        return;
    }
    FileOpRequest req;
    req.kind = move ? FileOpKind::Move : FileOpKind::Copy;
    req.sources = std::move(paths);
    req.destDir = dir;
    req.clipboardSeq = move ? seq : 0;
    StartFileOp(std::move(req));
}

bool ExplorerWindow::ShowMultiFolderMenu(int paneIndex, const std::vector<std::wstring>& paths, POINT screenPt) {
    if (paths.size() < 2) {
        return false;
    }
    const std::wstring parent = ParentPath(paths[0]);
    const bool sameParent = std::all_of(paths.begin(), paths.end(),
                                        [&](const std::wstring& p) { return EqualsPath(ParentPath(p), parent); });
    if (sameParent) {
        return false;  // menu du Shell complet
    }
    // Éléments de dossiers différents (résultats de recherche) : le menu du Shell n'agirait que sur
    // une partie de la sélection. Ce menu-ci agit toujours sur TOUS les éléments.
    Tab& t = panes_[paneIndex].Cur();
    std::vector<std::wstring> dirs;
    for (int i : SelectedIndices(paneIndex)) {
        if (t.viewItems[static_cast<size_t>(i)].isDir) {
            dirs.push_back(t.viewItems[static_cast<size_t>(i)].path);
        }
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return true;
    }
    const std::wstring count = L" (" + std::to_wstring(paths.size()) + L" éléments)";
    AppendMenuW(menu, MF_STRING, kMfOpen, L"Ouvrir");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMfCut, L"Couper");
    AppendMenuW(menu, MF_STRING, kMfCopy, L"Copier");
    AppendMenuW(menu, MF_STRING, kMfDelete, (L"Supprimer" + count).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMfCopyPath, L"Copier le chemin");
    if (!dirs.empty()) {
        AppendMenuW(menu, MF_STRING, kMfFolderSize, L"Calculer la taille");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMfProperties, L"Propriétés");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr));
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    DestroyMenu(menu);
    switch (cmd) {
    case kMfOpen:
        OpenSelection();
        break;
    case kMfCut:
    case kMfCopy:
        CopyPathsToClipboard(hwnd_, paths, cmd == kMfCut);
        break;
    case kMfDelete:
        StartDelete(paths, shift);
        break;
    case kMfCopyPath:
        OnCommand(IDM_COPY_PATH, 0, nullptr);
        break;
    case kMfFolderSize:
        StartDirSizes(paneIndex, t, dirs);
        break;
    case kMfProperties:
        OnCommand(IDM_PROPERTIES, 0, nullptr);
        break;
    default:
        break;
    }
    return true;
}

void ExplorerWindow::FlashStatus(const std::wstring& text) {
    flash_ = text;
    SetTimer(hwnd_, kTimerFlash, 5000, nullptr);
    UpdateStatus();
}

// =================================================================================================
// Lecteurs
// =================================================================================================

namespace {

int DriveIndexByRoot(const std::vector<DriveInfo>& drives, const std::wstring& root) {
    for (size_t i = 0; i < drives.size(); ++i) {
        if (EqualsPath(drives[i].root, root)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::wstring ComboText(HWND combo, int index) {
    if (index < 0) {
        return {};
    }
    const LRESULT len = SendMessageW(combo, CB_GETLBTEXTLEN, static_cast<WPARAM>(index), 0);
    if (len == CB_ERR || len <= 0 || len > 1024) {
        return {};
    }
    std::wstring s(static_cast<size_t>(len) + 1, L'\0');
    SendMessageW(combo, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(s.data()));
    s.resize(static_cast<size_t>(len));
    return s;
}

}  // namespace

void ExplorerWindow::RefreshDrives() {
    auto* job = new DrivesJob();
    job->hwnd = hwnd_;
    job->gen = ++drivesGen_;
    if (!StartThread(DrivesThread, job)) {
        delete job;
    }
}

void ExplorerWindow::OnDrivesDone(LPARAM lParam) {
    std::unique_ptr<DrivesResult> r(reinterpret_cast<DrivesResult*>(lParam));
    if (!r || r->gen != drivesGen_) {
        return;  // une requête plus récente est en cours
    }
    drives_ = std::move(r->drives);
    bool dropped = false;
    for (const auto& p : panes_) {
        if (p.drives && SendMessageW(p.drives, CB_GETDROPPEDSTATE, 0, 0)) {
            dropped = true;
        }
    }
    if (dropped) {
        // Reconstruire une liste ouverte la refermerait : on met à jour les textes seulement.
        drivesDirty_ = true;
        for (const auto& p : panes_) {
            InvalidateRect(p.drives, nullptr, FALSE);
        }
    } else {
        RebuildDriveCombos();
    }
    UpdateTreeDrives();
}

void ExplorerWindow::RebuildDriveCombos() {
    for (int i = 0; i < 2; ++i) {
        HWND c = panes_[i].drives;
        if (!c) {
            continue;
        }
        SendMessageW(c, WM_SETREDRAW, FALSE, 0);
        SendMessageW(c, CB_RESETCONTENT, 0, 0);
        for (const auto& d : drives_) {
            SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.root.c_str()));
        }
        SendMessageW(c, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(Scale(340)), 0);
        UpdateDriveCombo(i);
        SendMessageW(c, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(c, nullptr, TRUE);
    }
}

void ExplorerWindow::UpdateDriveCombo(int paneIndex) {
    Pane& p = panes_[paneIndex];
    if (!p.drives || p.tabList.empty() || SendMessageW(p.drives, CB_GETDROPPEDSTATE, 0, 0)) {
        return;
    }
    const std::wstring& path = p.Cur().path;
    int sel = -1;
    if (path.size() >= 2 && path[1] == L':') {
        const int count = static_cast<int>(SendMessageW(p.drives, CB_GETCOUNT, 0, 0));
        for (int k = 0; k < count; ++k) {
            const std::wstring root = ComboText(p.drives, k);
            if (!root.empty() && std::towupper(root[0]) == std::towupper(path[0])) {
                sel = k;
                break;
            }
        }
    }
    if (static_cast<int>(SendMessageW(p.drives, CB_GETCURSEL, 0, 0)) != sel) {
        SendMessageW(p.drives, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);  // pas de notification envoyée
    }
}

void ExplorerWindow::NavigateToDrive(int paneIndex, int comboIndex) {
    const std::wstring root = ComboText(panes_[paneIndex].drives, comboIndex);
    if (root.empty()) {
        return;
    }
    SetActivePane(paneIndex, false);
    // Vérifié en arrière-plan : « lecteur non prêt » (lecteur vide) est signalé dans la barre
    // d'état et la liste revient sur le lecteur courant (NavigationFailed).
    Navigate(paneIndex, root, true);
}

void ExplorerWindow::OpenDriveList(int paneIndex) {
    if (paneIndex == 1 && !dual_) {
        SetDualPane(true);
    }
    SetActivePane(paneIndex, false);
    SetFocus(panes_[paneIndex].drives);
    SendMessageW(panes_[paneIndex].drives, CB_SHOWDROPDOWN, TRUE, 0);
}

void ExplorerWindow::UpdateTreeDrives() {
    HTREEITEM fav = TreeView_GetRoot(tree_);
    HTREEITEM pc = fav ? TreeView_GetNextSibling(tree_, fav) : nullptr;
    const TreeNode* pcNode = NodeOf(tree_, pc);
    if (!pcNode || !pcNode->populated) {
        return;
    }
    ignoreTreeSel_ = true;
    HTREEITEM prev = TVI_FIRST;
    for (const auto& d : drives_) {
        HTREEITEM child = FindChildByPath(pc, d.root);
        if (child) {
            TVITEMW tv{};
            tv.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
            tv.hItem = child;
            tv.pszText = const_cast<LPWSTR>(d.label.c_str());
            tv.iImage = d.icon;
            tv.iSelectedImage = d.icon;
            TreeView_SetItem(tree_, &tv);
        } else {
            child = AddTreeItem(pc, d.label, d.root, true, kTreeFolder, d.icon, prev);
        }
        if (child) {
            prev = child;
        }
    }
    // Lecteurs retirés (clé USB débranchée…).
    std::vector<HTREEITEM> gone;
    for (HTREEITEM c = TreeView_GetChild(tree_, pc); c; c = TreeView_GetNextSibling(tree_, c)) {
        const TreeNode* n = NodeOf(tree_, c);
        if (!n || DriveIndexByRoot(drives_, n->path) < 0) {
            gone.push_back(c);
        }
    }
    for (HTREEITEM c : gone) {
        TreeView_DeleteItem(tree_, c);
    }
    TVITEMW tv{};
    tv.mask = TVIF_CHILDREN | TVIF_HANDLE;
    tv.hItem = pc;
    tv.cChildren = drives_.empty() ? 0 : 1;
    TreeView_SetItem(tree_, &tv);
    ignoreTreeSel_ = false;
}

bool ExplorerWindow::OnDriveMeasureItem(MEASUREITEMSTRUCT* mis) {
    if (!mis || mis->CtlType != ODT_COMBOBOX || (mis->CtlID != IDC_DRIVES && mis->CtlID != IDC_DRIVES_RIGHT)) {
        return false;
    }
    mis->itemHeight = static_cast<UINT>(mis->itemID == static_cast<UINT>(-1) ? Scale(20) : Scale(28));
    return true;
}

bool ExplorerWindow::OnDriveDrawItem(const DRAWITEMSTRUCT* dis) {
    if (!dis || dis->CtlType != ODT_COMBOBOX || (dis->CtlID != IDC_DRIVES && dis->CtlID != IDC_DRIVES_RIGHT)) {
        return false;
    }
    const Palette& pal = pal_ ? *pal_ : theme::Get(false);
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    const bool field = (dis->itemState & ODS_COMBOBOXEDIT) != 0;
    const bool selected = (dis->itemState & ODS_SELECTED) != 0;
    const COLORREF bg = field ? pal.edit : (selected ? pal.hover : pal.window);
    FillRect(hdc, &rc, theme::Brush(bg));

    const std::wstring root = ComboText(dis->hwndItem, static_cast<int>(dis->itemID));
    const int di = DriveIndexByRoot(drives_, root);
    HGDIOBJ oldFont = SelectObject(hdc, font_);
    SetBkMode(hdc, TRANSPARENT);
    int x = rc.left + Scale(4);
    if (di < 0) {
        // Chemin réseau UNC ou dossier sans lettre de lecteur.
        SetTextColor(hdc, pal.subtext);
        RECT t{x, rc.top, rc.right - Scale(2), rc.bottom};
        DrawTextW(hdc, field ? L"\\\\" : root.c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, oldFont);
        return true;
    }
    const DriveInfo& d = drives_[static_cast<size_t>(di)];
    int iw = 16;
    int ih = 16;
    ImageList_GetIconSize(smallImages_, &iw, &ih);
    ImageList_Draw(smallImages_, d.icon, hdc, x, rc.top + (rc.bottom - rc.top - ih) / 2, ILD_TRANSPARENT);
    x += iw + Scale(6);
    RECT t{x, rc.top, rc.right - Scale(8), rc.bottom};
    SetTextColor(hdc, pal.text);
    if (field) {
        DrawTextW(hdc, root.substr(0, 2).c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else {
        std::wstring right;
        if (!d.ready) {
            right = L"aucun support";
        } else if (d.hasSpace) {
            right = FormatSize(d.freeBytes) + L" libres sur " + FormatSize(d.totalBytes);
        }
        RECT measure{};
        DrawTextW(hdc, right.c_str(), -1, &measure, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        RECT tr = t;
        tr.left = std::max(t.left, t.right - (measure.right - measure.left));
        SetTextColor(hdc, pal.subtext);
        DrawTextW(hdc, right.c_str(), -1, &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        RECT lr = t;
        lr.right = tr.left - Scale(12);
        SetTextColor(hdc, pal.text);
        DrawTextW(hdc, d.label.c_str(), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(hdc, oldFont);
    return true;
}

// =================================================================================================
// Tailles de dossiers
// =================================================================================================

void ExplorerWindow::StartDirSizes(int paneIndex, Tab& tab, const std::vector<std::wstring>& dirs) {
    if (dirs.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    if (!tab.sizeCancel) {
        tab.sizeCancel = std::make_shared<std::atomic<bool>>(false);
    }
    std::unordered_set<std::wstring> keys;
    for (const auto& d : dirs) {
        const std::wstring key = PathKey(d);
        keys.insert(key);
        tab.dirSizes[key] = Tab::DirSize{0, 1};
    }
    for (auto* list : {&tab.allItems, &tab.viewItems}) {
        for (auto& it : *list) {
            if (it.isDir && keys.count(PathKey(it.path))) {
                it.dirSizeState = 1;
            }
        }
    }
    auto* job = new DirSizeJob();
    job->hwnd = hwnd_;
    job->tabId = tab.id;
    job->gen = tab.sizeGen;
    job->dirs = dirs;
    job->cancel = tab.sizeCancel;
    if (!StartThread(DirSizeThread, job)) {
        delete job;
    }
    if (IsDisplayed(paneIndex, tab)) {
        InvalidateRect(panes_[paneIndex].list, nullptr, FALSE);
    }
}

void ExplorerWindow::CancelDirSizes(Tab& tab) {
    if (tab.sizeCancel) {
        tab.sizeCancel->store(true);
        tab.sizeCancel.reset();
    }
    ++tab.sizeGen;  // résultats encore en vol ignorés
    for (auto it = tab.dirSizes.begin(); it != tab.dirSizes.end();) {
        it = (it->second.state == 1) ? tab.dirSizes.erase(it) : std::next(it);
    }
}

void ExplorerWindow::OnDirSizeDone(LPARAM lParam) {
    std::unique_ptr<DirSizeResult> r(reinterpret_cast<DirSizeResult*>(lParam));
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!r || !FindTab(r->tabId, &paneIndex, &t) || t->sizeGen != r->gen) {
        return;
    }
    const std::wstring key = PathKey(r->path);
    const int state = r->incomplete ? 3 : 2;
    t->dirSizes[key] = Tab::DirSize{r->bytes, state};
    for (auto* list : {&t->allItems, &t->viewItems}) {
        for (auto& it : *list) {
            if (it.isDir && PathKey(it.path) == key) {
                it.size = r->bytes;
                it.dirSizeState = state;
            }
        }
    }
    if (IsDisplayed(paneIndex, *t)) {
        InvalidateRect(panes_[paneIndex].list, nullptr, FALSE);
        if (paneIndex == activePane_) {
            UpdateStatus();
        }
    }
}

void ExplorerWindow::ApplyDirSizes(Tab& tab) {
    if (tab.dirSizes.empty()) {
        return;
    }
    for (auto& it : tab.allItems) {
        if (!it.isDir) {
            continue;
        }
        const auto found = tab.dirSizes.find(PathKey(it.path));
        if (found != tab.dirSizes.end()) {
            it.size = found->second.bytes;
            it.dirSizeState = found->second.state;
        }
    }
}

// =================================================================================================
// Aide
// =================================================================================================

void ExplorerWindow::ShowHelp(int id) {
    const wchar_t* title = L"Native Explorer";
    std::wstring text;
    switch (id) {
    case IDM_HELP_SHORTCUTS:
        title = L"Raccourcis clavier";
        text =
            L"NAVIGATION\n"
            L"Alt+Gauche / Alt+Droite\tPrécédent / Suivant\n"
            L"Alt+Haut, Retour arrière\tDossier parent\n"
            L"Ctrl+L, Alt+D\t\tBarre d'adresse\n"
            L"Alt+F1 / Alt+F2\t\tLecteur du panneau gauche / droit\n"
            L"F5\t\t\tActualiser\n\n"
            L"ONGLETS ET PANNEAUX\n"
            L"Ctrl+T / Ctrl+W\t\tNouvel onglet / Fermer l'onglet\n"
            L"Ctrl+Tab, Ctrl+Maj+Tab\tOnglet suivant / précédent\n"
            L"F9\t\t\tDouble panneau\n"
            L"Tab\t\t\tChanger de panneau\n"
            L"Ctrl+Maj+E\t\tArborescence\n"
            L"Alt+P\t\t\tVolet d'aperçu\n\n"
            L"FICHIERS\n"
            L"Ctrl+C / Ctrl+X / Ctrl+V\tCopier / Couper / Coller\n"
            L"Ctrl+Z\t\t\tAnnuler la dernière opération\n"
            L"F6 / Maj+F6\t\tCopier / Déplacer vers l'autre panneau\n"
            L"F2\t\t\tRenommer\n"
            L"Suppr / Maj+Suppr\tCorbeille / Suppression définitive\n"
            L"Ctrl+Maj+N\t\tNouveau dossier\n"
            L"Ctrl+Maj+C\t\tCopier le chemin\n"
            L"Ctrl+Maj+S\t\tCalculer la taille des dossiers\n"
            L"Alt+Entrée\t\tPropriétés\n\n"
            L"RECHERCHE ET AFFICHAGE\n"
            L"Ctrl+F, Ctrl+E\t\tFiltrer le dossier\n"
            L"Ctrl+Maj+F\t\tRecherche dans les sous-dossiers\n"
            L"Ctrl+Maj+R\t\tExpressions régulières\n"
            L"Échap\t\t\tArrêter / effacer la recherche\n"
            L"Ctrl+H\t\t\tFichiers cachés\n"
            L"Ctrl+Maj+2 … 6, Ctrl+molette\tMode d'affichage";
        break;
    case IDM_HELP_SEARCH:
        title = L"Syntaxe de recherche";
        text =
            L"La zone de recherche filtre le dossier courant. Avec « Sous-dossiers », la recherche "
            L"parcourt toute l'arborescence en arrière-plan (50 000 résultats au plus).\n\n"
            L"MODE NORMAL\n"
            L"rapport\t\tnoms contenant « rapport »\n"
            L"*.pdf\t\tnoms se terminant par .pdf\n"
            L"photo??.jpg\t? = un caractère quelconque\n"
            L"*.jpg;*.png\tplusieurs motifs séparés par « ; »\n\n"
            L"TYPE D'ÉLÉMENT (préfixe, dans les deux modes)\n"
            L"file:rapport\tfichiers seulement (aussi « fichier: »)\n"
            L"dir:photo*\tdossiers seulement (aussi « dossier: »)\n"
            L"dir:\t\ttous les dossiers\n\n"
            L"OPTIONS (n'importe où, combinables, fichiers seulement)\n"
            L"ext:pdf\t\textension (plusieurs : ext:jpg,png)\n"
            L"taille:>100Mo\tplus de 100 Mo (aussi <, >=, <=)\n"
            L"taille:1Mo-1Go\tentre deux tailles\n"
            L"taille:5Mo\tde 5 Mo à moins de 6 Mo\n"
            L"taille:vide\tfichiers vides\n"
            L"Unités : o, Ko, Mo, Go, To (base 1024). Ex. : rapport ext:pdf taille:>1Mo\n\n"
            L"MODE REGEX (bouton « .* » ou Ctrl+Maj+R)\n"
            L"Expressions régulières ECMAScript, sans distinction de casse, cherchées dans le nom :\n"
            L"^IMG_\\d{4}\\.jpe?g$\tIMG_0001.jpg, img_1234.jpeg…\n"
            L"\\.(mp4|mkv|avi)$\tvidéos\n"
            L"^(?!.*\\.tmp$)\t\ttout sauf les .tmp\n"
            L"\\d{4}-\\d{2}-\\d{2}\tune date AAAA-MM-JJ dans le nom\n\n"
            L"Une expression invalide est signalée dans la barre d'état.";
        break;
    default:
        title = L"À propos de Native Explorer";
        text =
            L"Native Explorer — version " APP_VERSION_WSTR L"\n\n"
            L"Explorateur de fichiers natif pour Windows (Win32, C++20).\n"
            L"Onglets, double panneau, aperçu, recherche récursive avec expressions régulières, "
            L"opérations sur les fichiers en arrière-plan avec annulation (Ctrl+Z).\n\n"
            L"Les copies, déplacements et suppressions utilisent le moteur de copie de Windows "
            L"(IFileOperation) : mêmes dialogues de conflit et de progression que l'Explorateur.";
        break;
    }
    MessageBoxW(hwnd_, text.c_str(), title, MB_ICONINFORMATION | MB_OK);
}
