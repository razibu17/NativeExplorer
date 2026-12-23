#include "ShellOps.h"

#include "DateFilter.h"
#include "Sorting.h"

#include <winioctl.h>

#include <condition_variable>
#include <mutex>
#include <thread>

#include <cstring>
#include <cwctype>
#include <regex>
#include <unordered_map>

#include <winnetwk.h>

#pragma comment(lib, "mpr.lib")

#include <commoncontrols.h>

namespace {

// --- Icon / type cache per extension -------------------------------------------------------
SRWLOCK g_cacheLock = SRWLOCK_INIT;
// Intentionally never destroyed: worker threads may still use it at exit.
auto* g_infoCache = new std::unordered_map<std::wstring, std::pair<int, std::wstring>>();

bool NeedsPerFileIcon(const std::wstring& extLower) {
    static const wchar_t* kExt[] = {L".exe", L".lnk", L".ico", L".dll", L".url", L".cpl", L".msc", L".scr",
                                    L".appref-ms", L".cur", L".ani"};
    for (const wchar_t* e : kExt) {
        if (extLower == e) {
            return true;
        }
    }
    return false;
}

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// --- Active context menu (to forward WM_INITMENUPOPUP etc.) -------------------------------
IContextMenu2* g_cm2 = nullptr;
IContextMenu3* g_cm3 = nullptr;

std::wstring SystemExe(const wchar_t* name) {
    wchar_t dir[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return JoinPath(dir, name);
}

}  // namespace

HIMAGELIST GetShellImageList(int shil) {
    IImageList* list = nullptr;
    if (FAILED(SHGetImageList(shil, IID_IImageList, reinterpret_cast<void**>(&list))) || !list) {
        SHFILEINFOW sfi{};
        return reinterpret_cast<HIMAGELIST>(
            SHGetFileInfoW(L"C:\\", 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON));
    }
    // The system image list is a process-wide singleton: it is never released.
    return reinterpret_cast<HIMAGELIST>(list);
}

int GetFileIconIndex(const std::wstring& path, bool isDir, DWORD attributes) {
    SHFILEINFOW sfi{};
    DWORD attr = attributes;
    if (attr == 0) {
        attr = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    }
    const wchar_t* query = path.c_str();
    if (isDir) {
        query = L"folder";
        attr = FILE_ATTRIBUTE_DIRECTORY;
    }
    SHGetFileInfoW(query, attr, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
    return sfi.iIcon;
}

int GetRealIconIndex(const std::wstring& path) {
    SHFILEINFOW sfi{};
    if (!SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON)) {
        return GetFileIconIndex(path, true, FILE_ATTRIBUTE_DIRECTORY);
    }
    return sfi.iIcon;
}

bool FillShellInfo(FileItem& item, bool onDisk, bool cachedOnly) {
    std::wstring key = item.isDir ? L"<dir>" : Lower(PathFindExtensionW(item.name.c_str()));
    // Online-only files (OneDrive…) keep the icon of their type: reading theirs would download them.
    constexpr DWORD kOnline = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN;
    item.ownIcon = !item.isDir && onDisk && !(item.attributes & kOnline) && NeedsPerFileIcon(key);

    bool found = false;
    AcquireSRWLockShared(&g_cacheLock);
    auto it = g_infoCache->find(key);
    if (it != g_infoCache->end()) {
        item.iconIndex = it->second.first;
        item.typeName = it->second.second;
        found = true;
    }
    ReleaseSRWLockShared(&g_cacheLock);

    if (!found) {
        if (cachedOnly) {
            static const int plain = GetFileIconIndex(L"file", false, FILE_ATTRIBUTE_NORMAL);
            item.iconIndex = plain;
            return false;
        }
        SHFILEINFOW sfi{};
        SHGetFileInfoW(item.path.c_str(), item.isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES);
        item.iconIndex = sfi.iIcon;
        item.typeName = sfi.szTypeName;
        AcquireSRWLockExclusive(&g_cacheLock);
        (*g_infoCache)[key] = {item.iconIndex, item.typeName};
        ReleaseSRWLockExclusive(&g_cacheLock);
    }
    return true;
}

bool OpenPath(const std::wstring& path, bool isDir) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_DDEWAIT;
    sei.lpVerb = isDir ? L"explore" : nullptr;  // nullptr = default verb (like a double-click in Explorer)
    sei.lpFile = path.c_str();
    const std::wstring folder = ParentPath(path);  // programs start in their own folder, as from Explorer
    sei.lpDirectory = folder.empty() ? nullptr : folder.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        sei.lpVerb = L"open";
        return ShellExecuteExW(&sei) != FALSE;
    }
    return true;
}

bool ShowProperties(HWND hwnd, const std::wstring& path) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = hwnd;
    sei.lpVerb = L"properties";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

HRESULT BindToFolder(const std::wstring& folderPath, IShellFolder** folder) {
    *folder = nullptr;
    PIDLIST_ABSOLUTE pidl = nullptr;
    HRESULT hr = SHParseDisplayName(folderPath.c_str(), nullptr, &pidl, 0, nullptr);
    if (FAILED(hr)) {
        return hr;
    }
    hr = SHBindToObject(nullptr, pidl, nullptr, IID_IShellFolder, reinterpret_cast<void**>(folder));
    CoTaskMemFree(pidl);
    return hr;
}

bool HandleContextMenuMessage(UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    if (msg != WM_INITMENUPOPUP && msg != WM_DRAWITEM && msg != WM_MEASUREITEM && msg != WM_MENUCHAR) {
        return false;
    }
    if (g_cm3) {
        LRESULT r = 0;
        if (SUCCEEDED(g_cm3->HandleMenuMsg2(msg, wParam, lParam, &r))) {
            *result = r;
            return true;
        }
    } else if (g_cm2) {
        if (SUCCEEDED(g_cm2->HandleMenuMsg(msg, wParam, lParam))) {
            *result = (msg == WM_INITMENUPOPUP) ? 0 : TRUE;
            return true;
        }
    }
    return false;
}

UINT InsertMenuExtras(HMENU menu, const std::vector<ContextMenuExtra>& extras, UINT position) {
    for (const auto& e : extras) {
        if (!e.children.empty()) {
            HMENU sub = CreatePopupMenu();
            InsertMenuExtras(sub, e.children);
            InsertMenuW(menu, position++, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(sub), e.text.c_str());
        } else if (e.text.empty()) {
            InsertMenuW(menu, position++, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        } else {
            InsertMenuW(menu, position++, MF_BYPOSITION | MF_STRING | (e.heading ? MF_GRAYED : 0), e.id, e.text.c_str());
        }
    }
    return position;
}

void ShowShellContextMenu(HWND hwnd, const std::vector<std::wstring>& paths, const POINT& screenPt,
                          const std::wstring& folderPath, bool background, const std::vector<ContextMenuExtra>& extras,
                          const ContextMenuHooks& hooks) {
    ContextMenuResult result;
    bool shown = false;
    std::wstring folderDir = folderPath;
    std::vector<std::wstring> items;
    if (!background) {
        if (paths.empty()) {
            return;
        }
        // Items of a search result can come from different folders:
        // IShellFolder::GetUIObjectOf requires a common parent, so those of the first item are kept.
        folderDir = ParentPath(paths[0]);
        if (folderDir.empty()) {
            return;
        }
        for (const auto& p : paths) {
            if (EqualsPath(ParentPath(p), folderDir)) {
                items.push_back(p);
            }
        }
    }

    ComPtr<IShellFolder> folder;
    if (FAILED(BindToFolder(folderDir, folder.Put())) || !folder) {
        return;
    }

    ComPtr<IContextMenu> menu;
    std::vector<PIDLIST_RELATIVE> children;
    HRESULT hr = E_FAIL;
    if (background) {
        hr = folder->CreateViewObject(hwnd, IID_PPV_ARGS(menu.Put()));
    } else {
        for (const auto& path : items) {
            PIDLIST_RELATIVE child = nullptr;
            ULONG eaten = 0;
            std::wstring name = FileNameOf(path);
            if (SUCCEEDED(folder->ParseDisplayName(hwnd, nullptr, name.data(), &eaten, &child, nullptr)) && child) {
                children.push_back(child);
            }
        }
        if (!children.empty()) {
            std::vector<LPCITEMIDLIST> apidl(children.begin(), children.end());
            hr = folder->GetUIObjectOf(hwnd, static_cast<UINT>(apidl.size()), apidl.data(), IID_IContextMenu,
                                       nullptr, menu.PutVoid());
        }
    }

    if (SUCCEEDED(hr) && menu) {
        HMENU popup = CreatePopupMenu();
        if (popup) {
            constexpr UINT kFirst = 1;
            constexpr UINT kLast = 0x7FFF;
            UINT flags = CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME;
            if (hooks.extended) {
                flags |= CMF_EXTENDEDVERBS;
            }
            if (SUCCEEDED(menu->QueryContextMenu(popup, 0, kFirst, kLast, flags))) {
                if (!extras.empty()) {
                    const UINT pos = InsertMenuExtras(popup, extras);
                    InsertMenuW(popup, pos, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
                }
                menu->QueryInterface(IID_IContextMenu3, reinterpret_cast<void**>(&g_cm3));
                if (!g_cm3) {
                    menu->QueryInterface(IID_IContextMenu2, reinterpret_cast<void**>(&g_cm2));
                }
                shown = hooks.beforeShow();
                const int cmd = shown
                                    ? static_cast<int>(TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                                        screenPt.x, screenPt.y, hwnd, nullptr))
                                    : 0;
                if (g_cm3) {
                    g_cm3->Release();
                    g_cm3 = nullptr;
                }
                if (g_cm2) {
                    g_cm2->Release();
                    g_cm2 = nullptr;
                }
                if (cmd > static_cast<int>(kLast)) {
                    result.extraCommand = static_cast<UINT>(cmd);
                } else if (cmd >= static_cast<int>(kFirst)) {
                    const UINT_PTR offset = static_cast<UINT_PTR>(cmd) - kFirst;
                    wchar_t verb[64]{};
                    if (SUCCEEDED(menu->GetCommandString(offset, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb),
                                                         static_cast<UINT>(std::size(verb) - 1)))) {
                        verb[std::size(verb) - 1] = 0;
                    } else {
                        verb[0] = 0;
                    }
                    // These verbs are handled by the application: background operations,
                    // undoable (Ctrl+Z) and applied to ALL selected items.
                    static const wchar_t* kOwnVerbs[] = {L"rename", L"copy", L"cut", L"paste", L"delete"};
                    const wchar_t* own = nullptr;
                    for (const wchar_t* v : kOwnVerbs) {
                        if (_wcsicmp(verb, v) == 0) {
                            own = v;
                        }
                    }
                    if (own) {
                        result.verb = own;
                        result.shift = GetKeyState(VK_SHIFT) < 0;
                    } else {
                        result.invoked = true;
                        hooks.chosen(result);
                        CMINVOKECOMMANDINFOEX info{};
                        info.cbSize = sizeof(info);
                        info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
                        if (GetKeyState(VK_SHIFT) < 0) {
                            info.fMask |= CMIC_MASK_SHIFT_DOWN;
                        }
                        if (GetKeyState(VK_CONTROL) < 0) {
                            info.fMask |= CMIC_MASK_CONTROL_DOWN;
                        }
                        info.hwnd = hwnd;
                        info.lpVerb = MAKEINTRESOURCEA(offset);
                        info.lpVerbW = MAKEINTRESOURCEW(offset);
                        info.lpDirectoryW = folderDir.c_str();
                        info.nShow = SW_SHOWNORMAL;
                        info.ptInvoke = screenPt;
                        menu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&info));
                    }
                }
            }
            DestroyMenu(popup);
        }
    }

    for (auto* child : children) {
        CoTaskMemFree(child);
    }
    if (shown && !result.invoked) {
        hooks.chosen(result);
    }
}

bool RenameItem(HWND hwnd, const std::wstring& path, const std::wstring& newName) {
    if (!IsValidFileName(newName)) {
        return false;
    }
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.Put()))) || !op) {
        return false;
    }
    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.Put()))) || !item) {
        return false;
    }
    op->SetOwnerWindow(hwnd);
    op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_SHOWELEVATIONPROMPT);
    if (FAILED(op->RenameItem(item.Get(), newName.c_str(), nullptr))) {
        return false;
    }
    const HRESULT hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    return SUCCEEDED(hr) && !aborted;
}

bool CreateNewFolder(const std::wstring& parent, std::wstring* createdPath) {
    if (parent.empty()) {
        return false;
    }
    for (int i = 0; i < 100; ++i) {
        std::wstring name = (i == 0) ? std::wstring(T(S::NewFolder)) : Fmt(S::NewFolderNumberedFmt, i + 1);
        std::wstring path = JoinPath(parent, name);
        if (CreateDirectoryW(path.c_str(), nullptr)) {
            SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, path.c_str(), nullptr);
            if (createdPath) {
                *createdPath = path;
            }
            return true;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            return false;
        }
    }
    return false;
}

bool CopyPathsToClipboard(HWND hwnd, const std::vector<std::wstring>& paths, bool cut) {
    // OpenClipboard(nullptr) + EmptyClipboard leaves the clipboard without an owner
    // and makes SetClipboardData fail: an owner window is required.
    if (paths.empty() || !OpenClipboard(hwnd)) {
        return false;
    }
    EmptyClipboard();
    HGLOBAL hg = CreateHDrop(paths);
    if (!hg) {
        CloseClipboard();
        return false;
    }
    if (!SetClipboardData(CF_HDROP, hg)) {
        GlobalFree(hg);
        CloseClipboard();
        return false;
    }

    const UINT effectFmt = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    HGLOBAL he = GlobalAlloc(GHND, sizeof(DWORD));
    if (he) {
        if (auto* effect = static_cast<DWORD*>(GlobalLock(he))) {
            *effect = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
            GlobalUnlock(he);
            if (!SetClipboardData(effectFmt, he)) {
                GlobalFree(he);
            }
        } else {
            GlobalFree(he);
        }
    }
    CloseClipboard();
    return true;
}

bool CopyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) {
        return false;
    }
    EmptyClipboard();
    bool ok = false;
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GHND, bytes);
    if (hg) {
        if (void* dst = GlobalLock(hg)) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hg);
            ok = SetClipboardData(CF_UNICODETEXT, hg) != nullptr;
        }
        if (!ok) {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
    return ok;
}

bool ReadClipboardFiles(HWND hwnd, std::vector<std::wstring>* paths, bool* move, DWORD* sequence) {
    paths->clear();
    *move = false;
    *sequence = GetClipboardSequenceNumber();
    if (!OpenClipboard(hwnd)) {
        return false;
    }
    HANDLE hdrop = GetClipboardData(CF_HDROP);
    if (hdrop) {
        *paths = PathsFromHDrop(static_cast<HDROP>(hdrop));
        const UINT effectFmt = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
        HANDLE he = GetClipboardData(effectFmt);
        if (he && GlobalSize(he) >= sizeof(DWORD)) {
            if (auto* effect = static_cast<DWORD*>(GlobalLock(he))) {
                *move = (*effect & DROPEFFECT_MOVE) != 0;
                GlobalUnlock(he);
            }
        }
    }
    CloseClipboard();
    return !paths->empty();
}

void OpenTerminalHere(const std::wstring& dir) {
    if (dir.empty()) {
        return;
    }
    // Security: the path is NEVER passed on the command line (a folder name containing
    // ';' or '"' could inject commands into wt.exe), and executables are started by
    // absolute path (otherwise a rogue "wt.exe"/"cmd.exe" in the current folder could
    // run). The folder is passed only as the working directory.
    wchar_t wt[MAX_PATH]{};
    const DWORD n = ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\wt.exe", wt, MAX_PATH);
    if (n > 0 && n <= MAX_PATH && GetFileAttributesW(wt) != INVALID_FILE_ATTRIBUTES) {
        const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wt, L"-d .", dir.c_str(), SW_SHOWNORMAL));
        if (r > 32) {
            return;
        }
    }
    const std::wstring cmd = SystemExe(L"cmd.exe");
    if (!cmd.empty()) {
        ShellExecuteW(nullptr, L"open", cmd.c_str(), L"/k", dir.c_str(), SW_SHOWNORMAL);
    }
}

std::wstring SystemErrorText(DWORD error) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring s = buf ? buf : Fmt(S::ErrorCodeFmt, static_cast<unsigned long>(error));
    LocalFree(buf);
    while (!s.empty() && s.back() <= L' ') {
        s.pop_back();
    }
    return s;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &p)) || !p) {
        CoTaskMemFree(p);
        return {};
    }
    std::wstring s = p;
    CoTaskMemFree(p);
    return s;
}

std::vector<std::wstring> EnumDrives() {
    std::vector<std::wstring> drives;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (mask & (1u << i)) {
            wchar_t d[] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
            drives.emplace_back(d);
        }
    }
    return drives;
}

std::vector<DriveInfo> QueryDrives() {
    std::vector<DriveInfo> out;
    for (const auto& d : EnumDrives()) {
        DriveInfo info;
        info.root = d;
        info.type = GetDriveTypeW(d.c_str());
        const std::wstring letter = d.substr(0, 2);
        if (info.type == DRIVE_REMOTE || info.type == DRIVE_NO_ROOT_DIR) {
            // Share name read locally (no access to the server).
            wchar_t remote[512]{};
            DWORD len = static_cast<DWORD>(std::size(remote));
            if (WNetGetConnectionW(letter.c_str(), remote, &len) == NO_ERROR && remote[0]) {
                info.label = std::wstring(remote) + L" (" + letter + L")";
            } else {
                info.label = Fmt(S::NetworkDriveFmt, letter.c_str());
            }
            SHSTOCKICONINFO sii{};
            sii.cbSize = sizeof(sii);
            if (SUCCEEDED(SHGetStockIconInfo(SIID_DRIVENET, SHGSI_SYSICONINDEX | SHGSI_SMALLICON, &sii))) {
                info.icon = sii.iSysImageIndex;
            }
        } else {
            ULARGE_INTEGER freeToCaller{}, total{}, totalFree{};
            if (GetDiskFreeSpaceExW(d.c_str(), &freeToCaller, &total, &totalFree)) {
                info.freeBytes = freeToCaller.QuadPart;
                info.totalBytes = total.QuadPart;
                info.hasSpace = true;
            } else {
                info.ready = false;  // no media (card reader, empty DVD…)
            }
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(d.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME | SHGFI_SYSICONINDEX | SHGFI_SMALLICON)) {
                info.label = sfi.szDisplayName[0] ? sfi.szDisplayName : letter;
                info.icon = sfi.iIcon;
            } else {
                info.label = letter;
                info.icon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

void ComputeDirSize(const std::wstring& root, const std::atomic<bool>& cancel, std::uint64_t* bytes,
                    std::uint64_t* files, bool* incomplete) {
    *bytes = 0;
    *files = 0;
    *incomplete = false;
    std::vector<std::wstring> stack;
    stack.push_back(root);
    while (!stack.empty() && !cancel.load(std::memory_order_relaxed)) {
        const std::wstring dir = std::move(stack.back());
        stack.pop_back();
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(JoinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) {
                *incomplete = true;  // access denied, path too long…
            }
            continue;
        }
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                // Junctions / symbolic links are not followed: no double counting and no loops.
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    stack.push_back(JoinPath(dir, fd.cFileName));
                }
            } else {
                *bytes += (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                ++*files;
            }
        } while (!cancel.load(std::memory_order_relaxed) && FindNextFileW(h, &fd));
        FindClose(h);
    }
}

// --- Name filter -----------------------------------------------------------------------------

struct NameMatcher::Impl {
    bool regex = false;
    bool noPattern = false;  // type prefix alone ("dir:"): any item of the right type
    std::vector<std::wstring> patterns;
    std::wregex re;
    std::vector<std::wstring> exts;  // "ext:": lowercase extensions, without the dot
    bool hasSize = false;            // "size:": range [minSize, maxSize] in bytes
    std::uint64_t minSize = 0;
    std::uint64_t maxSize = UINT64_MAX;
    bool hasDate = false;            // "date:": modified from minDate (included) to maxDate (excluded)
    std::uint64_t minDate = 0;
    std::uint64_t maxDate = UINT64_MAX;
};

namespace {

std::wstring LowerCopy(std::wstring s) {
    for (auto& c : s) {
        c = static_cast<wchar_t>(towlower(c));
    }
    return s;
}

// "1,5GB" -> bytes. *unit receives the size of the unit (1 for bytes).
bool ParseSizeValue(const std::wstring& text, std::uint64_t* bytes, std::uint64_t* unit) {
    size_t i = 0;
    std::wstring number;
    while (i < text.size() && (iswdigit(text[i]) || text[i] == L',' || text[i] == L'.')) {
        number += text[i] == L',' ? L'.' : text[i];
        ++i;
    }
    if (number.empty() || number == L".") {
        return false;
    }
    const std::wstring suffix = LowerCopy(text.substr(i));
    struct Unit {
        const wchar_t* name;
        std::uint64_t size;
    };
    static const Unit units[] = {{L"", 1},           {L"o", 1},           {L"b", 1},
                                 {L"k", 1ull << 10}, {L"ko", 1ull << 10}, {L"kb", 1ull << 10},
                                 {L"m", 1ull << 20}, {L"mo", 1ull << 20}, {L"mb", 1ull << 20},
                                 {L"g", 1ull << 30}, {L"go", 1ull << 30}, {L"gb", 1ull << 30},
                                 {L"t", 1ull << 40}, {L"to", 1ull << 40}, {L"tb", 1ull << 40}};
    // Locale-independent parsing (wcstod expects a comma in a French locale).
    double v = 0;
    double scale = 0;
    for (wchar_t c : number) {
        if (c == L'.') {
            if (scale != 0) {
                return false;  // two decimal separators
            }
            scale = 0.1;
        } else if (scale == 0) {
            v = v * 10 + (c - L'0');
        } else {
            v += (c - L'0') * scale;
            scale /= 10;
        }
        if (v > 1e20) {
            return false;
        }
    }
    for (const auto& u : units) {
        if (suffix == u.name) {
            if (v * static_cast<double>(u.size) > 1.8e19) {
                return false;
            }
            *bytes = static_cast<std::uint64_t>(v * static_cast<double>(u.size) + 0.5);
            *unit = u.size;
            return true;
        }
    }
    return false;
}

// "size:" expression -> inclusive range [lo, hi].
bool ParseSizeFilter(const std::wstring& expr, std::uint64_t* lo, std::uint64_t* hi) {
    const std::wstring e = LowerCopy(expr);
    std::uint64_t v = 0;
    std::uint64_t unit = 1;
    if (e == L"vide" || e == L"empty" || e == L"0") {
        *lo = 0;
        *hi = 0;
        return true;
    }
    const size_t dash = e.find(L'-');
    if (dash != std::wstring::npos && dash > 0) {  // range "1MB-10MB"
        std::uint64_t a = 0;
        std::uint64_t b = 0;
        if (!ParseSizeValue(e.substr(0, dash), &a, &unit) || !ParseSizeValue(e.substr(dash + 1), &b, &unit) || a > b) {
            return false;
        }
        *lo = a;
        *hi = b;
        return true;
    }
    auto parseAfter = [&](size_t n) { return ParseSizeValue(e.substr(n), &v, &unit); };
    if (e.rfind(L">=", 0) == 0 && parseAfter(2)) {
        *lo = v;
        return true;
    }
    if (e.rfind(L"<=", 0) == 0 && parseAfter(2)) {
        *hi = v;
        return true;
    }
    if (e.rfind(L">", 0) == 0 && parseAfter(1)) {
        *lo = v == UINT64_MAX ? v : v + 1;
        return true;
    }
    if (e.rfind(L"<", 0) == 0 && parseAfter(1)) {
        if (v == 0) {
            *lo = 1;  // "<0": nothing
            *hi = 0;
        } else {
            *hi = v - 1;
        }
        return true;
    }
    const size_t start = e.rfind(L"=", 0) == 0 ? 1 : 0;
    if (!parseAfter(start)) {
        return false;
    }
    // Bare value: "5MB" = from 5 MB up to (not including) 6 MB; in bytes, the exact value.
    *lo = v;
    *hi = unit == 1 ? v : v + unit - 1;
    return true;
}

bool KeyIs(const std::wstring& token, const wchar_t* key, std::wstring* value) {
    const size_t len = wcslen(key);
    if (token.size() >= len && _wcsnicmp(token.c_str(), key, len) == 0) {
        *value = token.substr(len);
        return true;
    }
    return false;
}

}  // namespace

NameMatcher::NameMatcher(const std::wstring& query, bool regex) : impl_(std::make_unique<Impl>()) {
    impl_->regex = regex;
    std::wstring q = query.substr(0, 200);
    // "ext:", "size:" / "taille:" and "date:" options, anywhere in the query (separated by
    // spaces): removed from the query; the rest is the name pattern.
    {
        std::wstring rest;
        size_t i = 0;
        while (i < q.size()) {
            const bool tokenStart = i == 0 || q[i - 1] == L' ';
            if (tokenStart && q[i] != L' ') {
                size_t end = q.find(L' ', i);
                if (end == std::wstring::npos) {
                    end = q.size();
                }
                const std::wstring token = q.substr(i, end - i);
                std::wstring value;
                if (KeyIs(token, L"ext:", &value)) {
                    size_t s = 0;
                    while (s <= value.size()) {
                        size_t e = value.find_first_of(L",;", s);
                        if (e == std::wstring::npos) {
                            e = value.size();
                        }
                        std::wstring x = value.substr(s, e - s);
                        while (!x.empty() && (x.front() == L'*' || x.front() == L'.')) {
                            x.erase(0, 1);
                        }
                        if (!x.empty()) {
                            impl_->exts.push_back(LowerCopy(x));
                        }
                        s = e + 1;
                    }
                    if (impl_->exts.empty()) {
                        error_ = T(S::ErrExtEmpty);
                        empty_ = false;  // invalid query: matches nothing
                        return;
                    }
                } else if (KeyIs(token, L"taille:", &value) || KeyIs(token, L"size:", &value)) {
                    if (!ParseSizeFilter(value, &impl_->minSize, &impl_->maxSize)) {
                        error_ = Fmt(S::ErrSizeFmt, value.c_str());
                        empty_ = false;  // invalid query: matches nothing
                        return;
                    }
                    impl_->hasSize = true;
                } else if (KeyIs(token, L"date:", &value)) {
                    FILETIME now{};
                    GetSystemTimeAsFileTime(&now);
                    if (!ParseDateFilter(value, now, &impl_->minDate, &impl_->maxDate)) {
                        error_ = Fmt(S::ErrDateFmt, value.c_str());
                        empty_ = false;  // invalid query: matches nothing
                        return;
                    }
                    impl_->hasDate = true;
                } else {
                    rest += token;
                    i = end;
                    continue;
                }
                i = end;
                while (i < q.size() && q[i] == L' ') {
                    ++i;  // the option and the spaces that follow it
                }
                continue;
            }
            rest += q[i];
            ++i;
        }
        while (!rest.empty() && rest.back() == L' ') {
            rest.pop_back();
        }
        q = rest;
    }
    const bool hasOptions = !impl_->exts.empty() || impl_->hasSize || impl_->hasDate;
    // Type prefix: "file:" / "fichier:" = files only, "dir:" / "dossier:" = folders
    // only (case-insensitive, spaces allowed after the colon).
    const size_t lead = q.find_first_not_of(L' ');
    if (lead != std::wstring::npos) {
        struct Prefix {
            const wchar_t* text;
            Kind kind;
        };
        static const Prefix prefixes[] = {{L"file:", Kind::Files},
                                          {L"fichier:", Kind::Files},
                                          {L"dir:", Kind::Dirs},
                                          {L"dossier:", Kind::Dirs}};
        for (const auto& p : prefixes) {
            const size_t len = wcslen(p.text);
            if (q.size() - lead >= len && _wcsnicmp(q.c_str() + lead, p.text, len) == 0) {
                kind_ = p.kind;
                q = q.substr(lead + len);
                const size_t b = q.find_first_not_of(L' ');
                q = b == std::wstring::npos ? std::wstring() : q.substr(b);
                break;
            }
        }
    }
    empty_ = q.empty();
    if (empty_) {
        empty_ = kind_ == Kind::Any && !hasOptions;  // "dir:" alone = all folders
        impl_->noPattern = true;
        return;
    }
    if (regex) {
        try {
            impl_->re = std::wregex(q, std::regex_constants::ECMAScript | std::regex_constants::icase |
                                           std::regex_constants::optimize);
        } catch (const std::regex_error& e) {
            const std::string what = e.what();
            error_ = Fmt(S::ErrRegexFmt, std::wstring(what.begin(), what.end()).c_str());
        }
        return;
    }
    size_t start = 0;
    while (start <= q.size()) {
        size_t end = q.find(L';', start);
        if (end == std::wstring::npos) {
            end = q.size();
        }
        std::wstring part = q.substr(start, end - start);
        const size_t b = part.find_first_not_of(L' ');
        const size_t e = part.find_last_not_of(L' ');
        part = (b == std::wstring::npos) ? std::wstring() : part.substr(b, e - b + 1);
        if (!part.empty()) {
            if (part.find_first_of(L"*?") == std::wstring::npos) {
                part = L"*" + part + L"*";
            }
            impl_->patterns.push_back(std::move(part));
        }
        start = end + 1;
    }
    impl_->noPattern = impl_->patterns.empty();  // "file: ;": separators only
    empty_ = impl_->noPattern && kind_ == Kind::Any && !hasOptions;
}

NameMatcher::~NameMatcher() = default;

bool NameMatcher::Match(const wchar_t* name, bool isDir, std::uint64_t size, const FILETIME* modified) const {
    if (empty_) {
        return true;
    }
    if (!error_.empty()) {
        return false;
    }
    if ((kind_ == Kind::Files && isDir) || (kind_ == Kind::Dirs && !isDir)) {
        return false;
    }
    if (impl_->hasDate) {
        const std::uint64_t date = modified ? FileTimeValue(*modified) : 0;
        if (date == 0 || date < impl_->minDate || date >= impl_->maxDate) {
            return false;
        }
    }
    if (!impl_->exts.empty() || impl_->hasSize) {
        if (isDir) {
            return false;  // extension and size: files only
        }
        if (impl_->hasSize && (size < impl_->minSize || size > impl_->maxSize)) {
            return false;
        }
        if (!impl_->exts.empty()) {
            const wchar_t* dot = PathFindExtensionW(name);
            if (!dot || dot[0] != L'.' || dot[1] == 0) {
                return false;
            }
            const std::wstring ext = LowerCopy(dot + 1);
            if (std::find(impl_->exts.begin(), impl_->exts.end(), ext) == impl_->exts.end()) {
                return false;
            }
        }
    }
    if (impl_->noPattern) {
        return true;
    }
    if (impl_->regex) {
        try {
            return std::regex_search(name, impl_->re);
        } catch (const std::regex_error&) {
            return false;  // excessive complexity (pathological pattern)
        }
    }
    for (const auto& p : impl_->patterns) {
        if (PathMatchSpecW(name, p.c_str())) {
            return true;
        }
    }
    return false;
}

std::vector<FileItem> EnumerateDirectory(const std::wstring& path, bool showHidden, DWORD* error) {
    std::vector<FileItem> items;
    if (error) {
        *error = ERROR_SUCCESS;
    }
    const std::wstring spec = JoinPath(path, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(spec.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) {
            const DWORD e = GetLastError();
            *error = (e == ERROR_FILE_NOT_FOUND) ? ERROR_SUCCESS : e;
        }
        return items;
    }
    items.reserve(256);
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        const bool hidden = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
        if (hidden && !showHidden) {
            continue;
        }
        FileItem item;
        item.name = fd.cFileName;
        item.path = JoinPath(path, fd.cFileName);
        item.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        item.attributes = fd.dwFileAttributes;
        item.size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        item.modified = fd.ftLastWriteTime;
        item.created = fd.ftCreationTime;
        item.location = path;
        items.push_back(std::move(item));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return items;
}

namespace {

// Several folders at once only help where the disk has no head to move: 4 threads on a local drive
// known to have no seek penalty, 1 anywhere else.
int SearchThreads(const std::wstring& root) {
    if (root.size() < 3 || root[1] != L':' || GetDriveTypeW(root.substr(0, 3).c_str()) != DRIVE_FIXED) {
        return 1;
    }
    const std::wstring device = L"\\\\.\\" + root.substr(0, 2);
    HANDLE h = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return 1;
    }
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    query.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR answer{};
    DWORD bytes = 0;
    const bool known = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &answer, sizeof(answer),
                                       &bytes, nullptr) &&
                       bytes >= sizeof(answer);
    CloseHandle(h);
    const int cores = static_cast<int>(std::thread::hardware_concurrency());
    return known && !answer.IncursSeekPenalty ? std::clamp(cores, 1, 4) : 1;
}

struct TreeSearch {
    const NameMatcher& matcher;
    const bool showHidden;
    const std::atomic<bool>& cancel;
    const size_t maxResults;
    const std::function<void(std::vector<FileItem>&&)>& emit;
    SearchStats* stats;

    std::mutex lock;  // everything below, stats and emit
    std::condition_variable wake;
    std::vector<std::wstring> pending;  // folders to read
    int busy = 0;                       // threads reading a folder
    bool stop = false;
    std::vector<FileItem> batch;
    ULONGLONG lastEmit = GetTickCount64();

    void ReadFolder(const std::wstring& dir, std::vector<FileItem>* found, std::vector<std::wstring>* subdirs) const {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(JoinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            return;
        }
        do {
            if (cancel.load(std::memory_order_relaxed)) {
                break;
            }
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            if (!showHidden && (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
                continue;
            }
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const std::uint64_t size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            if (found->size() < maxResults && matcher.Match(fd.cFileName, isDir, size, &fd.ftLastWriteTime)) {
                FileItem item;
                item.name = fd.cFileName;
                item.path = JoinPath(dir, fd.cFileName);
                item.isDir = isDir;
                item.attributes = fd.dwFileAttributes;
                item.size = size;
                item.modified = fd.ftLastWriteTime;
                item.created = fd.ftCreationTime;
                item.location = dir;
                item.sortKey = NameSortKey(item.name);
                FillShellInfo(item);
                found->push_back(std::move(item));
            }
            if (isDir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                subdirs->push_back(JoinPath(dir, fd.cFileName));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    void Work() {
        std::unique_lock guard(lock);
        for (;;) {
            wake.wait(guard, [this] { return stop || !pending.empty() || busy == 0; });
            if (stop || pending.empty() || cancel.load(std::memory_order_relaxed)) {
                stop = true;  // nothing left to read, limit reached or cancelled
                wake.notify_all();
                return;
            }
            const std::wstring dir = std::move(pending.back());
            pending.pop_back();
            ++stats->scannedDirs;
            ++busy;
            guard.unlock();
            std::vector<FileItem> found;
            std::vector<std::wstring> subdirs;
            ReadFolder(dir, &found, &subdirs);
            guard.lock();
            --busy;
            if (!stop) {
                for (auto& item : found) {
                    batch.push_back(std::move(item));
                    if (++stats->found >= maxResults) {
                        stats->truncated = true;
                        stop = true;
                        break;
                    }
                }
                for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it) {
                    pending.push_back(std::move(*it));
                }
                // Also emits empty batches: they are used to show progress.
                if (batch.size() >= 256 || GetTickCount64() - lastEmit > 150) {
                    emit(std::move(batch));
                    batch.clear();
                    lastEmit = GetTickCount64();
                }
            }
            wake.notify_all();
        }
    }
};

}  // namespace

void SearchTree(const std::wstring& root, const NameMatcher& matcher, bool showHidden, const std::atomic<bool>& cancel,
                size_t maxResults, const std::function<void(std::vector<FileItem>&&)>& emit, SearchStats* stats,
                int threads) {
    TreeSearch search{matcher, showHidden, cancel, maxResults, emit, stats};
    search.pending.push_back(root);
    std::vector<std::thread> helpers;
    for (int i = threads > 0 ? threads : SearchThreads(root); i > 1; --i) {
        try {
            helpers.emplace_back([&search] {
                const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                search.Work();
                if (SUCCEEDED(co)) {
                    CoUninitialize();
                }
            });
        } catch (const std::system_error&) {
            break;  // fewer threads
        }
    }
    search.Work();
    for (auto& t : helpers) {
        t.join();
    }
    if (!search.batch.empty()) {
        emit(std::move(search.batch));
    }
}

HGLOBAL CreateHDrop(const std::vector<std::wstring>& paths) {
    size_t chars = 1;
    for (const auto& p : paths) {
        chars += p.size() + 1;
    }
    const SIZE_T bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GHND, bytes);
    if (!hg) {
        return nullptr;
    }
    auto* df = static_cast<DROPFILES*>(GlobalLock(hg));
    if (!df) {
        GlobalFree(hg);
        return nullptr;
    }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* dest = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES));
    for (const auto& p : paths) {
        memcpy(dest, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        dest += p.size() + 1;
    }
    *dest = 0;
    GlobalUnlock(hg);
    return hg;
}

std::vector<std::wstring> PathsFromHDrop(HDROP drop) {
    std::vector<std::wstring> src;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    src.reserve(std::min<UINT>(count, 100000));
    for (UINT i = 0; i < count; ++i) {
        const UINT len = DragQueryFileW(drop, i, nullptr, 0);
        if (len == 0) {
            continue;
        }
        std::vector<wchar_t> buf(static_cast<size_t>(len) + 1, L'\0');
        const UINT got = DragQueryFileW(drop, i, buf.data(), len + 1);
        if (got > 0) {
            src.emplace_back(buf.data(), got);
        }
    }
    return src;
}

HRESULT CreateDataObjectForPaths(HWND hwnd, const std::vector<std::wstring>& paths, IDataObject** out) {
    *out = nullptr;
    if (paths.empty()) {
        return E_INVALIDARG;
    }
    const std::wstring parent = ParentPath(paths[0]);
    bool sameParent = !parent.empty();
    for (const auto& p : paths) {
        if (!EqualsPath(ParentPath(p), parent)) {
            sameParent = false;
            break;
        }
    }

    if (sameParent) {
        ComPtr<IShellFolder> folder;
        HRESULT hr = BindToFolder(parent, folder.Put());
        if (FAILED(hr)) {
            return hr;
        }
        std::vector<PIDLIST_RELATIVE> children;
        for (const auto& p : paths) {
            PIDLIST_RELATIVE child = nullptr;
            ULONG eaten = 0;
            std::wstring name = FileNameOf(p);
            if (SUCCEEDED(folder->ParseDisplayName(hwnd, nullptr, name.data(), &eaten, &child, nullptr)) && child) {
                children.push_back(child);
            }
        }
        hr = E_FAIL;
        if (!children.empty()) {
            std::vector<LPCITEMIDLIST> apidl(children.begin(), children.end());
            hr = folder->GetUIObjectOf(hwnd, static_cast<UINT>(apidl.size()), apidl.data(), IID_IDataObject, nullptr,
                                       reinterpret_cast<void**>(out));
        }
        for (auto* c : children) {
            CoTaskMemFree(c);
        }
        return hr;
    }

    // Different folders (search results): absolute IDLists relative to the Desktop.
    std::vector<PIDLIST_ABSOLUTE> abs;
    for (const auto& p : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            abs.push_back(pidl);
        }
    }
    HRESULT hr = E_FAIL;
    if (!abs.empty()) {
        std::vector<PCUITEMID_CHILD> apidl;
        for (auto* a : abs) {
            apidl.push_back(reinterpret_cast<PCUITEMID_CHILD>(a));
        }
        hr = SHCreateDataObject(nullptr, static_cast<UINT>(apidl.size()), apidl.data(), nullptr, IID_IDataObject,
                                reinterpret_cast<void**>(out));
        if (SUCCEEDED(hr) && *out) {
            // Adds CF_HDROP for applications that only accept that format.
            if (HGLOBAL hg = CreateHDrop(paths)) {
                FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                STGMEDIUM med{};
                med.tymed = TYMED_HGLOBAL;
                med.hGlobal = hg;
                if (FAILED((*out)->SetData(&fmt, &med, TRUE))) {
                    GlobalFree(hg);
                }
            }
        }
    }
    for (auto* a : abs) {
        CoTaskMemFree(a);
    }
    return hr;
}

bool IsFromInternetZone(const std::wstring& path) {
    HANDLE h = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    char buf[2048]{};
    DWORD read = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
    CloseHandle(h);
    buf[std::min<DWORD>(read, sizeof(buf) - 1)] = 0;
    const char* z = strstr(buf, "ZoneId=");
    if (!z) {
        return false;
    }
    const int zone = atoi(z + 7);
    return zone >= 3;  // 3 = Internet, 4 = restricted sites
}

namespace {

// Looks for a server in the text of a file whose format does not matter: \\server, //server, \??\UNC\server.
// step: bytes per character (1 = ANSI, 2 = UTF-16, at any position).
bool NamesServer(const std::string& data, size_t step) {
    auto at = [&](size_t i) -> char {  // 0: not a character of this encoding
        return i < data.size() && (step == 1 || (i + 1 < data.size() && data[i + 1] == 0)) ? data[i] : '\0';
    };
    auto slash = [](char c) { return c == '\\' || c == '/'; };
    for (size_t i = 0; i < data.size(); ++i) {
        if (!slash(at(i + step))) {
            continue;
        }
        if (at(i) == '?' && i >= step && at(i - step) == '?') {
            return true;
        }
        if (!slash(at(i))) {
            continue;
        }
        // "https://…" is an ordinary address: Windows does not send the password there.
        std::string before;
        for (size_t n = 6; n > 0; --n) {
            before += i >= n * step ? static_cast<char>(tolower(static_cast<unsigned char>(at(i - n * step)))) : '\0';
        }
        const bool web = at(i) == '/' && at(i + step) == '/' && (before == "https:" || before.substr(1) == "http:");
        if (!web) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool IconMayContactServer(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    const bool url = _wcsicmp(ext, L".url") == 0;
    if (!url && _wcsicmp(ext, L".lnk") != 0 && _wcsicmp(ext, L".appref-ms") != 0 &&
        _wcsicmp(PathFindFileNameW(path.c_str()), L"desktop.ini") != 0) {
        return false;
    }
    if (IsFromInternetZone(path)) {
        return true;
    }
    constexpr size_t kMaxSize = 1 << 20;  // much more than any real shortcut
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return true;
    }
    std::string data(kMaxSize + 1, '\0');
    DWORD size = 0;
    const BOOL read = ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &size, nullptr);
    CloseHandle(h);
    data.resize(size);
    if (!read || size > kMaxSize || NamesServer(data, 1) || NamesServer(data, 2)) {
        return true;
    }
    if (url) {  // [InternetShortcut.W]: same keys, but written in UTF-7, which hides the slashes
        std::string text;
        for (const char c : data) {
            if (c) {
                text += static_cast<char>(tolower(static_cast<unsigned char>(c)));
            }
        }
        return text.find("internetshortcut.w") != std::string::npos;
    }
    return false;
}
