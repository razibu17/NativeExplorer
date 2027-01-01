#include "ExplorerWindow.h"

#include "RenameWindow.h"

#include "ShellOps.h"
#include "Sorting.h"

#include <process.h>
#include <dbt.h>

#include <cwctype>
#include <mutex>
#include <unordered_set>

namespace {

constexpr wchar_t kClassName[] = L"NativeExplorerWnd";

// Every column in display order. The Location column is only shown in search results, the others after Size
// according to the content of the folder and the user's choice.
struct ColumnDef {
    int id;
    S title;
    int width;
    int format;
};
constexpr ColumnDef kColumns[] = {{kColName, S::ColName, 300, LVCFMT_LEFT},
                                  {kColDate, S::ColModified, 150, LVCFMT_LEFT},
                                  {kColType, S::ColType, 150, LVCFMT_LEFT},
                                  {kColSize, S::ColSize, 90, LVCFMT_RIGHT},
                                  {kColDimensions, S::ColDimensions, 110, LVCFMT_RIGHT},
                                  {kColDuration, S::ColDuration, 70, LVCFMT_RIGHT},
                                  {kColCreated, S::ColCreated, 150, LVCFMT_LEFT},
                                  {kColAttributes, S::ColAttributes, 80, LVCFMT_LEFT},
                                  {kColLocation, S::ColFolder, 320, LVCFMT_LEFT}};

constexpr UINT_PTR kTimerSelection = 1;
constexpr UINT_PTR kTimerSearch = 2;
constexpr UINT_PTR kTimerTreeNav = 4;
constexpr UINT_PTR kTimerThumbRedraw = 5;
constexpr UINT_PTR kTimerDriveNav = 6;
constexpr UINT_PTR kTimerFlash = 7;
constexpr UINT_PTR kTimerDevice = 8;
constexpr UINT_PTR kTimerPrepareMenu = 10;  // 9: kTimerMenu
constexpr UINT_PTR kTimerWatches = 11;
constexpr UINT_PTR kTimerTreeRefresh = 12;
constexpr size_t kMaxTreeWatches = 64;  // expanded tree folders followed for changes

constexpr int kTextSizes[] = {90, 100, 115, 130, 150, 175};  // same order as IDM_TEXT_90…175
constexpr ULONGLONG kTypingPause = 1000;  // ms: later, the next letter starts another name
constexpr int kThumbLarge = 192;       // "Large icons"
constexpr int kThumbExtraLarge = 256;  // "Extra large icons"
constexpr int kThumbMedium = 96;       // "Medium icons"
constexpr int kThumbSmall = 32;   // "Small icons"
constexpr size_t kMaxThumbBytes = 256u << 20;  // images kept per pane

constexpr size_t kMaxUndo = 20;
constexpr size_t kMaxClosedTabs = 20;
constexpr size_t kMaxFileIcons = 20000;

constexpr size_t kMaxSearchResults = 50000;

struct TreeNode {
    std::uint64_t id = 0;
    std::wstring path;
    int kind = kTreeFolder;
    bool populated = false;
    bool loading = false;     // subfolders being enumerated (thread)
    bool refreshing = false;  // subfolders read again, to be merged with those shown
};

// Favorites shown in the tree (labels follow the GUI language).
struct Favorite {
    const KNOWNFOLDERID* id;
    S name;
};
const Favorite kFavorites[] = {{&FOLDERID_Profile, S::FavHome},           {&FOLDERID_Desktop, S::FavDesktop},
                               {&FOLDERID_Downloads, S::FavDownloads},     {&FOLDERID_Documents, S::FavDocuments},
                               {&FOLDERID_Pictures, S::FavPictures},       {&FOLDERID_Music, S::FavMusic},
                               {&FOLDERID_Videos, S::FavVideos}};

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

// --- Background work -------------------------------------------------------------------------

struct EnumJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::wstring path;
    bool showHidden = false;
    std::wstring archive;  // path is inside this archive
    std::wstring password;
    std::shared_ptr<ArcProgress> listing;
    ~EnumJob() { ClearSecret(password); }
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
    bool passwordTried = false;
    std::wstring note;
};

// Errors of archives travel with the Windows errors (bit 29 = defined by the application).
constexpr DWORD kArcErrorBase = 0x20000100;
constexpr DWORD ArcErrorCode(ArcStatus s) {
    return kArcErrorBase + static_cast<DWORD>(s);
}

void EnumArchive(const EnumJob& job, EnumResult* r) {
    ArcError e;
    r->passwordTried = !job.password.empty();
    const auto list = ListArchive(DetectTools().sevenZipDll, job.archive, job.password, *job.listing, &e);
    r->note = ArchiveTypeText(list ? list->type : e.type);
    if (!list) {
        r->error = e.status == ArcStatus::Failed ? e.code : ArcErrorCode(e.status);
        return;
    }
    const std::wstring inner = job.path.size() > job.archive.size() ? job.path.substr(job.archive.size() + 1) : L"";
    if (!ArchiveFolder(*list, inner, job.path, job.showHidden, &r->items)) {
        r->error = ERROR_PATH_NOT_FOUND;
    }
    if (list->truncated || list->skipped) {
        r->note += (r->note.empty() ? L"" : L"   —   ") + (list->truncated ? Fmt(S::ArcListCutFmt, list->entries.size())
                                                                          : Fmt(S::ArcSkippedFmt, list->skipped));
    }
}

struct MediaJob {
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::vector<std::pair<std::wstring, std::wstring>> files;  // path, key
    std::shared_ptr<std::atomic<bool>> cancel;
};

struct MediaResult {
    std::uint64_t tabId = 0;
    std::uint64_t gen = 0;
    std::vector<std::pair<std::wstring, MediaInfo>> values;
    bool last = false;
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

std::wstring Lower(std::wstring s);

// Completes a listing on its thread: sort keys, free space, types and icons. The list is sent with
// send(); if describing the types takes long, it is sent first without the missing ones, then again.
void FinishListing(std::unique_ptr<EnumResult> result, bool onDisk,
                   const std::function<void(std::unique_ptr<EnumResult>)>& send) {
    FillSortKeys(result->items);  // here rather than on the UI thread
    ULARGE_INTEGER freeToCaller{}, total{};
    if (result->error == ERROR_SUCCESS && onDisk &&
        GetDiskFreeSpaceExW(result->path.c_str(), &freeToCaller, &total, nullptr)) {
        result->hasSpace = true;
        result->freeBytes = freeToCaller.QuadPart;
        result->diskBytes = total.QuadPart;
    }
    // The first time an extension is met, Windows can take several milliseconds to describe it. If there are
    // many, or if that lasts, the list is shown without the missing types, then sent again.
    std::vector<size_t> missing;
    std::unordered_set<std::wstring> extensions;
    for (size_t i = 0; i < result->items.size(); ++i) {
        if (!FillShellInfo(result->items[i], onDisk, true)) {
            missing.push_back(i);
            extensions.insert(Lower(PathFindExtensionW(result->items[i].name.c_str())));
        }
    }
    bool partialSent = !onDisk;
    const ULONGLONG start = GetTickCount64();
    for (const size_t i : missing) {
        if (!partialSent && (extensions.size() > 10 || GetTickCount64() - start > 20)) {
            send(std::make_unique<EnumResult>(*result));
            partialSent = true;
        }
        FillShellInfo(result->items[i], onDisk);
    }
    send(std::move(result));
}

unsigned __stdcall EnumThread(void* p) {
    std::unique_ptr<EnumJob> job(static_cast<EnumJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto result = std::make_unique<EnumResult>();
    result->tabId = job->tabId;
    result->gen = job->gen;
    result->path = job->path;
    if (job->archive.empty()) {
        result->items = EnumerateDirectory(job->path, job->showHidden, &result->error);
    } else {
        EnumArchive(*job, result.get());
    }
    const HWND hwnd = job->hwnd;
    FinishListing(std::move(result), job->archive.empty(), [hwnd](std::unique_ptr<EnumResult> r) {
        if (PostMessageW(hwnd, WM_ENUM_DONE, 0, reinterpret_cast<LPARAM>(r.get()))) {
            r.release();
        }
    });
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

unsigned __stdcall MediaThread(void* p) {
    std::unique_ptr<MediaJob> job(static_cast<MediaJob*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto r = std::make_unique<MediaResult>();
    ULONGLONG sent = GetTickCount64();
    for (size_t i = 0; i < job->files.size() && !job->cancel->load(); ++i) {
        r->values.emplace_back(job->files[i].second, ReadMediaInfo(job->files[i].first));
        r->last = i + 1 == job->files.size();
        if (r->last || GetTickCount64() - sent > 250) {
            r->tabId = job->tabId;
            r->gen = job->gen;
            if (PostMessageW(job->hwnd, WM_MEDIA_INFO, 0, reinterpret_cast<LPARAM>(r.get()))) {
                r.release();
            }
            r = std::make_unique<MediaResult>();
            sent = GetTickCount64();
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

// --- Utilities ---------------------------------------------------------------------------------

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

void ApplyMediaInfo(const std::unordered_map<std::wstring, MediaInfo>& media, std::vector<FileItem>& items) {
    if (media.empty()) {
        return;
    }
    for (auto& it : items) {
        if (it.isDir || !HasMediaInfo(it.name)) {
            continue;
        }
        const auto found = media.find(MediaKey(it));
        if (found != media.end()) {
            it.width = found->second.width;
            it.height = found->second.height;
            it.durationMs = found->second.durationMs;
        }
    }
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
    if (error >= kArcErrorBase && error < kArcErrorBase + 0x10) {
        return ArcError{static_cast<ArcStatus>(error - kArcErrorBase), 0, {}}.Text();
    }
    return Fmt(S::CannotOpenFolderFmt, SystemErrorText(error).c_str());
}

// Target folder of a .lnk shortcut (to open it in the application rather than in Explorer).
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

// --- Registry ----------------------------------------------------------------------------------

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

bool IsDirectory(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

// Errors that mean "this folder is no longer there". Access denied or an unreachable server are not among them.
bool IsGoneError(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_NOT_READY:
    case ERROR_DIRECTORY:  // replaced by a file
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_NO_SUCH_DEVICE:
    case ERROR_NO_MEDIA_IN_DRIVE:
    case ERROR_UNRECOGNIZED_VOLUME:
        return true;
    default:
        return false;
    }
}

// --- Background path resolution ----------------------------------------------------------------
// Every check of a path (existence, environment variables, .lnk shortcut) happens
// here: on an unreachable network share it can take tens of seconds.

enum class NavOutcome { Folder, OpenFile, NotFound };

}  // namespace

// Where a navigation job sends its answer (WM_NAV_RESOLVED) and the listing that may follow
// (WM_ENUM_DONE). A job started before its tab exists (a folder of the start, listed while the
// window is being made) keeps them until a tab takes it over (ClaimRoute), or drops them.
struct NavRoute {
    std::mutex lock;
    bool claimed = false;
    bool dropped = false;
    HWND hwnd = nullptr;
    std::uint64_t tabId = 0;
    std::uint64_t navGen = 0;
    std::uint64_t enumGen = 0;
    std::vector<std::pair<UINT, void*>> held;  // results kept until the route is claimed
    ~NavRoute();
};

namespace {

struct NavJob {
    std::shared_ptr<NavRoute> route;  // where the results go
    bool showHidden = false;          // for the listing that may follow the answer
    std::vector<std::wstring> candidates;  // one path, or the history entries to try in order
    bool history = false;
    NavFileMode fileMode = NavFileMode::Open;
    bool newTab = false;  // the tab shows nothing yet
    bool gone = false;    // candidates: the parents of a folder that has disappeared, nearest first
};

struct NavResult {
    std::uint64_t tabId = 0;
    std::uint64_t navGen = 0;
    NavOutcome outcome = NavOutcome::NotFound;
    std::wstring path;    // folder (normalized) or file to open
    std::wstring archive; // path is inside this archive file
    std::wstring select;  // item to select (file passed in Select mode)
    size_t candidate = 0; // index of the chosen candidate
    DWORD error = 0;
    bool listing = false;     // the same job lists the folder: its list follows, with enumGen
    bool showHidden = false;  // ... and these settings
    std::uint64_t enumGen = 0;
};

void FreeRouted(UINT message, void* result) {
    if (message == WM_NAV_RESOLVED) {
        delete static_cast<NavResult*>(result);
    } else {
        delete static_cast<EnumResult*>(result);
    }
}

// Gives the result the ids of the tab that took the route over, and posts it. Lock held.
void PostRouted(const NavRoute& route, UINT message, void* result) {
    if (message == WM_NAV_RESOLVED) {
        auto* r = static_cast<NavResult*>(result);
        r->tabId = route.tabId;
        r->navGen = route.navGen;
        r->enumGen = route.enumGen;
    } else {
        auto* r = static_cast<EnumResult*>(result);
        r->tabId = route.tabId;
        r->gen = route.enumGen;
    }
    if (!PostMessageW(route.hwnd, message, 0, reinterpret_cast<LPARAM>(result))) {
        FreeRouted(message, result);
    }
}

template <typename Result>
void SendRouted(NavRoute& route, UINT message, std::unique_ptr<Result> result) {
    std::lock_guard<std::mutex> guard(route.lock);
    if (route.dropped) {
        return;
    }
    if (route.claimed) {
        PostRouted(route, message, result.release());
    } else {
        route.held.emplace_back(message, result.release());
    }
}

// Lists on this thread only folders on this PC's fixed disks: on a share or a removable drive,
// the answer must not wait for the listing.
bool ListsWithAnswer(const std::wstring& path) {
    if (path.size() < 3 || path[1] != L':') {
        return false;
    }
    const wchar_t root[] = {path[0], L':', L'\\', L'\0'};
    const UINT type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_RAMDISK;
}

// Location in an archive (C:\\dir\\a.zip or C:\\dir\\a.zip\\sub). False: to be handled as an ordinary path.
bool ResolveArchive(const std::wstring& full, bool newTab, NavResult* r) {
    std::wstring archive;
    std::wstring inner;
    const std::wstring path = StripTrailingSlash(NormalizePath(full));
    if (!SplitArchivePath(path, &archive, &inner)) {
        return false;
    }
    if (!NeedsSevenZip(archive) || !DetectTools().sevenZipDll.empty()) {
        r->outcome = NavOutcome::Folder;
        r->path = path;
        r->archive = archive;
        return true;
    }
    if (inner.empty() && !newTab) {
        return false;  // opened with its usual application
    }
    // Also a tab restored at startup: it must not start another program.
    r->outcome = NavOutcome::NotFound;
    r->path = path;
    r->error = ArcErrorCode(ArcStatus::NoEngine);
    return true;
}

void ResolveOne(const std::wstring& raw, NavFileMode fileMode, bool newTab, NavResult* r) {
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
    if ((attr == INVALID_FILE_ATTRIBUTES || (!(attr & FILE_ATTRIBUTE_DIRECTORY) && fileMode == NavFileMode::Open)) &&
        ResolveArchive(full, newTab, r)) {
        return;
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
    const std::wstring target = ShortcutFolderTarget(full);  // also checks that the target is a folder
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
    if (job->history) {
        // Back / Forward: first folder in the history that still exists.
        for (size_t i = 0; i < job->candidates.size(); ++i) {
            if (IsDirectory(job->candidates[i])) {
                r->outcome = NavOutcome::Folder;
                r->path = job->candidates[i];
                r->candidate = i;
                break;
            }
            if (ResolveArchive(job->candidates[i], true, r.get()) && r->outcome == NavOutcome::Folder) {
                r->candidate = i;
                break;
            }
        }
    } else if (job->gone) {
        for (const auto& c : job->candidates) {
            if (IsDirectory(c)) {
                r->outcome = NavOutcome::Folder;
                r->path = c;
                break;
            }
            if (ResolveArchive(c, true, r.get()) && r->outcome == NavOutcome::Folder) {
                break;
            }
            r->outcome = NavOutcome::NotFound;
        }
        // The whole drive is gone: home folder. A network location may come back, so nothing changes there.
        const std::wstring last = job->candidates.empty() ? std::wstring() : job->candidates.back();
        const bool local = last.size() >= 2 && last[1] == L':' && GetDriveTypeW(last.c_str()) != DRIVE_REMOTE;
        const std::wstring home = KnownFolder(FOLDERID_Profile);
        if (r->outcome == NavOutcome::NotFound && local && IsDirectory(home)) {
            r->outcome = NavOutcome::Folder;
            r->path = home;
        }
    } else if (!job->candidates.empty()) {
        ResolveOne(job->candidates[0], job->fileMode, job->newTab, r.get());
    }
    // A folder on a local disk is listed right away by this thread: its list follows the answer
    // without waiting for the UI thread to start another job.
    r->listing = r->outcome == NavOutcome::Folder && r->archive.empty() && ListsWithAnswer(r->path);
    r->showHidden = job->showHidden;
    const bool listing = r->listing;
    const std::wstring path = r->path;
    SendRouted(*job->route, WM_NAV_RESOLVED, std::move(r));
    if (listing) {
        auto list = std::make_unique<EnumResult>();
        list->path = path;
        list->items = EnumerateDirectory(path, job->showHidden, &list->error);
        NavRoute& route = *job->route;
        FinishListing(std::move(list), true,
                      [&route](std::unique_ptr<EnumResult> e) { SendRouted(route, WM_ENUM_DONE, std::move(e)); });
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    return 0;
}

// --- Background tree subfolders ----------------------------------------------------------------

struct TreeJob {
    HWND hwnd = nullptr;
    UINT message = WM_TREE_CHILDREN;
    std::uint64_t nodeId = 0;
    std::wstring path;
    bool showHidden = false;
};

struct TreeResult {
    std::uint64_t nodeId = 0;
    std::wstring path;
    std::vector<std::pair<std::wstring, std::wstring>> dirs;  // name, path (sorted)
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
    if (PostMessageW(job->hwnd, job->message, 0, reinterpret_cast<LPARAM>(r.get()))) {
        r.release();
    }
    return 0;
}

}  // namespace

NavRoute::~NavRoute() {
    for (const auto& [message, result] : held) {
        FreeRouted(message, result);
    }
}

// The tab that takes the route over gets the results kept so far, then the next ones.
void ClaimRoute(NavRoute& route, HWND hwnd, std::uint64_t tabId, std::uint64_t navGen, std::uint64_t enumGen) {
    std::lock_guard<std::mutex> guard(route.lock);
    route.hwnd = hwnd;
    route.tabId = tabId;
    route.navGen = navGen;
    route.enumGen = enumGen;
    route.claimed = true;
    for (const auto& [message, result] : route.held) {
        PostRouted(route, message, result);
    }
    route.held.clear();
}

// Nobody took the route: what it kept and what comes later is thrown away.
void DropRoute(NavRoute& route) {
    std::lock_guard<std::mutex> guard(route.lock);
    route.dropped = true;
    for (const auto& [message, result] : route.held) {
        FreeRouted(message, result);
    }
    route.held.clear();
}

std::vector<std::wstring> RegReadMulti(HKEY key, const wchar_t* name, size_t maxCount) {
    std::vector<std::wstring> out;
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0 ||
        size > 1024 * 1024) {
        return out;
    }
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS) {
        return out;
    }
    for (const wchar_t* p = buf.data(); *p && out.size() < maxCount; p += wcslen(p) + 1) {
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

// =================================================================================================
// Creation
// =================================================================================================

bool ExplorerWindow::RegisterClassOnce(HINSTANCE instance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ExplorerWindow::WndProc;
    wc.hInstance = instance;
    wc.hIcon = LoadAppIcon(instance, false);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;  // background painted by the window (theme)
    wc.lpszMenuName = nullptr;  // loaded in Create, in the GUI language
    wc.lpszClassName = kClassName;
    wc.hIconSm = LoadAppIcon(instance, true);
    return RegisterClassExW(&wc) != 0;
}

bool ExplorerWindow::Create(HINSTANCE instance, int show, const std::wstring& startPath) {
    instance_ = instance;
    startPath_ = startPath;
    LoadSettings();
    StartAheadNavs();  // the folders of the start are read while the window is being made
    const Lang lang = ResolveLang(langSetting_);
    SetLanguage(lang);  // before WM_CREATE: the controls are created with their texts
    HMENU menu = LoadMenuW(instance, MAKEINTRESOURCEW(lang == Lang::Fr ? IDR_MAINMENU_FR : IDR_MAINMENU));
    hwnd_ = CreateWindowExW(0, kClassName, L"Native Explorer", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                            CW_USEDEFAULT, 1280, 800, nullptr, menu, instance, this);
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
    UpdateIcons();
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
    btnText_ = makeButton(IDC_BTN_TEXT, L"\uE8D2", L"Aa");
    btnDual_ = makeButton(IDC_BTN_DUAL, L"", L"◫");
    btnPreview_ = makeButton(IDC_BTN_PREVIEW, L"", L"▤");
    btnTree_ = makeButton(IDC_BTN_TREE, L"", L"☰");
    chkRecursive_ = CreateWindowExW(0, L"BUTTON", T(S::BtnSubfolders), WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | BS_PUSHLIKE,
                                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_CHK_RECURSIVE), instance_, nullptr);
    Button_SetCheck(chkRecursive_, recursive_ ? BST_CHECKED : BST_UNCHECKED);
    chkRegex_ = CreateWindowExW(0, L"BUTTON", L".*", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | BS_PUSHLIKE, 0, 0, 0, 0,
                                hwnd_, reinterpret_cast<HMENU>(IDC_CHK_REGEX), instance_, nullptr);
    Button_SetCheck(chkRegex_, regex_ ? BST_CHECKED : BST_UNCHECKED);

    address_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 0, 0, hwnd_,
                               reinterpret_cast<HMENU>(IDC_ADDRESS), instance_, nullptr);
    crumbs_.Create(hwnd_, instance_, IDC_CRUMBS);
    LoadRecentFolders();
    search_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0,
                              0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH), instance_, nullptr);
    UpdateSearchCue();
    SendMessageW(search_, EM_LIMITTEXT, 200, 0);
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
    treeDropTarget_ = CreateFileDropTarget(this, kTreeDropPane);
    RegisterDragDrop(tree_, treeDropTarget_);

    // Toolbar tooltips.
    tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, instance_,
                               nullptr);
    for (const auto& [h, text] : ToolTips()) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(h);
        ti.lpszText = const_cast<LPWSTR>(T(text));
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
                             WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                                 LVS_SHOWSELALWAYS |
                                 LVS_EDITLABELS | LVS_SHAREIMAGELISTS,
                             0, 0, 0, 0, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(index == 0 ? IDC_LIST : IDC_LIST_RIGHT)),
                             instance_, nullptr);
    InitList(p.list);
    SetWindowSubclass(p.list, ListSubclassProc, static_cast<UINT_PTR>(index) + 1, reinterpret_cast<DWORD_PTR>(this));
    p.dropTarget = CreateFileDropTarget(this, index);
    RegisterDragDrop(p.list, p.dropTarget);
    p.photos.Create(hwnd_, instance_, index == 0 ? IDC_PHOTOS : IDC_PHOTOS_RIGHT, index, p.list, this, &thumbs_);
    RegisterDragDrop(p.photos.Hwnd(), p.dropTarget);
}

void ExplorerWindow::ApplyFonts() {
    HFONT oldFont = font_;
    HFONT oldIcon = iconFont_;
    const UINT dpi = GetDpiForWindow(hwnd_);
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
        ncm.lfMessageFont.lfHeight = MulDiv(ncm.lfMessageFont.lfHeight, textSize_, 100);
        font_ = CreateFontIndirectW(&ncm.lfMessageFont);
    } else {
        LOGFONTW lf{};
        lf.lfHeight = -TextScale(12);
        wcscpy_s(lf.lfFaceName, L"Segoe UI");
        font_ = CreateFontIndirectW(&lf);
    }
    LOGFONTW lf{};
    lf.lfHeight = -std::max(Scale(iconFontOk_ ? 14 : 16), TextScale(iconFontOk_ ? 14 : 16));
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lf.lfFaceName, !iconFontOk_                      ? L"Segoe UI Symbol"
                            : FontExists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons"
                                                                : L"Segoe MDL2 Assets");
    iconFont_ = CreateFontIndirectW(&lf);
    textH_ = FontLineHeight(hwnd_, font_);

    // Reapply the font to all children BEFORE deleting the old one
    // (previously, the old font was destroyed while the controls were still using it).
    const HWND withText[] = {address_,       search_,         tree_,     panes_[0].list,  panes_[1].list,
                             chkRecursive_,  chkRegex_,       tooltip_,  panes_[0].drives, panes_[1].drives};
    for (HWND h : withText) {
        if (h) {
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        }
    }
    for (auto& p : panes_) {
        p.tabs.SetFont(font_);
        p.photos.SetFont(font_, textH_);
    }
    preview_.SetFont(font_, iconFontOk_ ? iconFont_ : nullptr);
    quickView_.SetFont(font_, iconFontOk_ ? iconFont_ : nullptr);
    crumbs_.SetIconFont(iconFontOk_ ? iconFont_ : nullptr);
    crumbs_.SetFont(font_);
    if (oldFont) {
        DeleteObject(oldFont);
    }
    if (oldIcon) {
        DeleteObject(oldIcon);
    }
}

void ExplorerWindow::ReapplyFonts() {
    ApplyFonts();
    for (int i = 0; i < 2; ++i) {
        SendMessageW(panes_[i].drives, CB_SETITEMHEIGHT, 0, std::max(Scale(28), textH_ + Scale(12)));
        SendMessageW(panes_[i].drives, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(std::max(Scale(340), TextScale(340))), 0);
        panes_[i].appliedView = -1;  // recreates the thumbnail lists at the new size
        ApplyView(i);
    }
    Layout();
}

void ExplorerWindow::SetTextSize(int percent) {
    if (percent == textSize_) {
        return;
    }
    const int old = textSize_;
    textSize_ = percent;
    for (auto& p : panes_) {  // the columns keep showing the same amount of text
        const int count = Header_GetItemCount(ListView_GetHeader(p.list));
        for (int c = 0; c < count; ++c) {
            ListView_SetColumnWidth(p.list, c, MulDiv(ListView_GetColumnWidth(p.list, c), percent, old));
        }
        for (auto& width : p.widths) {
            width.second = MulDiv(width.second, percent, old);
        }
    }
    ReapplyFonts();
    UpdateMenuChecks();
}

// Big and small icons at the size of the current screen: the window class has those of the main screen.
void ExplorerWindow::UpdateIcons() {
    const UINT dpi = GetDpiForWindow(hwnd_);
    for (const bool smallIcon : {false, true}) {
        HICON& kept = smallIcon ? smallIcon_ : bigIcon_;
        HICON icon = LoadAppIcon(instance_, smallIcon, dpi);
        SendMessageW(hwnd_, WM_SETICON, smallIcon ? ICON_SMALL : ICON_BIG, reinterpret_cast<LPARAM>(icon));
        if (kept) {
            DestroyIcon(kept);
        }
        kept = icon;
    }
}

// Text of a command in the menu bar, in the GUI language.
std::wstring ExplorerWindow::MenuBarText(UINT command) const {
    wchar_t text[128]{};
    GetMenuStringW(GetMenu(hwnd_), command, text, static_cast<int>(std::size(text)), MF_BYCOMMAND);
    return text;
}

int ExplorerWindow::TextWidth(const wchar_t* text) const {
    HDC hdc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(hdc, font_);
    SIZE size{};
    GetTextExtentPoint32W(hdc, text, static_cast<int>(wcslen(text)), &size);
    SelectObject(hdc, old);
    ReleaseDC(hwnd_, hdc);
    return size.cx;
}

// =================================================================================================
// Message loop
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

    switch (msg) {
    case WM_CREATE: {
        pal_ = &theme::Get(false);
        thumbs_.Start(hwnd_);
        icons_.Start(hwnd_);
        CreateChildren();
        // Provisional list (letters only) right away, details in the background.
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

        // Tabs: the command-line path, otherwise those of the last session. The paths
        // are checked in the background: a tab whose folder has disappeared (or an unreachable
        // network share) is removed when the answer arrives, without blocking the window.
        for (int i = 0; i < 2; ++i) {
            const bool fromCommandLine = i == 0 && !startPath_.empty();
            int active = 0;
            const std::vector<std::wstring> paths = StartupPaths(i, &active);
            for (size_t t = 0; t < paths.size(); ++t) {
                auto tab = std::make_unique<Tab>();
                tab->id = nextTabId_++;
                tab->look = defaultLook_;
                panes_[i].tabList.push_back(std::move(tab));
            }
            panes_[i].active = active;
            for (size_t t = 0; t < paths.size(); ++t) {
                NavigateTab(*panes_[i].tabList[t], paths[t], true, {},
                            fromCommandLine ? NavFileMode::Select : NavFileMode::Open);
            }
            ShowTab(i);
        }
        DropAheadNavs();  // folders of the start that no tab asked for after all
        activePane_ = 0;
        panes_[0].tabs.SetPaneActive(true);
        if (previewVisible_) {
            ShowWindow(preview_.Hwnd(), SW_SHOW);
        }
        Layout();
        UpdateChrome();
        SyncTreeToPath(ActiveTab().path);
        UpdateWatches();
        SetTimer(hwnd_, kTimerPrepareMenu, 1500, nullptr);  // once the folder is displayed
        return 0;
    }
    case WM_SIZE:
        Layout();
        return 0;
    case WM_NCACTIVATE:
        // The Windows menu belongs to the helper process: the title bar must not blink while it is open.
        if (menuHost_.Busy()) {
            wParam = TRUE;
        }
        break;
    case WM_ACTIVATE:
        // Without this, coming back to the window (Alt+Tab, taskbar) gave the focus to the
        // main window: Del, Ctrl+C, F2… did nothing until the list was clicked.
        if (LOWORD(wParam) == WA_INACTIVE) {
            const HWND f = GetFocus();
            if (f && IsChild(hwnd_, f)) {
                lastFocus_ = f;
            }
        } else if (!HIWORD(wParam)) {  // not when the window is minimized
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
        mmi->ptMinTrackSize.x = Scale(640 + std::max(0, textSize_ - 100) * 3);
        mmi->ptMinTrackSize.y = Scale(400);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ReapplyFonts();
        UpdateIcons();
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
    case WM_CTLCOLORLISTBOX:  // drive dropdown
        if (pal_) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, pal_->text);
            SetBkColor(hdc, pal_->window);
            return reinterpret_cast<LRESULT>(theme::Brush(pal_->window));
        }
        break;
    case WM_DEVICECHANGE:
        // USB stick, memory card…: coalesces the notifications (several per device).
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
    case WM_ICON_DONE:
        OnIconDone(lParam);
        return 0;
    case WM_MENU_HOST:
        OnMenuHost(lParam);
        return 0;
    case WM_FILEOP_DONE:
        OnFileOpDone(lParam);
        return 0;
    case WM_ARCHIVE_DONE:
        OnArchiveDone(lParam);
        return 0;
    case WM_ARCHIVER_CHECK:
        if (wParam == kArchiveUsed) {
            OnArchiveUsed();
        } else {
            OnArchiverCheck(wParam == kCheckManual, lParam);
        }
        return 0;
    case WM_DIRSIZE_DONE:
        OnDirSizeDone(lParam);
        return 0;
    case WM_MEDIA_INFO:
        OnMediaInfo(lParam);
        return 0;
    case WM_SYNC_START: {
        std::unique_ptr<FileOpRequest> request(reinterpret_cast<FileOpRequest*>(lParam));
        return request && StartFileOp(std::move(*request)) ? TRUE : FALSE;
    }
    case WM_DRIVES_DONE:
        OnDrivesDone(lParam);
        return 0;
    case WM_NAV_RESOLVED:
        OnNavResolved(lParam);
        return 0;
    case WM_QUICK_VIEW_CLOSED:
        preview_.Suspend(quickView_.IsOpen());  // plays again
        return 0;
    case WM_QUICK_VIEW_FOCUS:
        SetActiveWindow(hwnd_);
        SetFocus(ActivePane().list);
        return 0;
    case WM_ADDRESS_FOLDERS: {
        const std::unique_ptr<TreeResult> r(reinterpret_cast<TreeResult*>(lParam));
        OnAddressFolders(r->nodeId, r->dirs);
        return 0;
    }
    case WM_TREE_CHILDREN:
        OnTreeChildren(lParam);
        return 0;
    case WM_SHELL_CHANGE: {
        PIDLIST_ABSOLUTE* pidls = nullptr;
        LONG event = 0;
        HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wParam), static_cast<DWORD>(lParam), &pidls,
                                                &event);
        bool concerned = true;
        if (lock) {
            wchar_t path[MAX_PATH * 4]{};
            wchar_t path2[MAX_PATH * 4]{};  // renames and moves: the new name
            if (pidls && pidls[0] && SHGetPathFromIDListEx(pidls[0], path, static_cast<DWORD>(std::size(path)), GPFIDL_DEFAULT)) {
                concerned = ConcernsTabs(event, path);
                NoteTreeChange(event, path);
                if (pidls[1] &&
                    SHGetPathFromIDListEx(pidls[1], path2, static_cast<DWORD>(std::size(path2)), GPFIDL_DEFAULT)) {
                    concerned = ConcernsTabs(event, path2) || concerned;
                    NoteTreeChange(event, path2);
                }
            }
            SHChangeNotification_Unlock(lock);
        }
        if (!concerned) {
            return 0;
        }
        // Not re-armed on every event: a file written continuously must not
        // postpone the refresh forever.
        if (!autoRefreshPending_) {
            autoRefreshPending_ = true;
            SetTimer(hwnd_, kTimerAutoRefresh, 400, nullptr);
        }
        return 0;
    }
    case WM_CLOSE: {
        // Safety: quitting would kill the copy threads mid-work (partial files).
        if (closePrompt_ || closeWhenIdle_) {
            return 0;  // prompt already shown, or close already scheduled
        }
        const int running = RunningOps();
        if (running > 0) {
            const std::wstring text = Fmt(S::CloseWhileRunningFmt, running);
            closePrompt_ = true;
            const int answer = MessageBoxW(hwnd_, text.c_str(), L"Native Explorer", MB_ICONQUESTION | MB_YESNO);
            closePrompt_ = false;
            if (answer == IDYES) {
                SaveSettings();
                // The operations may have finished while the prompt was open (their completion is handled
                // by the dialog's loop): without this check, the window stayed hidden and never closed.
                if (RunningOps() == 0) {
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
        return RunningOps() > 0 ? FALSE : TRUE;
    case WM_DESTROY:
        for (const WPARAM which : {ICON_BIG, ICON_SMALL}) {
            SendMessageW(hwnd_, WM_SETICON, which, 0);
        }
        for (HICON* icon : {&bigIcon_, &smallIcon_}) {
            if (*icon) {
                DestroyIcon(*icon);
                *icon = nullptr;
            }
        }
        for (auto& p : panes_) {
            for (auto& t : p.tabList) {
                CancelSearch(*t);
                CancelDirSizes(*t);
                if (t->mediaCancel) {
                    t->mediaCancel->store(true);
                }
                if (t->listing) {
                    t->listing->cancel = true;
                }
            }
            if (p.list) {
                RevokeDragDrop(p.list);
                RevokeDragDrop(p.photos.Hwnd());
            }
            if (p.dropTarget) {
                p.dropTarget->Release();
                p.dropTarget = nullptr;
            }
        }
        if (treeDropTarget_) {
            RevokeDragDrop(tree_);
            treeDropTarget_->Release();
            treeDropTarget_ = nullptr;
        }
        if (notifyId_) {
            SHChangeNotifyDeregister(notifyId_);
            notifyId_ = 0;
        }
        thumbs_.Stop();
        icons_.Stop();
        for (auto& p : panes_) {
            if (p.thumbList) {
                ListView_SetImageList(p.list, nullptr, LVSIL_NORMAL);
                ListView_SetImageList(p.list, nullptr, LVSIL_SMALL);
                ImageList_Destroy(p.thumbList);
                p.thumbList = nullptr;
            }
        }
        quickView_.Close();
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
    case WM_KEYDOWN:
        // Space opens the large preview, unless it is part of a name being typed.
        if (w == VK_SPACE && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
            if (GetTickCount64() - self->lastTyped_ < kTypingPause) {
                break;
            }
            self->swallowSpace_ = true;  // the WM_CHAR that follows
            if (!(l & (1 << 30))) {      // not for a key held down
                self->ToggleQuickView();
            }
            return 0;
        }
        self->swallowSpace_ = false;
        if (self->panes_[pane].photos.OnKey(w)) {
            return 0;
        }
        break;
    case WM_CHAR:
        if (w == L' ' && self->swallowSpace_) {
            return 0;
        }
        if (w >= L' ') {
            self->lastTyped_ = GetTickCount64();
            const LRESULT result = DefSubclassProc(h, m, w, l);  // finds the name typed
            self->panes_[pane].photos.EnsureVisible(ListView_GetNextItem(h, -1, LVNI_FOCUSED));
            return result;
        }
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        self->panes_[pane].photos.Invalidate();
        break;
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(w) & MK_CONTROL) {
            self->CycleView(pane, GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1);
            return 0;
        }
        if (self->panes_[pane].photos.Shown()) {
            self->panes_[pane].photos.OnWheel(GET_WHEEL_DELTA_WPARAM(w));
            return 0;
        }
        break;
    case WM_MBUTTONUP: {
        // Middle click on a folder: open it in a new tab.
        const int idx = self->HitItem(pane, POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)});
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
                SetFocus(self->ActivePane().list);  // back to the buttons, see WM_KILLFOCUS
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
    case WM_KILLFOCUS:
        // w is null when another program comes to the front: what was typed stays.
        if (isAddress && w) {
            const LRESULT result = DefSubclassProc(h, m, w, l);
            self->ShowAddressBox(false);
            return result;
        }
        break;
    case WM_CHAR:
        if (w == L'\r' || w == 27) {
            return 0;  // avoids the beep of single-line EDIT controls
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
            RefreshDrives();  // network drives connected since, etc.
            break;
        case CBN_SELENDOK:
            if (dropped) {  // choice in the open list: navigate immediately
                KillTimer(hwnd_, kTimerDriveNav);
                NavigateToDrive(i, ComboBox_GetCurSel(ctrl));
                SetFocus(panes_[i].list);
            }
            break;
        case CBN_SELCHANGE:
            if (!dropped) {
                // Arrow keys on the closed list: delayed navigation (as in the tree).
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
        fileIcons_.clear();  // the target of a shortcut may have changed
        RedrawList(activePane_);
        Refresh(activePane_, tab);
        break;
    case IDC_BTN_VIEW: {
        RECT r{};
        GetWindowRect(btnView_, &r);
        HMENU menu = CreatePopupMenu();
        const std::pair<UINT, S> views[] = {{IDM_VIEW_PHOTOS, S::ViewPhotos}, {IDM_VIEW_XLARGE, S::ViewExtraLarge},
                                            {IDM_VIEW_LARGE, S::ViewLarge},   {IDM_VIEW_MEDIUM, S::ViewMedium},
                                            {IDM_VIEW_SMALL, S::ViewSmall},   {IDM_VIEW_LIST, S::ViewList},
                                            {IDM_VIEW_DETAILS, S::ViewDetails}};
        for (const auto& [command, name] : views) {
            AppendMenuW(menu, MF_STRING | (ViewCommand(tab.look) == command ? MF_CHECKED : 0), command, T(name));
        }
        TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_TOPALIGN, r.right, r.bottom, hwnd_, nullptr);
        DestroyMenu(menu);
        break;
    }
    case IDC_BTN_TEXT: {
        // The same commands as View > Text size, where they are easy to miss.
        RECT r{};
        GetWindowRect(btnText_, &r);
        HMENU menu = CreatePopupMenu();
        for (int i = 0; i < static_cast<int>(std::size(kTextSizes)); ++i) {
            AppendMenuW(menu, MF_STRING | (kTextSizes[i] == textSize_ ? MF_CHECKED : 0), static_cast<UINT_PTR>(IDM_TEXT_FIRST + i),
                        MenuBarText(static_cast<UINT>(IDM_TEXT_FIRST + i)).c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (const UINT command : {static_cast<UINT>(IDM_TEXT_LARGER), static_cast<UINT>(IDM_TEXT_SMALLER)}) {
            AppendMenuW(menu, MF_STRING, command, MenuBarText(command).c_str());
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
    case IDM_VIEW_PHOTOS:
        SetView(ViewMode::Photos);
        break;
    case IDM_VIEW_XLARGE:
        SetView(ViewMode::Icons, kThumbExtraLarge);
        break;
    case IDM_VIEW_LARGE:
        SetView(ViewMode::Icons, kThumbLarge);
        break;
    case IDM_VIEW_MEDIUM:
        SetView(ViewMode::Icons, kThumbMedium);
        break;
    case IDM_VIEW_SMALL:
        SetView(ViewMode::Small);
        break;
    case IDM_VIEW_LIST:
        SetView(ViewMode::List);
        break;
    case IDM_REMEMBER_VIEWS:
        SetRememberViews(!rememberViews_);
        break;
    case IDM_VIEW_FOR_ALL:
        UseViewForAll();
        break;
    case IDM_FORGET_VIEWS:
        ForgetViews();
        break;
    case IDM_VIEW_DETAILS:
        SetView(ViewMode::Details);
        break;
    case IDM_LANG_AUTO:
    case IDM_LANG_FR:
    case IDM_LANG_EN:
        langSetting_ = static_cast<LangSetting>(id - IDM_LANG_AUTO);
        ApplyLanguage();
        break;
    case IDM_TEXT_LARGER:
    case IDM_TEXT_SMALLER: {
        const int step = id == IDM_TEXT_LARGER ? 1 : -1;
        const int last = static_cast<int>(std::size(kTextSizes)) - 1;
        const auto* cur = std::find(std::begin(kTextSizes), std::end(kTextSizes), textSize_);
        SetTextSize(kTextSizes[std::clamp(static_cast<int>(cur - kTextSizes) + step, 0, last)]);
        break;
    }
    case IDM_TEXT_90:
    case IDM_TEXT_100:
    case IDM_TEXT_115:
    case IDM_TEXT_130:
    case IDM_TEXT_150:
    case IDM_TEXT_175:
        SetTextSize(kTextSizes[id - IDM_TEXT_FIRST]);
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
        ShowAddressBox(true);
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
        if (!tab.archive.empty()) {
            ShowProperties(hwnd_, tab.archive);
            break;
        }
        auto paths = SelectedPaths(activePane_);
        ShowPropertiesOf(paths.empty() && !tab.path.empty() ? std::vector<std::wstring>{tab.path} : paths);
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
    case IDM_EDIT_FILE:
        if (!BlockedInArchive(tab)) {
            EditFiles(SelectedFiles(activePane_), true);
        }
        break;
    case IDM_HASH:
        if (!BlockedInArchive(tab)) {
            HashFiles(SelectedFiles(activePane_));
        }
        break;
    case IDM_NEW_FOLDER:
        NewFolder();
        break;
    case IDM_OPEN_TERMINAL:
        if (!BlockedInArchive(tab)) {
            OpenTerminalHere(tab.path);
        }
        break;
    case IDM_NEW_TAB:
        NewTab(activePane_, tab.path, true);
        break;
    case IDM_CLOSE_TAB:
        CloseTab(activePane_, pane.active);
        break;
    case IDM_REOPEN_TAB:
        ReopenTab();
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
        if (!tab.archive.empty()) {
            break;  // already shown
        }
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
    case IDM_CHECK_ARCHIVERS:
        ToggleArchiverCheck();
        break;
    case IDM_SWAP_PANES:
        SwapPanes();
        break;
    case IDM_SAME_FOLDER:
        SameFolderInOtherPane();
        break;
    case IDM_COMPARE_PANES:
        ComparePanes();
        break;
    case IDM_SYNC_PANES:
        SyncPanes();
        break;
    case IDM_COL_DIM_AUTO:
    case IDM_COL_DIM_SHOW:
    case IDM_COL_DIM_HIDE:
    case IDM_COL_DUR_AUTO:
    case IDM_COL_DUR_SHOW:
    case IDM_COL_DUR_HIDE:
        SetColumnShow(id);
        break;
    case IDM_COL_CREATED:
    case IDM_COL_ATTRIBUTES:
        ToggleColumn(id);
        break;
    case IDM_HELP_SHORTCUTS:
    case IDM_HELP_SEARCH:
    case IDM_HELP_ABOUT:
        ShowHelp(id);
        break;
    case IDM_QUICK_VIEW:
        ToggleQuickView();
        break;
    case IDM_ESCAPE:
        if (quickView_.IsOpen()) {
            quickView_.Close();
        } else if (tab.searching) {
            CancelSearch(tab);
            UpdateStatus();
        } else if (tab.searchMode || !tab.filter.empty()) {
            SetWindowTextW(search_, L"");  // EN_CHANGE => leave the search
        }
        break;
    default:
        if (static_cast<UINT>(id) >= kFirstToolCommand && static_cast<UINT>(id) <= kLastToolCommand) {
            RunToolCommand(activePane_, static_cast<UINT>(id));
        }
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
    if (hdr->hwndFrom == crumbs_.Hwnd()) {
        OnAddressNotify(*reinterpret_cast<const NMBREADCRUMB*>(hdr));
        return 0;
    }
    if (hdr->hwndFrom == tree_) {
        return OnTreeNotify(hdr);
    }
    if (hdr->code == NM_CUSTOMDRAW) {
        const HWND buttons[] = {btnBack_, btnFwd_,     btnUp_,   btnRefresh_,   btnView_, btnText_,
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
            // Only visible items go through here: thumbnails are requested on the fly.
            di->item.iImage = UsesThumbnails(paneIndex) ? ImageFor(paneIndex, it) : SystemIcon(it);
        }
        if (di->item.mask & LVIF_STATE) {
            UINT state = 0;
            if (i == p.dropHighlight) {
                state |= LVIS_DROPHILITED;
            }
            if (it.attributes & FILE_ATTRIBUTE_HIDDEN) {
                state |= LVIS_CUT;  // hidden items greyed out, like in Explorer
            }
            di->item.state = (di->item.state & ~di->item.stateMask) | (state & di->item.stateMask);
        }
        if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0) {
            std::wstring text;
            const size_t column = static_cast<size_t>(std::max(di->item.iSubItem, 0));
            switch (column < p.columns.size() ? p.columns[column] : -1) {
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
                    text = L"≥ " + FormatSize(it.size);  // some subfolders unreadable
                }
                break;
            case kColLocation:
                text = it.location;
                break;
            case kColDimensions:
                text = FormatDimensions({it.width, it.height, 0});
                break;
            case kColDuration:
                text = FormatDuration({0, 0, it.durationMs});
                break;
            case kColCreated:
                text = FormatFileTime(it.created);
                break;
            case kColAttributes:
                text = FormatAttributes(it.attributes);
                break;
            default:
                break;
            }
            wcsncpy_s(di->item.pszText, static_cast<size_t>(di->item.cchTextMax), text.c_str(), _TRUNCATE);
        }
        return 0;
    }
    case NM_CUSTOMDRAW: {
        // Dark theme: Windows draws the selection of a list without the focus almost black on black.
        auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
        if (!dark_ || !pal_ || GetFocus() == p.list) {
            return CDRF_DODEFAULT;
        }
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
            return CDRF_NOTIFYITEMDRAW;
        }
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT &&
            (ListView_GetItemState(p.list, static_cast<int>(cd->nmcd.dwItemSpec), LVIS_SELECTED) & LVIS_SELECTED)) {
            RECT r{};
            ListView_GetItemRect(p.list, static_cast<int>(cd->nmcd.dwItemSpec), &r, LVIR_SELECTBOUNDS);
            FillRect(cd->nmcd.hdc, &r, theme::Brush(pal_->pressed));
            cd->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED);
            cd->clrTextBk = pal_->pressed;
            return CDRF_NEWFONT;
        }
        return CDRF_DODEFAULT;
    }
    case LVN_ODFINDITEMW: {
        auto* fi = reinterpret_cast<NMLVFINDITEMW*>(hdr);
        // Typing a name in the list asks for LVFI_SUBSTRING (the start of the name), older code for LVFI_PARTIAL.
        const UINT startOfName = LVFI_PARTIAL | LVFI_SUBSTRING;
        if ((fi->lvfi.flags & (LVFI_STRING | startOfName)) && fi->lvfi.psz) {
            return FindItem(paneIndex, fi->iStart, fi->lvfi.psz, (fi->lvfi.flags & startOfName) != 0);
        }
        return -1;
    }
    case NM_SETFOCUS:
        SetActivePane(paneIndex, false);
        return 0;
    case LVN_ITEMACTIVATE:
        // Only LVN_ITEMACTIVATE opens the item: also handling NM_DBLCLK / Enter opened it twice.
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
        if (lv->iSubItem < 0 || lv->iSubItem >= static_cast<int>(p.columns.size())) {
            return 0;
        }
        const int column = p.columns[static_cast<size_t>(lv->iSubItem)];
        if (t.look.sortCol == column) {
            t.look.sortAsc = !t.look.sortAsc;
        } else {
            t.look.sortCol = column;
            t.look.sortAsc = true;
        }
        LookChanged(t);
        UpdateSortHeader(paneIndex);
        ApplyFilterAndSort(paneIndex, t, nullptr);
        return 0;
    }
    case LVN_ODSTATECHANGED:
        p.photos.Invalidate();
        return 0;
    case LVN_ITEMCHANGED:
        p.photos.Invalidate();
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
        if (i < 0 || i >= static_cast<int>(t.viewItems.size()) || BlockedInArchive(t)) {
            return TRUE;
        }
        HWND edit = ListView_GetEditControl(p.list);
        if (edit) {
            SendMessageW(edit, EM_LIMITTEXT, 255, 0);
            theme::ApplyControl(edit, dark_, nullptr, L"DarkMode_CFD");
            const FileItem& it = t.viewItems[static_cast<size_t>(i)];
            const size_t dot = it.name.find_last_of(L'.');
            if (!it.isDir && dot != std::wstring::npos && dot > 0) {
                // Like Explorer: select the name without the extension.
                PostMessageW(edit, EM_SETSEL, 0, static_cast<LPARAM>(dot));
            }
        }
        return FALSE;
    }
    case LVN_ENDLABELEDITW: {
        auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
        const int i = di->item.iItem;
        if (!di->item.pszText) {
            return FALSE;
        }
        return RenameInPlace(paneIndex, i, di->item.pszText) ? TRUE : FALSE;
    }
    default:
        break;
    }
    return 0;
}

// Renames one item after its name was typed in the list. False if the previous name stays.
bool ExplorerWindow::RenameInPlace(int paneIndex, int index, const std::wstring& text) {
    const Tab& t = panes_[paneIndex].Cur();
    if (index < 0 || index >= static_cast<int>(t.viewItems.size())) {
        return false;
    }
    // Copies, not references: RenameItem runs a message loop during which
    // viewItems can be reallocated (search results, refresh).
    const std::wstring oldName = t.viewItems[static_cast<size_t>(index)].name;
    const std::wstring oldPath = t.viewItems[static_cast<size_t>(index)].path;
    const std::uint64_t tabId = t.id;
    const std::wstring name = Trim(text);
    if (name.empty() || name == oldName) {
        return false;
    }
    // Security: a name containing "\" or "..\" used to move the file elsewhere (MoveFileW).
    if (!IsValidFileName(name)) {
        MessageBoxW(hwnd_, T(S::RenameInvalid), T(S::RenameTitle), MB_ICONWARNING | MB_OK);
        return false;
    }
    if (!RenameItem(hwnd_, oldPath, name)) {
        return false;
    }
    const std::wstring newPath = JoinPath(ParentPath(oldPath), name);
    UndoRecord undo;
    undo.type = UndoType::MoveBack;
    undo.label = UndoLabel::Rename;
    undo.labelName = oldName;
    undo.items.push_back(FileOpItem{newPath, ParentPath(oldPath), oldName, {}});
    PushUndo(std::move(undo));
    // The tab may have been closed or reloaded in the meantime: look it up again by its id.
    int pi = 0;
    Tab* tab = nullptr;
    if (!FindTab(tabId, &pi, &tab)) {
        return false;
    }
    auto update = [&](std::vector<FileItem>& list) {
        for (auto& f : list) {
            if (EqualsPath(f.path, oldPath)) {
                f.name = name;
                f.path = newPath;
                f.sortKey.clear();
                FillShellInfo(f);
                return;
            }
        }
    };
    update(tab->viewItems);
    update(tab->allItems);
    if (IsDisplayed(pi, *tab)) {
        RedrawList(pi);
        panes_[pi].photos.Reload();
    }
    return true;
}

LRESULT ExplorerWindow::OnTreeNotify(NMHDR* hdr) {
    switch (hdr->code) {
    case TVN_ITEMEXPANDINGW: {
        auto* tv = reinterpret_cast<NMTREEVIEWW*>(hdr);
        if (tv->action & TVE_EXPAND) {
            const TreeNode* node = NodeOf(tree_, tv->itemNew.hItem);
            if (node && node->populated && !(tv->itemNew.state & TVIS_EXPANDED)) {
                // Folders closed are not followed: what changed meanwhile is read again.
                RefreshTreeNode(tv->itemNew.hItem);
            }
            PopulateTreeChildren(tv->itemNew.hItem);
        }
        return 0;
    }
    case TVN_ITEMEXPANDEDW:
        SetTimer(hwnd_, kTimerWatches, 10, nullptr);  // the folders followed change
        return 0;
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
            // Delayed keyboard navigation: walking the tree with the arrow keys must not
            // start an enumeration (possibly over the network) on every key press.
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
        // Do not reload the list during a rename (the editor would be destroyed).
        for (auto& p : panes_) {
            if (ListView_GetEditControl(p.list) || p.photos.Editing()) {
                return;  // the timer stays active: try again later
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
            if (IsWindowVisible(panes_[i].list)) {
                RedrawList(i);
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
    case kTimerPrepareMenu:
        KillTimer(hwnd_, kTimerPrepareMenu);
        menuHost_.Prepare(hwnd_);
        break;
    case kTimerWatches:
        KillTimer(hwnd_, kTimerWatches);
        UpdateWatches();
        break;
    case kTimerTreeRefresh:
        KillTimer(hwnd_, kTimerTreeRefresh);
        RefreshTreeFolders();
        break;
    case kTimerMenu:
        KillTimer(hwnd_, kTimerMenu);
        if (menuHost_.Waiting()) {
            menuHost_.GiveUp();
            ShowSimpleMenu(S::MenuSlow);
        }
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
// Layout, theme, settings
// =================================================================================================

void ExplorerWindow::Layout() {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (rc.right <= 0 || rc.bottom <= 0 || !panes_[0].list) {
        return;
    }
    const int pad = Scale(6);
    // Heights follow the text size, but never go below the standard ones.
    const int editH = std::max(Scale(28), textH_ + Scale(10));
    const int btn = std::max(Scale(30), editH);
    const int gap = Scale(2);
    const int y = pad;
    const int editY = y + (btn - editH) / 2;

    int x = pad;
    for (HWND b : {btnBack_, btnFwd_, btnUp_, btnRefresh_}) {
        MoveWindow(b, x, y, btn, btn, TRUE);
        x += btn + gap;
    }
    x += pad;

    int rx = rc.right - pad;
    for (HWND b : {btnPreview_, btnDual_, btnText_, btnView_, btnTree_}) {
        rx -= btn;
        MoveWindow(b, rx, y, btn, btn, TRUE);
        rx -= gap;
    }
    rx -= pad;
    const int regexW = std::max(Scale(34), TextWidth(L".*") + Scale(16));
    rx -= regexW;
    MoveWindow(chkRegex_, rx, y, regexW, btn, TRUE);
    rx -= gap;
    const int recW = std::max(Scale(110), TextWidth(T(S::BtnSubfolders)) + Scale(20));
    rx -= recW;
    MoveWindow(chkRecursive_, rx, y, recW, btn, TRUE);
    rx -= gap * 2;
    const int searchW = std::clamp(static_cast<int>(rc.right) / 4, Scale(160), Scale(320));
    rx -= searchW;
    MoveWindow(search_, rx, editY, searchW, editH, TRUE);
    rx -= pad;
    MoveWindow(address_, x, editY, std::max(Scale(100), rx - x), editH, TRUE);
    MoveWindow(crumbs_.Hwnd(), x, editY, std::max(Scale(100), rx - x), editH, TRUE);

    rcToolbar_ = RECT{0, 0, rc.right, btn + pad * 2};
    const int statusH = std::max(Scale(26), textH_ + Scale(8));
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
        rcSplitTree_ = RECT{0, top, 0, bottom};  // zero width: no splitter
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
            // Drive dropdown to the left of the tab strip (height aligned with it).
            const int comboW = std::min(std::max(Scale(78), TextWidth(L"M:") + Scale(56)), std::max(0, w / 3));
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
            MoveWindow(p.photos.Hwnd(), r.left, top + tabsH, w, std::max(0, height - tabsH), TRUE);
        }
        ShowWindow(p.drives, visible ? SW_SHOW : SW_HIDE);
        ShowWindow(p.tabs.Hwnd(), visible ? SW_SHOW : SW_HIDE);
        ShowWindow(p.list, visible ? SW_SHOW : SW_HIDE);
        if (!p.tabList.empty()) {
            UpdatePhotos(i);
        }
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
        // "DarkMode_Explorer": the only class that also darkens the ListView's scroll bars.
        theme::ApplyControl(p.list, dark_, L"Explorer", L"DarkMode_Explorer");
        theme::ApplyControl(ListView_GetHeader(p.list), dark_, L"ItemsView", L"DarkMode_ItemsView");
        ListView_SetBkColor(p.list, pal.window);
        ListView_SetTextBkColor(p.list, pal.window);
        ListView_SetTextColor(p.list, pal.text);
        p.tabs.SetPalette(pal_);
        p.photos.SetPalette(pal_);
        theme::ApplyControl(p.drives, dark_, L"Explorer", L"DarkMode_CFD");
        InvalidateRect(p.drives, nullptr, TRUE);
    }
    preview_.SetPalette(pal_);
    quickView_.SetPalette(pal_);
    crumbs_.SetPalette(pal_);
    for (HWND b : {btnBack_, btnFwd_, btnUp_, btnRefresh_, btnView_, btnText_, btnDual_, btnPreview_, btnTree_, chkRecursive_,
                   chkRegex_}) {
        theme::AllowDarkForWindow(b, dark_);
    }
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    DrawMenuBar(hwnd_);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    UpdateMenuChecks();
}

std::vector<std::pair<HWND, S>> ExplorerWindow::ToolTips() const {
    return {{btnBack_, S::TipBack},
            {btnFwd_, S::TipForward},
            {btnUp_, S::TipUp},
            {btnRefresh_, S::TipRefresh},
            {btnTree_, S::TipTree},
            {btnView_, S::TipView},
            {btnText_, S::TipText},
            {btnDual_, S::TipDual},
            {btnPreview_, S::TipPreview},
            {chkRecursive_, S::TipRecursive},
            {chkRegex_, S::TipRegex},
            {panes_[0].drives, S::TipDriveLeft},
            {panes_[1].drives, S::TipDriveRight}};
}

std::wstring ExplorerWindow::UndoText(const UndoRecord& record) const {
    const size_t n = record.items.size();
    const std::wstring count = std::to_wstring(n) + T(n > 1 ? S::ItemMany : S::ItemOne);
    switch (record.label) {
    case UndoLabel::Move:
        return Fmt(S::UndoLabelMoveFmt, count.c_str());
    case UndoLabel::Delete:
        return Fmt(S::UndoLabelDeleteFmt, count.c_str());
    case UndoLabel::Extract:
        return Fmt(S::UndoLabelExtractFmt, count.c_str());
    case UndoLabel::Compress:
        return Fmt(S::UndoLabelCompressFmt, record.labelName.c_str());
    case UndoLabel::Rename:
        return n > 1 ? Fmt(S::UndoLabelRenameManyFmt, count.c_str()) : Fmt(S::UndoLabelRenameFmt, record.labelName.c_str());
    case UndoLabel::Copy:
    default:
        return Fmt(S::UndoLabelCopyFmt, count.c_str());
    }
}

// Switches the GUI language at run time: menu, tooltips, cue banners, list columns, tree labels,
// drive list, tab titles, window title, status bar and preview message.
void ExplorerWindow::ApplyLanguage() {
    const Lang lang = ResolveLang(langSetting_);
    SetLanguage(lang);
    HMENU menu = LoadMenuW(instance_, MAKEINTRESOURCEW(lang == Lang::Fr ? IDR_MAINMENU_FR : IDR_MAINMENU));
    if (menu) {
        HMENU old = GetMenu(hwnd_);
        SetMenu(hwnd_, menu);
        if (old) {
            DestroyMenu(old);
        }
        DrawMenuBar(hwnd_);
    }
    UpdateMenuChecks();

    for (const auto& [h, text] : ToolTips()) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(h);
        ti.lpszText = const_cast<LPWSTR>(T(text));
        SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }
    SetWindowTextW(chkRecursive_, T(S::BtnSubfolders));
    InvalidateRect(chkRecursive_, nullptr, FALSE);
    Layout();  // the button follows the width of its text
    UpdateSearchCue();

    for (auto& p : panes_) {
        for (size_t i = 0; i < p.columns.size(); ++i) {
            const auto* def = std::find_if(std::begin(kColumns), std::end(kColumns),
                                           [&](const ColumnDef& d) { return d.id == p.columns[i]; });
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT;
            col.pszText = const_cast<LPWSTR>(T(def->title));
            ListView_SetColumn(p.list, static_cast<int>(i), &col);
        }
        InvalidateRect(p.list, nullptr, FALSE);  // sizes are formatted when drawn
    }

    // Tree: root nodes and favorites (drive labels follow with RefreshDrives).
    auto setTreeText = [this](HTREEITEM item, const wchar_t* text) {
        TVITEMW tv{};
        tv.mask = TVIF_HANDLE | TVIF_TEXT;
        tv.hItem = item;
        tv.pszText = const_cast<LPWSTR>(text);
        TreeView_SetItem(tree_, &tv);
    };
    HTREEITEM fav = TreeView_GetRoot(tree_);
    HTREEITEM pc = fav ? TreeView_GetNextSibling(tree_, fav) : nullptr;
    if (fav) {
        setTreeText(fav, T(S::TreeFavorites));
        for (HTREEITEM c = TreeView_GetChild(tree_, fav); c; c = TreeView_GetNextSibling(tree_, c)) {
            const TreeNode* n = NodeOf(tree_, c);
            for (const auto& f : kFavorites) {
                if (n && EqualsPath(n->path, KnownFolder(*f.id))) {
                    setTreeText(c, T(f.name));
                }
            }
        }
    }
    if (pc) {
        setTreeText(pc, T(S::TreeThisPC));
    }

    RefreshDrives();  // network drive labels are built in the current language
    RebuildDriveCombos();
    UpdateTabStrip(0);
    UpdateTabStrip(1);
    UpdateChrome();
    preview_.Clear();
    UpdatePreview();
}

void ExplorerWindow::UpdateMenuChecks() {
    HMENU m = GetMenu(hwnd_);
    if (!m || !panes_[activePane_].tabList.size()) {
        return;
    }
    for (UINT id : {IDM_VIEW_PHOTOS, IDM_VIEW_XLARGE, IDM_VIEW_LARGE, IDM_VIEW_MEDIUM, IDM_VIEW_SMALL, IDM_VIEW_LIST,
                    IDM_VIEW_DETAILS}) {
        CheckMenuItem(m, id, MF_BYCOMMAND | (ViewCommand(ActiveTab().look) == id ? MF_CHECKED : MF_UNCHECKED));
    }
    CheckMenuItem(m, IDM_REMEMBER_VIEWS, MF_BYCOMMAND | (rememberViews_ ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(m, IDM_VIEW_FOR_ALL, MF_BYCOMMAND | (rememberViews_ ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FORGET_VIEWS, MF_BYCOMMAND | (folderViews_.Count() > 0 ? MF_ENABLED : MF_GRAYED));
    CheckMenuItem(m, IDM_TOGGLE_TREE, MF_BYCOMMAND | (treeVisible_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_DUAL, MF_BYCOMMAND | (dual_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_PREVIEW, MF_BYCOMMAND | (previewVisible_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_HIDDEN, MF_BYCOMMAND | (showHidden_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_TOGGLE_REGEX, MF_BYCOMMAND | (regex_ ? MF_CHECKED : MF_UNCHECKED));
    const std::wstring undoText =
        undo_.empty() ? std::wstring(T(S::UndoMenu)) : Fmt(S::UndoMenuFmt, UndoText(undo_.back()).c_str());
    ModifyMenuW(m, IDM_UNDO, MF_BYCOMMAND | MF_STRING | (undo_.empty() ? MF_GRAYED : MF_ENABLED), IDM_UNDO,
                undoText.c_str());
    ModifyMenuW(m, IDM_HELP_VERSION, MF_BYCOMMAND | MF_STRING | MF_GRAYED, IDM_HELP_VERSION,
                L"Version " APP_VERSION_WSTR);
    CheckMenuRadioItem(m, IDM_LANG_AUTO, IDM_LANG_EN, IDM_LANG_AUTO + static_cast<UINT>(langSetting_), MF_BYCOMMAND);
    for (int i = 0; i < static_cast<int>(std::size(kTextSizes)); ++i) {
        CheckMenuItem(m, static_cast<UINT>(IDM_TEXT_FIRST + i),
                      MF_BYCOMMAND | (kTextSizes[i] == textSize_ ? MF_CHECKED : MF_UNCHECKED));
    }
    for (int i = 0; i < 3; ++i) {
        CheckMenuItem(m, static_cast<UINT>(IDM_THEME_SYSTEM + i),
                      MF_BYCOMMAND | (static_cast<int>(themeMode_) == i ? MF_CHECKED : MF_UNCHECKED));
    }
    EnableMenuItem(m, IDM_REOPEN_TAB, MF_BYCOMMAND | (closedTabs_.empty() ? MF_GRAYED : MF_ENABLED));
    CheckMenuItem(m, IDM_CHECK_ARCHIVERS,
                  MF_BYCOMMAND | (ArchiverCheckChoice() == kCheckOn ? MF_CHECKED : MF_UNCHECKED));
    const bool canPaste = IsClipboardFormatAvailable(CF_HDROP) && !ActiveTab().searchMode;
    EnableMenuItem(m, IDM_PASTE, MF_BYCOMMAND | (canPaste ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_COPY_OTHER, MF_BYCOMMAND | (dual_ ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_MOVE_OTHER, MF_BYCOMMAND | (dual_ ? MF_ENABLED : MF_GRAYED));
    for (UINT id : {IDM_SWAP_PANES, IDM_COMPARE_PANES, IDM_SYNC_PANES}) {
        EnableMenuItem(m, id, MF_BYCOMMAND | (dual_ ? MF_ENABLED : MF_GRAYED));
    }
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
    langSetting_ = static_cast<LangSetting>(std::min<DWORD>(RegReadDword(key, L"Language", 0), 2));
    const DWORD view = std::min<DWORD>(RegReadDword(key, L"View", 4), 5);
    defaultLook_.view = view == 1 ? ViewMode::Icons : static_cast<ViewMode>(view);  // 1: "Medium icons" up to 0.5
    const int iconSize = static_cast<int>(RegReadDword(key, L"IconSize", view == 1 ? kThumbMedium : kThumbLarge));
    if (std::find(std::begin(kIconSizes), std::end(kIconSizes), iconSize) != std::end(kIconSizes)) {
        defaultLook_.iconSize = iconSize;
    }
    const int photoSize = static_cast<int>(RegReadDword(key, L"PhotoSize", 220));
    if (std::find(std::begin(kPhotoSizes), std::end(kPhotoSizes), photoSize) != std::end(kPhotoSizes)) {
        defaultLook_.photoSize = photoSize;
    }
    defaultLook_.dimensions = static_cast<ColumnShow>(std::min<DWORD>(RegReadDword(key, L"ColumnDimensions", 0), 2));
    defaultLook_.duration = static_cast<ColumnShow>(std::min<DWORD>(RegReadDword(key, L"ColumnDuration", 0), 2));
    defaultLook_.created = RegReadDword(key, L"ColumnCreated", 0) != 0;
    defaultLook_.attributes = RegReadDword(key, L"ColumnAttributes", 0) != 0;
    rememberViews_ = RegReadDword(key, L"RememberViews", 1) != 0;
    folderViews_.Load(RegReadMulti(key, L"FolderViews", FolderViews::kMax));
    const int textSize = static_cast<int>(RegReadDword(key, L"TextSize", 100));
    if (std::find(std::begin(kTextSizes), std::end(kTextSizes), textSize) != std::end(kTextSizes)) {
        textSize_ = textSize;
    }
    treeWidth_ = std::clamp(static_cast<int>(RegReadDword(key, L"TreeWidth", 240)), 120, 1200);
    previewWidth_ = std::clamp(static_cast<int>(RegReadDword(key, L"PreviewWidth", 320)), 160, 1600);
    paneRatio_ = std::clamp(static_cast<int>(RegReadDword(key, L"PaneRatio", 500)), 150, 850);
    savedTabs_[0] = RegReadMulti(key, L"Tabs0", 32);
    savedTabs_[1] = RegReadMulti(key, L"Tabs1", 32);
    savedActive_[0] = static_cast<int>(std::min<DWORD>(RegReadDword(key, L"Active0", 0), 31));
    savedActive_[1] = static_cast<int>(std::min<DWORD>(RegReadDword(key, L"Active1", 0), 31));
    RegCloseKey(key);
}

void ExplorerWindow::SaveSettings() {
    SaveRecentFolders();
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
    RegWriteDword(key, L"Language", static_cast<DWORD>(langSetting_));
    RegWriteDword(key, L"View", static_cast<DWORD>(defaultLook_.view));
    RegWriteDword(key, L"IconSize", static_cast<DWORD>(defaultLook_.iconSize));
    RegWriteDword(key, L"PhotoSize", static_cast<DWORD>(defaultLook_.photoSize));
    RegWriteDword(key, L"ColumnDimensions", static_cast<DWORD>(defaultLook_.dimensions));
    RegWriteDword(key, L"ColumnDuration", static_cast<DWORD>(defaultLook_.duration));
    RegWriteDword(key, L"ColumnCreated", defaultLook_.created ? 1 : 0);
    RegWriteDword(key, L"ColumnAttributes", defaultLook_.attributes ? 1 : 0);
    RegWriteDword(key, L"RememberViews", rememberViews_ ? 1 : 0);
    RegWriteDword(key, L"TextSize", static_cast<DWORD>(textSize_));
    RegWriteDword(key, L"TreeWidth", static_cast<DWORD>(treeWidth_));
    RegWriteDword(key, L"PreviewWidth", static_cast<DWORD>(previewWidth_));
    RegWriteDword(key, L"PaneRatio", static_cast<DWORD>(paneRatio_));
    for (int i = 0; i < 2; ++i) {
        std::vector<std::wstring> paths;
        for (const auto& t : panes_[i].tabList) {
            const std::wstring& path = t->path.empty() ? t->navTarget : t->path;  // tab still being checked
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
// Panes and tabs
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
    tab->look = p.tabList.empty() || rememberViews_ ? defaultLook_ : p.Cur().look;
    Tab* raw = tab.get();
    // The path is checked in the background; the tab is removed when the answer arrives if it does not exist.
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
    if (p.tabList[static_cast<size_t>(tabIndex)]->mediaCancel) {
        p.tabList[static_cast<size_t>(tabIndex)]->mediaCancel->store(true);
    }
    const Tab& closing = *p.tabList[static_cast<size_t>(tabIndex)];
    if (!closing.path.empty()) {
        closedTabs_.push_back({paneIndex, closing.path, closing.history, closing.historyIndex, closing.look});
        if (closedTabs_.size() > kMaxClosedTabs) {
            closedTabs_.pop_front();
        }
    }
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

void ExplorerWindow::ReopenTab() {
    if (closedTabs_.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    const int pane = dual_ ? closedTabs_.back().pane : activePane_;
    Tab* t = NewTab(pane, closedTabs_.back().path, true);
    if (!t) {
        return;  // too many tabs: it can still be reopened later
    }
    const ClosedTab closed = std::move(closedTabs_.back());
    closedTabs_.pop_back();
    t->history = closed.history;
    t->historyIndex = closed.historyIndex;
    t->navAddHistory = false;  // the folder is already in the history
    t->look = closed.look;
    ShowTab(pane);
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
    StartMediaInfo(paneIndex, t);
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

// Starts checking the path on a thread: the window only changes when the answer arrives
// (OnNavResolved), if no newer navigation was requested in the meantime.
namespace {

// A path as typed or pasted, without the spaces around it and the quotes it was pasted with.
std::wstring CleanTypedPath(const std::wstring& raw) {
    std::wstring full = Trim(raw);
    if (full.size() >= 2 && full.front() == L'"' && full.back() == L'"') {
        full = full.substr(1, full.size() - 2);
    }
    return full;
}

}  // namespace

void ExplorerWindow::NavigateTab(Tab& t, const std::wstring& rawPath, bool addHistory, const std::wstring& selectPath,
                                 NavFileMode fileMode) {
    const std::wstring full = CleanTypedPath(rawPath);
    if (full.empty()) {
        if (&t == &ActiveTab()) {
            UpdateAddress();
        }
        return;
    }
    StartNavJob(t, {full}, false, addHistory, selectPath, fileMode);
}

void ExplorerWindow::StartNavJob(Tab& t, std::vector<std::wstring> candidates, bool history, bool addHistory,
                                 const std::wstring& selectPath, NavFileMode fileMode, const std::wstring& gone) {
    // A new request makes the previous one obsolete (its result will be ignored).
    t.navGen = nextNavGen_++;
    t.navPending = true;
    t.navHistory = history;
    t.navTarget = candidates.empty() ? std::wstring() : candidates.front();
    t.navBack = false;
    t.navAddHistory = addHistory;
    t.navSelect = selectPath;
    t.navGone = gone;
    t.navHistoryIndices.clear();
    const std::uint64_t enumGen = nextGen_++;  // for the listing that may come with the answer
    std::shared_ptr<NavRoute> route;
    if (!history && gone.empty() && candidates.size() == 1) {
        route = TakeAheadNav(candidates.front(), fileMode);
    }
    if (route) {
        ClaimRoute(*route, hwnd_, t.id, t.navGen, enumGen);  // already under way since the start
    } else {
        route = std::make_shared<NavRoute>();
        ClaimRoute(*route, hwnd_, t.id, t.navGen, enumGen);
        auto* job = new NavJob();
        job->route = std::move(route);
        job->showHidden = showHidden_;
        job->candidates = std::move(candidates);
        job->history = history;
        job->fileMode = fileMode;
        job->gone = !gone.empty();
        job->newTab = t.path.empty();
        if (!StartThread(NavThread, job)) {
            delete job;
            t.navPending = false;
            MessageBeep(MB_ICONWARNING);
            return;
        }
    }
    int paneIndex = 0;
    Tab* found = nullptr;
    if (FindTab(t.id, &paneIndex, &found) && paneIndex == activePane_ && IsDisplayed(paneIndex, t)) {
        UpdateStatus();  // "Opening …" until the path is checked
    }
}

// Folders the tabs of a pane open at a start: the command-line path (pane 0), otherwise those of
// the last session, otherwise the home folder. *active: the tab shown.
std::vector<std::wstring> ExplorerWindow::StartupPaths(int paneIndex, int* active) const {
    std::vector<std::wstring> paths;
    if (paneIndex == 0 && !startPath_.empty()) {
        paths.push_back(startPath_);  // a file: open its folder and select it
        *active = 0;
        return paths;
    }
    for (const auto& s : savedTabs_[paneIndex]) {
        if (!s.empty()) {
            paths.push_back(s);
        }
    }
    if (paths.empty()) {
        paths.push_back(KnownFolder(FOLDERID_Profile));
    }
    *active = std::clamp(savedActive_[paneIndex], 0, static_cast<int>(paths.size()) - 1);
    return paths;
}

// The folder each pane shows at a start is checked and listed at once, while the window and its
// controls are being made: its list is there when the window first shows. The tab that opens it
// takes the job over (StartNavJob); the others' tabs are opened as usual.
void ExplorerWindow::StartAheadNavs() {
    for (int i = 0; i < 2; ++i) {
        int active = 0;
        const std::vector<std::wstring> paths = StartupPaths(i, &active);
        AheadNav ahead;
        ahead.path = CleanTypedPath(paths[static_cast<size_t>(active)]);
        if (ahead.path.empty()) {
            continue;
        }
        ahead.mode = i == 0 && !startPath_.empty() ? NavFileMode::Select : NavFileMode::Open;
        ahead.route = std::make_shared<NavRoute>();
        auto* job = new NavJob();
        job->route = ahead.route;
        job->showHidden = showHidden_;
        job->candidates.push_back(ahead.path);
        job->fileMode = ahead.mode;
        job->newTab = true;
        if (!StartThread(NavThread, job)) {
            delete job;
            continue;
        }
        ahead_.push_back(std::move(ahead));
    }
}

std::shared_ptr<NavRoute> ExplorerWindow::TakeAheadNav(const std::wstring& path, NavFileMode mode) {
    for (auto it = ahead_.begin(); it != ahead_.end(); ++it) {
        if (it->mode == mode && it->path == path) {
            std::shared_ptr<NavRoute> route = std::move(it->route);
            ahead_.erase(it);
            return route;
        }
    }
    return nullptr;
}

void ExplorerWindow::DropAheadNavs() {
    for (auto& a : ahead_) {
        DropRoute(*a.route);
    }
    ahead_.clear();
}

// The displayed folder no longer exists (deleted, drive removed): opens its nearest existing parent.
// The old path stays in the history: Back works again once the drive is back.
void ExplorerWindow::LeaveMissingFolder(Tab& t) {
    if (t.navPending) {
        return;  // the user is already going elsewhere
    }
    std::vector<std::wstring> parents;
    for (std::wstring p = ParentPath(t.path); !p.empty(); p = ParentPath(p)) {
        parents.push_back(p);
    }
    if (parents.empty()) {
        parents.push_back(t.path);  // drive root
    }
    StartNavJob(t, std::move(parents), false, true, {}, NavFileMode::Open, t.path);
}

void ExplorerWindow::OnNavResolved(LPARAM lParam) {
    std::unique_ptr<NavResult> r(reinterpret_cast<NavResult*>(lParam));
    if (!r) {
        return;
    }
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!FindTab(r->tabId, &paneIndex, &t) || t->navGen != r->navGen || !t->navPending) {
        return;  // tab closed or newer navigation requested in the meantime
    }
    t->navPending = false;
    const bool history = t->navHistory;
    t->navHistory = false;
    const std::vector<size_t> historyIndices = std::move(t->navHistoryIndices);
    t->navHistoryIndices.clear();
    const std::uint64_t tabId = t->id;
    const std::wstring gone = std::move(t->navGone);
    t->navGone.clear();
    if (!gone.empty()) {
        if (r->outcome != NavOutcome::Folder || EqualsPath(r->path, gone)) {
            if (paneIndex == activePane_) {
                UpdateStatus();  // the error of the folder stays displayed
            }
            return;
        }
        if (IsDisplayed(paneIndex, *t)) {
            FlashStatus(Fmt(S::FolderGoneFmt, gone.c_str()));
        }
    }

    switch (r->outcome) {
    case NavOutcome::Folder: {
        std::wstring select = r->select.empty() ? t->navSelect : r->select;
        if (history) {
            if (r->candidate >= historyIndices.size() || historyIndices[r->candidate] >= t->history.size()) {
                return;
            }
            t->historyIndex = historyIndices[r->candidate];
            if (t->navBack && IsSameOrInside(r->path, t->path)) {
                select = t->path;  // back to the parent: select the folder we came from
            }
        }
        // The job lists the folder itself, unless the settings changed since it started.
        const std::uint64_t listingGen = r->listing && r->showHidden == showHidden_ ? r->enumGen : 0;
        CommitNavigation(paneIndex, *t, r->path, r->archive, t->navAddHistory, select, listingGen);
        if (FindTab(tabId, &paneIndex, &t) && paneIndex == activePane_ && t == &panes_[paneIndex].Cur()) {
            UpdateChrome();
            SyncTreeToPath(t->path);
        }
        // Registering the folders with the shell takes tens of milliseconds: after the list is drawn
        // (a timer comes after the painting), once for several tabs opened together.
        SetTimer(hwnd_, kTimerWatches, 10, nullptr);
        return;
    }
    case NavOutcome::OpenFile:
        if (!RunScript(r->path)) {
            OpenPath(r->path, false);
        }
        if (t->path.empty()) {
            NavigationFailed(paneIndex, *t, r->path, 0);  // new tab requested on a file: remove it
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

// The check failed: message, and removal of a tab that never showed a folder
// (restored tab whose folder has disappeared, new tab on an invalid path).
void ExplorerWindow::NavigationFailed(int paneIndex, Tab& t, const std::wstring& path, DWORD error) {
    const bool current = paneIndex == activePane_ && &t == &panes_[paneIndex].Cur();
    if (!path.empty() && error != 0) {
        const bool driveRoot = path.size() <= 3 && path.size() >= 2 && path[1] == L':';
        if (error == ERROR_NOT_READY || (driveRoot && error != ERROR_ACCESS_DENIED)) {
            FlashStatus(Fmt(S::DriveNotReadyFmt, path.substr(0, 2).c_str()));
        } else {
            FlashStatus(Fmt(S::NotFoundFmt, path.c_str(), ErrorText(error).c_str()));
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
        // Only tab of the pane: fall back to the user's home folder (once).
        const std::wstring profile = KnownFolder(FOLDERID_Profile);
        if (!profile.empty() && !EqualsPath(path, profile)) {
            NavigateTab(t, profile, true);
        }
        return;
    }
    UpdateTabStrip(paneIndex);  // also resets the drive dropdown to the current drive
    if (current) {
        UpdateAddress();
        UpdateStatus();
    }
}

void ExplorerWindow::CommitNavigation(int paneIndex, Tab& t, const std::wstring& resolved, const std::wstring& archive,
                                      bool addHistory, const std::wstring& selectPath, std::uint64_t listingGen) {
    const std::wstring full = resolved;

    CancelSearch(t);
    if (!EqualsPath(t.path, full)) {
        CancelDirSizes(t);
        t.dirSizes.clear();
        t.media.clear();
        if (t.mediaCancel) {
            t.mediaCancel->store(true);
            t.mediaCancel.reset();
        }
        t.hasSpace = false;
    }
    const bool otherFolder = t.searchMode || !EqualsPath(t.path, full);
    t.searchMode = false;
    t.searchQuery.clear();
    t.filter.clear();
    t.filterError.clear();
    t.path = full;
    t.archive = archive;
    if (otherFolder) {
        AddRecentFolder(full);
        UseFolderLook(t);
    }
    t.archiveNote.clear();
    t.passwordRefused = false;
    t.codeWarned = false;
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
        ApplyView(paneIndex);
        EnsureColumns(paneIndex);
        UpdateSortHeader(paneIndex);
        SetDropHighlight(paneIndex, -1);
        ListView_SetItemState(panes_[paneIndex].list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemCountEx(panes_[paneIndex].list, 0, 0);
        UpdatePhotos(paneIndex);
        panes_[paneIndex].photos.Reset();
    }
    if (listingGen != 0) {
        AwaitListing(paneIndex, t, listingGen);
    } else {
        BeginEnum(paneIndex, t);
    }
    UpdateTabStrip(paneIndex);
}

// Back / Forward: entries whose folder has disappeared are skipped. The check happens
// on the resolver thread; two quick presses really go back two steps.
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

// The listing comes from the job that checked the path (NavThread): the tab waits for it.
void ExplorerWindow::AwaitListing(int paneIndex, Tab& tab, std::uint64_t gen) {
    if (tab.listing) {
        tab.listing->cancel = true;  // its result would be ignored
        tab.listing.reset();
    }
    tab.gen = gen;
    tab.loading = true;
    if (paneIndex == activePane_ && IsDisplayed(paneIndex, tab)) {
        UpdateStatus();
    }
}

void ExplorerWindow::BeginEnum(int paneIndex, Tab& tab, const std::wstring& password) {
    if (tab.listing) {
        tab.listing->cancel = true;  // its result would be ignored
        tab.listing.reset();
    }
    tab.gen = nextGen_++;
    tab.loading = true;
    auto* job = new EnumJob();
    job->hwnd = hwnd_;
    job->tabId = tab.id;
    job->gen = tab.gen;
    job->path = tab.path;
    job->showHidden = showHidden_;
    if (!tab.archive.empty()) {
        tab.listing = std::make_shared<ArcProgress>();
        job->archive = tab.archive;
        job->password = password;
        job->listing = tab.listing;
    }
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
        return;  // stale result (navigation, search or tab closed in the meantime)
    }
    t->loading = false;
    const DWORD previousError = t->error;
    t->error = r->error;
    t->listing.reset();
    t->archiveNote = r->note;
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
    if (displayed && !rp && t->error == 0 && previousError == 0 && SameListing(t->allItems, r->items)) {
        StartMediaInfo(paneIndex, *t);
        if (t->viewItems.empty()) {
            InvalidateRect(panes_[paneIndex].list, nullptr, TRUE);  // message of an empty list
        }
        if (paneIndex == activePane_) {
            UpdateStatus();  // free space
        }
        return;  // nothing changed: the list is left alone
    }
    t->allItems = std::move(r->items);
    ApplyDirSizes(*t);  // folder sizes already computed: kept after a refresh
    ApplyMediaInfo(t->media, t->allItems);
    t->hasMedia = std::any_of(t->allItems.begin(), t->allItems.end(),
                              [](const FileItem& f) { return !f.isDir && IsMediaFile(f.name); });
    t->hasAudio = std::any_of(t->allItems.begin(), t->allItems.end(),
                              [](const FileItem& f) { return !f.isDir && IsAudioFile(f.name); });
    if (displayed) {
        EnsureColumns(paneIndex);
        UpdateSortHeader(paneIndex);
    }
    ApplyFilterAndSort(paneIndex, *t, rp);
    StartMediaInfo(paneIndex, *t);
    if (displayed && paneIndex == activePane_) {
        UpdateStatus();
        SetTimer(hwnd_, kTimerSelection, 60, nullptr);
    }
    if (displayed && IsGoneError(t->error)) {
        LeaveMissingFolder(*t);
        return;
    }
    if (!t->archive.empty() && t->error == 0 && NeedsSevenZip(t->archive)) {
        PostMessageW(hwnd_, WM_ARCHIVER_CHECK, kArchiveUsed, 0);
    }
    if (t->error == ArcErrorCode(ArcStatus::RunsCode) && displayed && !t->codeWarned) {
        t->codeWarned = true;
        const std::wstring message = FileNameOf(t->archive) + L"\n\n" + T(S::ArcRunsCode) + L".";
        MessageBoxW(hwnd_, message.c_str(), L"Native Explorer", MB_ICONWARNING | MB_OK);
        return;  // the tab may have been closed in the meantime
    }
    if (t->error == ArcErrorCode(ArcStatus::Password) && displayed && !passwordPrompt_ && !t->passwordRefused) {
        // The names themselves are encrypted.
        const std::uint64_t id = t->id;
        const std::uint64_t gen = t->gen;
        std::wstring password;
        passwordPrompt_ = true;
        const bool ok = PromptPassword(hwnd_, instance_, FileNameOf(t->archive), r->passwordTried, *pal_, &password);
        passwordPrompt_ = false;
        if (FindTab(id, &paneIndex, &t) && t->gen == gen) {  // the prompt lets other messages through
            if (ok) {
                BeginEnum(paneIndex, *t, password);
            } else {
                t->passwordRefused = true;
            }
        }
        ClearSecret(password);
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
        (t.searchMode ? Fmt(S::TitleSearchFmt, t.searchQuery.c_str()) : FileNameOf(t.path.empty() ? t.navTarget : t.path)) +
        L" - Native Explorer";
    SetWindowTextW(hwnd_, title.c_str());
    panes_[0].tabs.SetPaneActive(activePane_ == 0);
    panes_[1].tabs.SetPaneActive(activePane_ == 1);
    UpdateStatus();
    UpdateMenuChecks();
}

void ExplorerWindow::UpdateNavButtons() {
    const Tab& t = ActiveTab();
    EnableWindow(btnBack_, t.historyIndex > 0 ? TRUE : FALSE);
    EnableWindow(btnFwd_, (!t.history.empty() && t.historyIndex + 1 < t.history.size()) ? TRUE : FALSE);
    EnableWindow(btnUp_, ParentPath(t.path).empty() ? FALSE : TRUE);
}

// False for what happens in a parent of the displayed folders, unless the folder itself is gone.
bool ExplorerWindow::ConcernsTabs(LONG event, const std::wstring& path) const {
    const auto listed = [](const std::vector<std::wstring>& list, const std::wstring& dir) {
        return std::any_of(list.begin(), list.end(), [&](const std::wstring& d) { return EqualsPath(d, dir); });
    };
    const std::wstring parent = ParentPath(path);
    if (listed(watched_, path) || listed(watched_, parent)) {
        return true;
    }
    // Neither a folder of the tabs nor one watched for another reason: unknown source, refreshed to be safe.
    if (!listed(ancestors_, path) && !listed(ancestors_, parent) && !listed(treeWatched_, path) &&
        !listed(treeWatched_, parent)) {
        return true;
    }
    return (event & (SHCNE_RMDIR | SHCNE_RENAMEFOLDER | SHCNE_DELETE)) != 0 &&
           std::any_of(watched_.begin(), watched_.end(), [&](const std::wstring& d) { return IsSameOrInside(path, d); });
}

void ExplorerWindow::UpdateWatches() {
    std::vector<std::wstring> dirs;
    for (const auto& p : panes_) {
        for (const auto& t : p.tabList) {
            if (t->path.empty()) {
                continue;
            }
            const std::wstring dir = t->archive.empty() ? t->path : ParentPath(t->archive);
            const bool dup = std::any_of(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return EqualsPath(d, dir); });
            if (!dup) {
                dirs.push_back(dir);
            }
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) { return Lower(a) < Lower(b); });
    const auto same = [](const std::vector<std::wstring>& a, const std::vector<std::wstring>& b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) { return EqualsPath(x, y); });
    };
    std::vector<std::wstring> tree = TreeWatchDirs();
    if (same(dirs, watched_) && same(tree, treeWatched_)) {
        return;
    }
    watched_ = dirs;
    treeWatched_ = std::move(tree);
    // Windows reports the removal of a folder to its parent only.
    ancestors_.clear();
    const auto listed = [](const std::vector<std::wstring>& list, const std::wstring& dir) {
        return std::any_of(list.begin(), list.end(), [&](const std::wstring& d) { return EqualsPath(d, dir); });
    };
    for (const auto& d : watched_) {
        if (d.size() < 2 || d[1] != L':') {
            continue;  // network folders: not worth one more request per level
        }
        for (std::wstring p = ParentPath(d); !p.empty(); p = ParentPath(p)) {
            if (!listed(watched_, p) && !listed(ancestors_, p)) {
                ancestors_.push_back(p);
            }
        }
    }
    dirs.insert(dirs.end(), ancestors_.begin(), ancestors_.end());
    for (const auto& d : treeWatched_) {
        if (!listed(dirs, d)) {
            dirs.push_back(d);
        }
    }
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
// List
// =================================================================================================

void ExplorerWindow::InitList(HWND list) {
    ListView_SetExtendedListViewStyle(list, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP |
                                                LVS_EX_HEADERDRAGDROP);
    smallImages_ = GetShellImageList(SHIL_SMALL);
    ListView_SetImageList(list, smallImages_, LVSIL_SMALL);
    ListView_SetImageList(list, GetShellImageList(SHIL_EXTRALARGE), LVSIL_NORMAL);
    ListView_SetCallbackMask(list, LVIS_DROPHILITED | LVIS_CUT);
}

void ExplorerWindow::ApplyView(int paneIndex) {
    Pane& p = panes_[paneIndex];
    const FolderLook& look = p.Cur().look;
    const int size = look.view == ViewMode::Icons ? look.iconSize : look.view == ViewMode::Photos ? look.photoSize : 0;
    const int v = static_cast<int>(look.view) * 1000 + size;
    p.photos.SetRowHeight(Scale(look.photoSize));
    if (p.appliedView == v) {
        return;
    }
    if (look.view != ViewMode::Small) {
        ListView_SetImageList(p.list, smallImages_, LVSIL_SMALL);  // List and Details
    }
    switch (look.view) {
    case ViewMode::Icons:
        EnsureThumbList(paneIndex, Scale(size), LVSIL_NORMAL);
        ListView_SetView(p.list, LV_VIEW_ICON);
        ListView_SetIconSpacing(p.list, Scale(size) + TextScale(38), Scale(size) + TextScale(46));
        break;
    case ViewMode::Small:
        EnsureThumbList(paneIndex, Scale(kThumbSmall), LVSIL_SMALL);
        ListView_SetView(p.list, LV_VIEW_SMALLICON);
        break;
    case ViewMode::List:
        ListView_SetView(p.list, LV_VIEW_LIST);
        break;
    default:
        ListView_SetView(p.list, LV_VIEW_DETAILS);
        break;
    }
    p.appliedView = v;
    InvalidateRect(p.list, nullptr, TRUE);
    UpdatePhotos(paneIndex);
}

bool ExplorerWindow::ShowsColumn(const Tab& tab, int column) const {
    switch (column) {
    case kColLocation:
        return tab.searchMode;
    case kColDimensions:
    case kColDuration: {
        const ColumnShow show = column == kColDimensions ? tab.look.dimensions : tab.look.duration;
        // Music has a length but no size: a folder of songs gets the Length column only.
        const bool found = tab.hasMedia || (column == kColDuration && tab.hasAudio);
        return tab.archive.empty() && (show == ColumnShow::Always || (show == ColumnShow::Auto && found));
    }
    case kColCreated:
        return tab.archive.empty() && tab.look.created;
    case kColAttributes:
        return tab.archive.empty() && tab.look.attributes;
    default:
        return true;
    }
}

void ExplorerWindow::EnsureColumns(int paneIndex) {
    Pane& p = panes_[paneIndex];
    Tab& t = p.Cur();
    for (size_t i = p.columns.size(); i-- > 0;) {
        if (!ShowsColumn(t, p.columns[i])) {
            p.widths[p.columns[i]] = ListView_GetColumnWidth(p.list, static_cast<int>(i));
            ListView_DeleteColumn(p.list, static_cast<int>(i));
            p.columns.erase(p.columns.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    size_t at = 0;
    for (const ColumnDef& def : kColumns) {
        if (at < p.columns.size() && p.columns[at] == def.id) {
            ++at;
            continue;
        }
        if (!ShowsColumn(t, def.id)) {
            continue;
        }
        const auto width = p.widths.find(def.id);
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = def.format;
        col.pszText = const_cast<LPWSTR>(T(def.title));
        col.cx = width != p.widths.end() ? width->second : TextScale(def.width);
        ListView_InsertColumn(p.list, static_cast<int>(at), &col);
        p.columns.insert(p.columns.begin() + static_cast<std::ptrdiff_t>(at), def.id);
        ++at;
    }
    if (t.look.sortCol == kColLocation && !t.searchMode) {
        t.look.sortCol = kColName;
    }
}

// Right click on the header: which optional columns to show.
void ExplorerWindow::ShowColumnMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    auto add = [menu](S title, ColumnShow show, UINT first) {
        HMENU sub = CreatePopupMenu();
        const S texts[] = {S::ColumnAuto, S::ColumnShow, S::ColumnHide};
        for (UINT i = 0; i < 3; ++i) {
            AppendMenuW(sub, MF_STRING | (static_cast<UINT>(show) == i ? MF_CHECKED : 0), first + i, T(texts[i]));
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), T(title));
    };
    const FolderLook& look = ActiveTab().look;
    add(S::ColDimensions, look.dimensions, IDM_COL_DIM_AUTO);
    add(S::ColDuration, look.duration, IDM_COL_DUR_AUTO);
    AppendMenuW(menu, MF_STRING | (look.created ? MF_CHECKED : 0), IDM_COL_CREATED, T(S::ColCreated));
    AppendMenuW(menu, MF_STRING | (look.attributes ? MF_CHECKED : 0), IDM_COL_ATTRIBUTES, T(S::ColAttributes));
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr);
    DestroyMenu(menu);
}

void ExplorerWindow::SetColumnShow(int id) {
    FolderLook& look = ActiveTab().look;
    if (id < IDM_COL_DUR_AUTO) {
        look.dimensions = static_cast<ColumnShow>(id - IDM_COL_DIM_AUTO);
    } else {
        look.duration = static_cast<ColumnShow>(id - IDM_COL_DUR_AUTO);
    }
    LookChanged(ActiveTab());
    ApplyLook(activePane_);
}

void ExplorerWindow::ToggleColumn(int id) {
    Tab& t = ActiveTab();
    bool& show = id == IDM_COL_CREATED ? t.look.created : t.look.attributes;
    show = !show;
    if (!show && t.look.sortCol == (id == IDM_COL_CREATED ? kColCreated : kColAttributes)) {
        t.look.sortCol = kColName;
        t.look.sortAsc = true;
        ApplyFilterAndSort(activePane_, t, nullptr);
    }
    LookChanged(t);
    ApplyLook(activePane_);
}

// Reads what the media columns need and is not known yet. Nothing is read for hidden columns or in the other views.
void ExplorerWindow::StartMediaInfo(int paneIndex, Tab& tab) {
    if (tab.mediaCancel) {
        tab.mediaCancel->store(true);
        tab.mediaCancel.reset();
    }
    if (!IsDisplayed(paneIndex, tab) || tab.searching || tab.loading || !tab.archive.empty()) {
        return;
    }
    // Photos: the shapes. Details: the columns shown.
    const bool columns = ShowsColumn(tab, kColDimensions) || ShowsColumn(tab, kColDuration);
    if (tab.look.view != ViewMode::Photos && (tab.look.view != ViewMode::Details || !columns)) {
        return;
    }
    auto job = std::make_unique<MediaJob>();
    for (const auto& it : tab.allItems) {
        // Online-only files (OneDrive…) would be downloaded.
        constexpr DWORD kOnline = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN;
        if (it.isDir || (it.attributes & kOnline) || !HasMediaInfo(it.name) ||
            (tab.look.view == ViewMode::Photos && IsAudioFile(it.name))) {  // Photos: only the shapes count
            continue;
        }
        std::wstring key = MediaKey(it);
        if (!tab.media.count(key)) {
            job->files.emplace_back(it.path, std::move(key));
        }
    }
    if (job->files.empty()) {
        return;
    }
    tab.mediaGen = nextGen_++;
    tab.mediaCancel = std::make_shared<std::atomic<bool>>(false);
    job->hwnd = hwnd_;
    job->tabId = tab.id;
    job->gen = tab.mediaGen;
    job->cancel = tab.mediaCancel;
    if (StartThread(MediaThread, job.get())) {
        job.release();
    }
}

void ExplorerWindow::OnMediaInfo(LPARAM lParam) {
    std::unique_ptr<MediaResult> r(reinterpret_cast<MediaResult*>(lParam));
    int paneIndex = 0;
    Tab* t = nullptr;
    if (!r || !FindTab(r->tabId, &paneIndex, &t) || t->mediaGen != r->gen) {
        return;
    }
    for (auto& [key, info] : r->values) {
        t->media[key] = info;
    }
    ApplyMediaInfo(t->media, t->allItems);
    if (r->last && (t->look.sortCol == kColDimensions || t->look.sortCol == kColDuration)) {
        ApplyFilterAndSort(paneIndex, *t, nullptr);  // once, at the end: the list does not move while reading
        return;
    }
    ApplyMediaInfo(t->media, t->viewItems);
    if (IsDisplayed(paneIndex, *t)) {
        RedrawList(paneIndex);
        panes_[paneIndex].photos.ReloadSoon();  // the shapes are known now
    }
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
        if (i < static_cast<int>(p.columns.size()) && p.columns[static_cast<size_t>(i)] == t.look.sortCol) {
            hdi.fmt |= t.look.sortAsc ? HDF_SORTUP : HDF_SORTDOWN;
        }
        Header_SetItem(header, i, &hdi);
    }
}

void ExplorerWindow::ApplyFilterAndSort(int paneIndex, Tab& tab, const SelState* restore) {
    const bool displayed = IsDisplayed(paneIndex, tab);
    SelState captured;
    if (displayed && !restore) {
        captured = CaptureSelection(paneIndex);  // before rebuilding viewItems (indices)
    }
    const bool filtering = !tab.searchMode && !tab.filter.empty();
    const NameMatcher matcher(filtering ? tab.filter : std::wstring(), regex_);
    if (!tab.searchMode) {
        tab.filterError = matcher.Error();
    }
    FillSortKeys(tab.allItems);
    std::vector<const FileItem*> rows;
    rows.reserve(tab.allItems.size());
    for (const auto& item : tab.allItems) {
        if (!filtering || matcher.Match(item.name.c_str(), item.isDir, item.size, &item.modified)) {
            rows.push_back(&item);
        }
    }
    SortRows(rows, tab.look.sortCol, tab.look.sortAsc);
    tab.viewItems.clear();
    tab.viewItems.reserve(rows.size());
    for (const FileItem* item : rows) {
        tab.viewItems.push_back(*item);
    }
    ComputeCounts(tab);
    if (displayed) {
        ReloadListView(paneIndex, restore ? restore : &captured);
        if (paneIndex == activePane_) {
            UpdateStatus();
        }
    }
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
        p.photos.EnsureVisible(focusIdx >= 0 ? focusIdx : 0);
    }
    if (state.editFocused && focusIdx >= 0) {
        SetFocus(p.list);
        EditItemName(paneIndex, focusIdx);
    }
}

void ExplorerWindow::ReloadListView(int paneIndex, const SelState* restore) {
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    CancelPendingThumbs(paneIndex);  // thumbnails that are still useful will be requested again when displayed
    SendMessageW(p.list, WM_SETREDRAW, FALSE, 0);
    // Virtual list: the ListView remembers the selection by index, so it must be cleared
    // before changing the content, then restored by path.
    ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(p.list, static_cast<int>(t.viewItems.size()), LVSICF_NOSCROLL);
    UpdatePhotos(paneIndex);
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
    p.photos.Invalidate();
}

void ExplorerWindow::UpdateStatus() {
    if (panes_[activePane_].tabList.empty()) {
        return;
    }
    Pane& p = ActivePane();
    const Tab& t = p.Cur();
    std::wstring left;
    std::wstring right;
    if (t.navPending && !t.navTarget.empty()) {
        left = Fmt(S::StatusOpeningFmt, t.navTarget.c_str());
    } else if (t.navPending || (t.loading && t.allItems.empty())) {
        left = T(S::Loading);
    } else if (t.error && !t.searchMode) {
        left = ErrorText(t.error);
    } else {
        left = Fmt(S::StatusItemsFmt, t.dirCount + t.fileCount, t.dirCount, t.fileCount, FormatSize(t.totalBytes).c_str());
        const auto sel = SelectedIndices(activePane_);
        if (!sel.empty()) {
            std::uint64_t bytes = 0;
            for (int i : sel) {
                const FileItem& it = t.viewItems[static_cast<size_t>(i)];
                if (!it.isDir || it.dirSizeState >= 2) {  // folders: only if their size has been computed
                    bytes += it.size;
                }
            }
            left += Fmt(S::StatusSelectedFmt, sel.size());
            if (bytes > 0) {
                left += L"  (" + FormatSize(bytes) + L")";
            }
        }
    }
    if (!t.filterError.empty()) {
        right = t.filterError;  // invalid regex: takes priority, including on a search tab
    } else if (t.searchMode) {
        if (t.searching) {
            right = Fmt(S::StatusSearchingFmt, t.searchQuery.c_str(), static_cast<unsigned long long>(t.searchFound),
                        static_cast<unsigned long long>(t.searchDirs));
        } else {
            right = Fmt(S::StatusSearchDoneFmt, static_cast<unsigned long long>(t.searchFound), t.searchQuery.c_str(),
                        static_cast<unsigned long long>(t.searchDirs), t.searchTruncated ? T(S::StatusLimitReached) : L"");
        }
    } else if (!t.filter.empty()) {
        right = Fmt(regex_ ? S::StatusFilterRegexFmt : S::StatusFilterFmt, t.filter.c_str());
    } else if (!t.archiveNote.empty()) {
        right = t.archiveNote;
    } else if (t.hasSpace && t.diskBytes > 0) {
        right = Fmt(S::StatusFreeFmt, FormatSize(t.freeBytes).c_str(), FormatSize(t.diskBytes).c_str());
    }
    if (RunningOps() > 0) {
        const int n = RunningOps();
        right = Fmt(n > 1 ? S::OpsRunningManyFmt : S::OpsRunningOneFmt, n) + (right.empty() ? L"" : L"   —   ") + right;
    }
    if (!photoHover_.empty()) {
        left += L"   —   " + photoHover_;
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
    UpdateQuickView();
    if (!previewVisible_) {
        return;
    }
    const auto idx = SelectedIndices(activePane_);
    const Tab& t = ActiveTab();
    HWND focus = GetFocus();
    if (idx.size() == 1 && t.archive.empty()) {
        const FileItem& it = t.viewItems[static_cast<size_t>(idx[0])];
        preview_.ShowPath(it.path, it.isDir);
    } else {
        preview_.Clear();
    }
    // Some preview handlers take the focus: give it back to the list.
    if (focus && GetFocus() != focus && IsWindow(focus)) {
        SetFocus(focus);
    }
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
    SetTimer(hwnd_, kTimerWatches, 10, nullptr);  // the tree's folders are followed only while it is shown
    InvalidateRect(btnTree_, nullptr, FALSE);
    UpdateMenuChecks();
}

// =================================================================================================
// Thumbnails
// =================================================================================================

bool ExplorerWindow::UsesThumbnails(int paneIndex) const {
    const Pane& p = panes_[paneIndex];
    if (p.tabList.empty() || !p.thumbList) {
        return false;
    }
    const ViewMode v = p.tabList[static_cast<size_t>(p.active)]->look.view;
    return v == ViewMode::Icons || v == ViewMode::Small;
}

void ExplorerWindow::EnsureThumbList(int paneIndex, int size, int listKind) {
    Pane& p = panes_[paneIndex];
    if (p.thumbList && p.thumbSize == size) {
        ListView_SetImageList(p.list, p.thumbList, listKind);
        return;
    }
    // The list must not keep the images about to be destroyed under the other kind.
    ListView_SetImageList(p.list, GetShellImageList(SHIL_EXTRALARGE), LVSIL_NORMAL);
    ListView_SetImageList(p.list, smallImages_, LVSIL_SMALL);
    HIMAGELIST old = p.thumbList;
    p.thumbList = ImageList_Create(size, size, ILC_COLOR32, 64, 64);
    p.thumbSize = size;
    ListView_SetImageList(p.list, p.thumbList, listKind);
    if (old) {
        ImageList_Destroy(old);  // LVS_SHAREIMAGELISTS: we are responsible for destroying it
    }
    thumbs_.Cancel(paneIndex);
    p.iconMap.clear();
    p.thumbMap.clear();
    ++p.thumbEpoch;  // in-flight results for the old size will be ignored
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
    p.photos.ForgetPending();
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
    // Copies the system icon at the cell size, from the first list that is large enough.
    HIMAGELIST src = nullptr;
    for (int kind : {SHIL_LARGE, SHIL_EXTRALARGE, SHIL_JUMBO}) {
        int w = 0;
        int h = 0;
        src = GetShellImageList(kind);
        if (ImageList_GetIconSize(src, &w, &h) && w >= p.thumbSize) {
            break;
        }
    }
    int index = -1;
    if (HICON icon = ImageList_GetIcon(src, systemIndex, ILD_TRANSPARENT)) {
        index = ImageList_AddIcon(p.thumbList, icon);
        DestroyIcon(icon);
    }
    p.iconMap[systemIndex] = index;
    return index;
}

bool ExplorerWindow::OnFixedDrive(const std::wstring& path) const {
    if (path.size() < 3 || path[1] != L':') {
        return false;
    }
    const wchar_t root[] = {path[0], L':', L'\\', L'\0'};
    return GetDriveTypeW(root) == DRIVE_FIXED;  // answered without access to the drive
}

int ExplorerWindow::ImageFor(int paneIndex, const FileItem& item) {
    Pane& p = panes_[paneIndex];
    const size_t imageBytes = static_cast<size_t>(p.thumbSize) * static_cast<size_t>(p.thumbSize) * 4;
    if (static_cast<size_t>(ImageList_GetImageCount(p.thumbList)) > std::max<size_t>(300, kMaxThumbBytes / imageBytes)) {
        ResetThumbs(paneIndex);  // caps memory on very large folders
    }
    // Folders: the pictures they contain, on this computer's drives only. Inside an archive: its pictures only, read
    // by the archive reader.
    const std::wstring& archive = p.Cur().archive;
    const bool folder = item.isDir && archive.empty() && p.Cur().look.view == ViewMode::Icons && OnFixedDrive(item.path);
    if (archive.empty() ? !item.isDir || folder : !item.isDir && IsPictureFile(item.name)) {
        std::wstring key = MediaKey(item);
        const auto found = p.thumbMap.find(key);
        if (found == p.thumbMap.end()) {
            ThumbRequest req;
            req.pane = paneIndex;
            req.epoch = p.thumbEpoch;
            req.path = item.path;
            req.archive = archive;
            req.size = p.thumbSize;
            req.isDir = item.isDir;
            // OneDrive & co. files not present locally: cached thumbnail only,
            // otherwise generating the thumbnail would download the file.
            req.cacheOnly = (item.attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
                                                FILE_ATTRIBUTE_RECALL_ON_OPEN)) != 0;
            req.key = key;
            p.thumbMap.emplace(std::move(key), -2);
            thumbs_.Request(std::move(req));
        } else if (found->second >= 0) {
            return found->second;
        }
    }
    return IconFor(paneIndex, SystemIcon(item));
}

int ExplorerWindow::SystemIcon(const FileItem& item) {
    if (!item.ownIcon) {
        return item.iconIndex;
    }
    std::wstring key = MediaKey(item);
    const auto found = fileIcons_.find(key);
    if (found != fileIcons_.end()) {
        return found->second >= 0 ? found->second : item.iconIndex;
    }
    if (fileIcons_.size() >= kMaxFileIcons) {
        fileIcons_.clear();  // the visible ones are read again
    }
    fileIcons_.emplace(key, -2);
    icons_.Request({item.path, std::move(key)});
    return item.iconIndex;
}

// The real icon of a tree item, read by the icon threads (OnIconDone).
void ExplorerWindow::RequestTreeIcon(HTREEITEM item, const std::wstring& path) {
    const TreeNode* node = NodeOf(tree_, item);
    if (!node) {
        return;
    }
    std::wstring key = L"tree|" + std::to_wstring(node->id);
    treeIcons_[key] = node->id;
    icons_.Request({path, std::move(key)});
}

void ExplorerWindow::OnIconDone(LPARAM lParam) {
    const std::unique_ptr<IconResult> r(reinterpret_cast<IconResult*>(lParam));
    if (!r) {
        return;
    }
    if (const auto tree = treeIcons_.find(r->key); tree != treeIcons_.end()) {
        const auto item = treeItems_.find(tree->second);
        treeIcons_.erase(tree);
        if (item != treeItems_.end() && r->icon >= 0) {  // the item may be gone; dropped: keeps the folder icon
            TVITEMW tv{};
            tv.mask = TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_HANDLE;
            tv.hItem = item->second;
            tv.iImage = r->icon;
            tv.iSelectedImage = r->icon;
            TreeView_SetItem(tree_, &tv);
        }
        return;
    }
    const auto found = fileIcons_.find(r->key);
    if (found == fileIcons_.end()) {
        return;
    }
    if (r->dropped) {
        fileIcons_.erase(found);
        RedrawImagesSoon();  // asks again if the file is still on screen
        return;
    }
    found->second = r->icon;
    if (r->icon >= 0) {
        RedrawImagesSoon();
    }
}

void ExplorerWindow::RedrawImagesSoon() {
    if (!thumbRedrawPending_) {
        thumbRedrawPending_ = true;
        SetTimer(hwnd_, kTimerThumbRedraw, 50, nullptr);  // coalesces the redraws
    }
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
    if (r->natural) {
        p.photos.OnThumb(*r);
        return;
    }
    if (r->epoch != p.thumbEpoch || !p.thumbList) {
        if (r->bitmap) {
            DeleteObject(r->bitmap);
        }
        return;
    }
    if (r->dropped) {
        p.thumbMap.erase(r->key);  // will be requested again if the item becomes visible again
        return;
    }
    const auto found = p.thumbMap.find(r->key);
    if (found == p.thumbMap.end()) {
        if (r->bitmap) {
            DeleteObject(r->bitmap);  // cancelled in the meantime
        }
        return;
    }
    if (r->bitmap) {
        found->second = ImageList_Add(p.thumbList, r->bitmap, nullptr);
        DeleteObject(r->bitmap);
        RedrawImagesSoon();
    } else {
        found->second = -1;  // no thumbnail for this type: icon
    }
}

// =================================================================================================
// Search
// =================================================================================================

void ExplorerWindow::OnSearchTextChanged() {
    Tab& t = ActiveTab();
    t.filter = WindowText(search_);
    KillTimer(hwnd_, kTimerSearch);
    if (recursive_ && t.archive.empty()) {  // inside an archive: filter only
        if (t.filter.empty()) {
            if (t.searchMode) {
                ExitSearch(activePane_, t);
            } else {
                ApplyFilterAndSort(activePane_, t, nullptr);
            }
        } else {
            SetTimer(hwnd_, kTimerSearch, 400, nullptr);  // waits until typing stops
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
    if (tab.path.empty() || !tab.archive.empty()) {
        return;
    }
    {
        const NameMatcher check(query, regex_);
        if (!check.Valid()) {
            // Invalid regex: nothing is started, the error is shown in the status bar.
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
            // Appended at the end of the list without re-sorting during the search (the selection stays stable).
            ListView_SetItemCountEx(panes_[paneIndex].list, static_cast<int>(t->viewItems.size()),
                                    LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
            UpdatePhotos(paneIndex);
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
    t->hasMedia = std::any_of(t->allItems.begin(), t->allItems.end(),
                              [](const FileItem& f) { return !f.isDir && IsMediaFile(f.name); });
    t->hasAudio = std::any_of(t->allItems.begin(), t->allItems.end(),
                              [](const FileItem& f) { return !f.isDir && IsAudioFile(f.name); });
    if (IsDisplayed(paneIndex, *t)) {
        EnsureColumns(paneIndex);
        UpdateSortHeader(paneIndex);
    }
    ApplyMediaInfo(t->media, t->allItems);
    ApplyFilterAndSort(paneIndex, *t, nullptr);
    StartMediaInfo(paneIndex, *t);
    if (paneIndex == activePane_) {
        UpdateStatus();
    }
}

void ExplorerWindow::UpdateSearchCue() {
    SendMessageW(address_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(T(S::CuePath)));
    const S cue = recursive_ ? (regex_ ? S::CueSearchRegex : S::CueSearch) : (regex_ ? S::CueFilterRegex : S::CueFilter);
    SendMessageW(search_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(T(cue)));
}

void ExplorerWindow::SetRecursive(bool on) {
    recursive_ = on;
    Button_SetCheck(chkRecursive_, on ? BST_CHECKED : BST_UNCHECKED);
    InvalidateRect(chkRecursive_, nullptr, FALSE);
    UpdateSearchCue();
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
    // Reapplies the filter or restarts the search with the new syntax.
    const bool searching = ActiveTab().searchMode;
    SetRecursive(recursive_);  // updates the cue banner; restarts the search if needed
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
// Tree
// =================================================================================================

void ExplorerWindow::InitTree() {
    TreeView_SetImageList(tree_, GetShellImageList(SHIL_SMALL), TVSIL_NORMAL);
    int pcIcon = 0;
    SHSTOCKICONINFO sii{};
    sii.cbSize = sizeof(sii);
    if (SUCCEEDED(SHGetStockIconInfo(SIID_DESKTOPPC, SHGSI_SYSICONINDEX | SHGSI_SMALLICON, &sii))) {
        pcIcon = sii.iSysImageIndex;
    }
    // Folder icons for now: the real ones are read in the background (a redirected folder on a
    // share can take long to answer).
    const std::wstring profile = KnownFolder(FOLDERID_Profile);
    const int folderIcon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    HTREEITEM fav =
        AddTreeItem(TVI_ROOT, T(S::TreeFavorites), L"", true, kTreeFavorites, profile.empty() ? pcIcon : folderIcon);
    if (!profile.empty()) {
        RequestTreeIcon(fav, profile);
    }
    HTREEITEM pc = AddTreeItem(TVI_ROOT, T(S::TreeThisPC), L"", true, kTreeThisPC, pcIcon);
    TreeView_Expand(tree_, fav, TVE_EXPAND);
    ReloadFavorites();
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
    ins.item.cChildren = hasChildren ? 1 : 0;  // populated on expansion (TVN_ITEMEXPANDING)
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
        for (const auto& f : kFavorites) {
            const std::wstring p = KnownFolder(*f.id);
            if (!p.empty()) {
                RequestTreeIcon(AddTreeItem(item, T(f.name), p, true, kTreeFolder, folderIcon), p);
                ++added;
            }
        }
    } else if (node->kind == kTreeThisPC) {
        // Drive list obtained in the background (QueryDrives); updated by UpdateTreeDrives.
        for (const auto& d : drives_) {
            AddTreeItem(item, d.label, d.root, true, kTreeFolder, d.icon);
            ++added;
        }
        if (added == 0) {
            return;  // list not received yet: keep the expand button
        }
    } else if (node->kind == kTreeFolder) {
        // Subfolders enumerated in the background (slow network drive, sleeping disk…):
        // "Loading…" meanwhile, replaced in OnTreeChildren.
        if (!ReadSubfolders(node->path, WM_TREE_CHILDREN, node->id)) {
            node->populated = false;
            return;
        }
        node->loading = true;
        AddTreeItem(item, T(S::Loading), L"", false, kTreeLoading, folderIcon);
        return;
    }
    if (added == 0) {
        // No expand button on a folder without subfolders.
        TVITEMW tv{};
        tv.mask = TVIF_CHILDREN | TVIF_HANDLE;
        tv.hItem = item;
        tv.cChildren = 0;
        TreeView_SetItem(tree_, &tv);
    }
}

bool ExplorerWindow::ReadSubfolders(const std::wstring& path, UINT message, std::uint64_t id) {
    auto job = std::make_unique<TreeJob>();
    job->hwnd = hwnd_;
    job->message = message;
    job->nodeId = id;
    job->path = path;
    job->showHidden = showHidden_;
    if (!StartThread(TreeThread, job.get())) {
        return false;
    }
    job.release();
    return true;
}

void ExplorerWindow::OnTreeChildren(LPARAM lParam) {
    std::unique_ptr<TreeResult> r(reinterpret_cast<TreeResult*>(lParam));
    if (!r) {
        return;
    }
    const auto found = treeItems_.find(r->nodeId);
    if (found == treeItems_.end()) {
        return;  // node deleted in the meantime (drive removed…)
    }
    const HTREEITEM item = found->second;
    TreeNode* node = NodeOf(tree_, item);
    if (!node || node->id != r->nodeId || (!node->loading && !node->refreshing)) {
        return;
    }
    if (!node->loading) {
        node->refreshing = false;
        MergeTreeChildren(item, r->dirs);
        return;
    }
    node->loading = false;
    node->refreshing = false;  // this first answer is as recent
    static const int folderIcon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    ignoreTreeSel_ = true;  // removing "Loading…" must not trigger a navigation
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
        // No expand button on a folder without subfolders.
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
        SyncTreeToPath(target);  // continues descending toward the current folder
    }
}

// Subfolders read again: those that disappeared are removed, new ones inserted in their place. Those that remain
// keep their state (expanded, their own subfolders).
void ExplorerWindow::MergeTreeChildren(HTREEITEM item, const std::vector<std::pair<std::wstring, std::wstring>>& dirs) {
    static const int folderIcon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    std::vector<HTREEITEM> old;
    for (HTREEITEM c = TreeView_GetChild(tree_, item); c; c = TreeView_GetNextSibling(tree_, c)) {
        old.push_back(c);
    }
    std::vector<bool> kept(old.size(), false);
    bool changed = false;
    ignoreTreeSel_ = true;  // removing the selected folder must not trigger a navigation
    SendMessageW(tree_, WM_SETREDRAW, FALSE, 0);
    HTREEITEM after = TVI_FIRST;
    for (const auto& [name, path] : dirs) {
        HTREEITEM found = nullptr;
        for (size_t i = 0; i < old.size() && !found; ++i) {
            const TreeNode* n = kept[i] ? nullptr : NodeOf(tree_, old[i]);
            if (n && n->kind == kTreeFolder && EqualsPath(n->path, path)) {
                found = old[i];
                kept[i] = true;
            }
        }
        if (found) {
            TVITEMW tv{};  // a change of case only keeps the same path
            tv.mask = TVIF_TEXT | TVIF_HANDLE;
            tv.hItem = found;
            tv.pszText = const_cast<LPWSTR>(name.c_str());
            TreeView_SetItem(tree_, &tv);
            after = found;
        } else if (HTREEITEM added = AddTreeItem(item, name, path, true, kTreeFolder, folderIcon, after)) {
            after = added;
            changed = true;
        }
    }
    const HTREEITEM selected = TreeView_GetSelection(tree_);
    bool lostSelection = false;
    for (size_t i = 0; i < old.size(); ++i) {
        if (kept[i]) {
            continue;
        }
        for (HTREEITEM s = selected; s; s = TreeView_GetParent(tree_, s)) {
            if (s == old[i]) {
                lostSelection = true;
            }
        }
        TreeView_DeleteItem(tree_, old[i]);
        changed = true;
    }
    TVITEMW tv{};
    tv.mask = TVIF_CHILDREN | TVIF_HANDLE;
    tv.hItem = item;
    tv.cChildren = dirs.empty() ? 0 : 1;
    TreeView_SetItem(tree_, &tv);
    if (lostSelection) {
        TreeView_SelectItem(tree_, item);
    }
    SendMessageW(tree_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(tree_, nullptr, TRUE);
    ignoreTreeSel_ = false;
    if (changed) {
        SetTimer(hwnd_, kTimerWatches, 10, nullptr);
    }
}

void ExplorerWindow::RefreshTreeNode(HTREEITEM item) {
    TreeNode* node = NodeOf(tree_, item);
    if (!node || node->kind != kTreeFolder || !node->populated || node->loading || node->refreshing) {
        return;
    }
    node->refreshing = ReadSubfolders(node->path, WM_TREE_CHILDREN, node->id);
}

// Notes the tree folder whose subfolders a change concerns. The folders are read again together, a little later.
void ExplorerWindow::NoteTreeChange(LONG event, const std::wstring& path) {
    if (!treeVisible_ || treeWatched_.empty() || path.empty()) {
        return;
    }
    std::wstring dir;
    if (event & SHCNE_UPDATEDIR) {
        dir = path;  // its content changed, without details
    } else if (event & (SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEFOLDER)) {
        dir = ParentPath(path);
    } else if (event & (SHCNE_CREATE | SHCNE_DELETE | SHCNE_RENAMEITEM)) {
        // Sometimes reported for a folder too: one that exists now, or one the tree shows.
        const std::wstring parent = ParentPath(path);
        const auto watched = [&](const std::wstring& d) {
            return std::any_of(treeWatched_.begin(), treeWatched_.end(), [&](const std::wstring& w) { return EqualsPath(w, d); });
        };
        if (watched(parent)) {
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if ((attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) || TreeShows(path)) {
                dir = parent;
            }
        }
    }
    if (dir.empty() || !std::any_of(treeWatched_.begin(), treeWatched_.end(),
                                    [&](const std::wstring& w) { return EqualsPath(w, dir); })) {
        return;
    }
    if (!std::any_of(treeRefreshDirs_.begin(), treeRefreshDirs_.end(),
                     [&](const std::wstring& d) { return EqualsPath(d, dir); })) {
        treeRefreshDirs_.push_back(dir);
    }
    if (treeRefreshDirs_.size() == 1) {
        // Not re-armed on every event: changes that never stop must not postpone the refresh forever.
        SetTimer(hwnd_, kTimerTreeRefresh, 200, nullptr);
    }
}

void ExplorerWindow::RefreshTreeFolders() {
    std::vector<std::wstring> dirs;
    dirs.swap(treeRefreshDirs_);
    std::vector<HTREEITEM> items;
    for (const auto& [id, item] : treeItems_) {
        const TreeNode* n = NodeOf(tree_, item);
        if (n && n->kind == kTreeFolder && n->populated &&
            std::any_of(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return EqualsPath(d, n->path); })) {
            items.push_back(item);  // the same folder can appear twice (favorites)
        }
    }
    for (HTREEITEM item : items) {
        RefreshTreeNode(item);
    }
}

bool ExplorerWindow::TreeShows(const std::wstring& path) const {
    return std::any_of(treeItems_.begin(), treeItems_.end(), [&](const auto& entry) {
        const TreeNode* n = NodeOf(tree_, entry.second);
        return n && n->kind == kTreeFolder && EqualsPath(n->path, path);
    });
}

// Expanded folders of the tree whose subfolders are shown, on the local disks (a network folder would cost one more
// request each).
std::vector<std::wstring> ExplorerWindow::TreeWatchDirs() const {
    std::vector<std::wstring> dirs;
    if (!treeVisible_) {
        return dirs;
    }
    for (const auto& [id, item] : treeItems_) {
        const TreeNode* n = NodeOf(tree_, item);
        if (!n || n->kind != kTreeFolder || !n->populated || n->path.empty() ||
            !(TreeView_GetItemState(tree_, item, TVIS_EXPANDED) & TVIS_EXPANDED)) {
            continue;
        }
        if (!std::any_of(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return EqualsPath(d, n->path); }) &&
            ListsWithAnswer(n->path)) {
            dirs.push_back(n->path);
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) { return Lower(a) < Lower(b); });
    if (dirs.size() > kMaxTreeWatches) {
        dirs.resize(kMaxTreeWatches);
    }
    return dirs;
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

// Selects the current folder in the tree by expanding its parents. Levels that are not
// loaded yet are loaded in the background: the descent resumes on each answer (OnTreeChildren).
void ExplorerWindow::SyncTreeToPath(const std::wstring& target) {
    // The tree only shows real folders: inside an archive, the folder that holds it.
    const Tab& shown = ActiveTab();
    const std::wstring path = !shown.archive.empty() && EqualsPath(target, shown.path) ? ParentPath(shown.archive) : target;
    if (!treeVisible_) {
        treeSyncTarget_.clear();
        return;  // synchronized when the tree is shown again (avoids enumerating for nothing)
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
                waiting = true;  // resumed in OnTreeChildren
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
        TreeView_SelectItem(tree_, nullptr);  // no stale selection while loading
    } else {
        treeSyncTarget_.clear();
        if (cur) {
            TreeView_SelectItem(tree_, cur);
            TreeView_EnsureVisible(tree_, cur);
        } else {
            TreeView_SelectItem(tree_, nullptr);  // no stale selection in the tree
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
        } else if (t.archive.empty() && _wcsicmp(PathFindExtensionW(it.path.c_str()), L".lnk") == 0) {
            // Shortcut: its target (possibly on the network) is checked in the background; a folder
            // opens here, any other shortcut is launched normally.
            Navigate(activePane_, it.path, true);
        } else if (!t.archive.empty()) {
            OpenFromArchive(t, it.path);
        } else if (IsArchiveName(it.path)) {
            Navigate(activePane_, it.path, true);  // browsed like a folder, if 7-Zip is installed or not needed
        } else if (!RunScript(it.path)) {
            OpenPath(it.path, false);
        }
        return;
    }
    // Multiple selection: folders in new tabs, files with their application.
    std::vector<FileItem> items;
    for (int i : idx) {
        items.push_back(t.viewItems[static_cast<size_t>(i)]);
    }
    if (items.size() > kMaxOpenAtOnce &&
        MessageBoxW(hwnd_, Fmt(S::OpenManyFmt, items.size()).c_str(), L"Native Explorer",
                    MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }
    const int pane = activePane_;
    const std::uint64_t tabId = t.id;
    const bool sevenZip = !DetectTools().sevenZipDll.empty();
    for (const auto& it : items) {
        int from = 0;
        Tab* source = nullptr;
        if (it.isDir) {
            NewTab(pane, it.path, false);
        } else if (FindTab(tabId, &from, &source) && !source->archive.empty()) {
            OpenFromArchive(*source, it.path);
        } else if (IsArchiveName(it.path) && (sevenZip || !NeedsSevenZip(it.path))) {
            NewTab(pane, it.path, false);
        } else if (!RunScript(it.path)) {
            OpenPath(it.path, false);
        }
    }
}

void ExplorerWindow::RenameSelection() {
    if (BlockedInArchive(ActiveTab())) {
        return;
    }
    const auto idx = SelectedIndices(activePane_);
    if (idx.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    if (idx.size() > 1) {
        std::vector<RenameEntry> entries;  // in the order of the list: the numbers follow it
        for (int i : idx) {
            const FileItem& it = ActiveTab().viewItems[static_cast<size_t>(i)];
            entries.push_back({it.path, it.isDir, it.modified});
        }
        ShowRenameWindow(hwnd_, instance_, std::move(entries), font_, *pal_);
        return;
    }
    SetFocus(ActivePane().list);
    EditItemName(activePane_, idx[0]);
}

void ExplorerWindow::DeleteSelection(bool permanent) {
    // The shortcuts used to act on the list's selection even when the focus was in
    // the tree (Del in the tree deleted the files selected on the right).
    if (!ListHasFocus()) {
        MessageBeep(MB_OK);
        return;
    }
    const auto paths = SelectedPaths(activePane_);
    if (paths.empty() || BlockedInArchive(ActiveTab())) {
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
        if (BlockedInArchive(ActiveTab())) {
            return;
        }
        paths = SelectedPaths(activePane_);
    }
    if (!paths.empty()) {
        CopyPathsToClipboard(hwnd_, paths, cut);
    }
}

void ExplorerWindow::Paste() {
    Tab& t = ActiveTab();
    if (BlockedInArchive(t)) {
        return;
    }
    if (t.searchMode || t.path.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    PasteInto(t.path);
}

void ExplorerWindow::NewFolder() {
    Tab& t = ActiveTab();
    if (BlockedInArchive(t)) {
        return;
    }
    if (t.searchMode || t.path.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    std::wstring created;
    if (!CreateNewFolder(t.path, &created)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    // Selects the new folder and starts renaming it as soon as it appears.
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
    if (BlockedInArchive(dst) || (move && BlockedInArchive(ActiveTab()))) {
        return;
    }
    if (!ActiveTab().archive.empty()) {
        ExtractFromView(activePane_, dst.path);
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
    if (paths.empty() || BlockedInArchive(panes_[paneIndex].Cur())) {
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
    if (paneIndex == kTreeDropPane) {
        return TreeDropDirectory(screenPt);
    }
    Pane& p = panes_[paneIndex];
    const Tab& t = p.Cur();
    if (!t.archive.empty()) {
        SetDropHighlight(paneIndex, -1);
        return {};  // read-only: the drop is refused
    }
    POINT cp = screenPt;
    ScreenToClient(p.list, &cp);
    const int idx = HitItem(paneIndex, cp);
    std::wstring dir;
    int highlight = -1;
    if (idx >= 0 && idx < static_cast<int>(t.viewItems.size())) {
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
    // Dropping into the drag's source folder: nothing to do.
    if (highlight < 0 && dragSourcePane_ >= 0 && !dragSourceDir_.empty() && EqualsPath(dir, dragSourceDir_)) {
        dir.clear();
    }
    // A folder cannot be dropped into itself or into one of its subfolders.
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
    if (paneIndex == kTreeDropPane) {
        TreeView_SelectDropTarget(tree_, nullptr);
        treeDropItem_ = nullptr;
        return;
    }
    SetDropHighlight(paneIndex, -1);
}

// Folder of the tree under the pointer. As in Windows Explorer, a closed folder opens when the pointer stays on it,
// and the tree scrolls when the pointer is near its top or bottom edge.
std::wstring ExplorerWindow::TreeDropDirectory(POINT screenPt) {
    POINT cp = screenPt;
    ScreenToClient(tree_, &cp);
    const ULONGLONG now = GetTickCount64();
    RECT rc{};
    GetClientRect(tree_, &rc);
    const int edge = std::max(8, TreeView_GetItemHeight(tree_));
    if ((cp.y < edge || cp.y >= rc.bottom - edge) && now - treeDropScrolled_ >= 120) {
        treeDropScrolled_ = now;
        TreeView_SelectDropTarget(tree_, nullptr);  // not drawn at its old place while scrolling
        SendMessageW(tree_, WM_VSCROLL, cp.y < edge ? SB_LINEUP : SB_LINEDOWN, 0);
    }
    TVHITTESTINFO hit{};
    hit.pt = cp;
    HTREEITEM item = TreeView_HitTest(tree_, &hit);
    if (!(hit.flags & (TVHT_ONITEM | TVHT_ONITEMBUTTON | TVHT_ONITEMINDENT | TVHT_ONITEMRIGHT))) {
        item = nullptr;
    }
    if (item != treeDropItem_) {
        treeDropItem_ = item;
        treeDropSince_ = now;
    } else if (item && now - treeDropSince_ >= 700) {
        treeDropSince_ = now;
        if (!(TreeView_GetItemState(tree_, item, TVIS_EXPANDED) & TVIS_EXPANDED)) {
            TreeView_Expand(tree_, item, TVE_EXPAND);
        }
    }
    const TreeNode* node = item ? NodeOf(tree_, item) : nullptr;
    std::wstring dir = node && node->kind == kTreeFolder ? node->path : std::wstring();
    // Nothing to do in the drag's own folder; a folder cannot go into itself or one of its subfolders.
    if (!dir.empty() && !dragSourceDir_.empty() && dragSourcePane_ >= 0 && EqualsPath(dir, dragSourceDir_)) {
        dir.clear();
    }
    for (const auto& d : dragPaths_) {
        if (!dir.empty() && IsSameOrInside(d, dir)) {
            dir.clear();
        }
    }
    TreeView_SelectDropTarget(tree_, dir.empty() ? nullptr : item);
    return dir;
}

void ExplorerWindow::DropCompleted(int /*paneIndex*/) {
    if (!autoRefreshPending_) {
        autoRefreshPending_ = true;
        SetTimer(hwnd_, kTimerAutoRefresh, 300, nullptr);
    }
}

// =================================================================================================
// Background file operations
// =================================================================================================

namespace {

std::wstring PathKey(const std::wstring& path) {
    return Lower(StripTrailingSlash(path));
}

}  // namespace

bool ExplorerWindow::StartFileOp(FileOpRequest request) {
    if (request.kind == FileOpKind::Copy || request.kind == FileOpKind::Move) {
        if (request.destDir.empty() || FilterSources(request.kind, request.sources, request.destDir).empty()) {
            MessageBeep(MB_OK);  // nothing to do (move into the same folder, folder into itself)
            return false;
        }
    }
    if (request.sources.empty() && request.items.empty()) {
        return false;
    }
    if (!fileOps_.Start(hwnd_, std::move(request))) {
        MessageBoxW(hwnd_, T(S::OpStartFailed), L"Native Explorer",
                    MB_ICONERROR | MB_OK);
        return false;
    }
    UpdateOpsState();
    return true;
}

void ExplorerWindow::UpdateOpsState() {
    // Windows warns the user instead of cutting a running copy short at shutdown.
    if (RunningOps() > 0) {
        ShutdownBlockReasonCreate(hwnd_, T(S::ShutdownReason));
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

        // Cut/paste: empty the clipboard only if it still holds what was pasted.
        if (req.kind == FileOpKind::Move && req.clipboardSeq != 0 && ok &&
            GetClipboardSequenceNumber() == req.clipboardSeq && OpenClipboard(hwnd_)) {
            EmptyClipboard();
            CloseClipboard();
        }

        if (!req.isUndo && r->undo.type != UndoType::None && !r->undo.items.empty()) {
            PushUndo(std::move(r->undo));
        }
        if (r->undoRemoved.type != UndoType::None) {
            PushUndo(std::move(r->undoRemoved));
        }

        std::unordered_set<std::wstring> removed;
        for (const auto& p : r->removed) {
            removed.insert(PathKey(p));
        }
        std::unordered_map<std::wstring, std::wstring> renamed;
        for (const auto& [from, to] : r->renamed) {
            renamed.emplace(PathKey(from), to);
        }
        for (int i = 0; i < 2; ++i) {
            Pane& p = panes_[i];
            for (int k = 0; k < static_cast<int>(p.tabList.size()); ++k) {
                Tab& t = *p.tabList[static_cast<size_t>(k)];
                if (t.searchMode) {
                    // Search results: the renamed items follow, the moved/deleted ones are removed.
                    if (!r->renamed.empty()) {
                        for (FileItem& f : t.allItems) {
                            const auto it = renamed.find(PathKey(f.path));
                            const std::wstring now = it != renamed.end()             ? it->second
                                                     : r->renamedFolders.empty()     ? f.path
                                                                                     : PathAfterRenames(f.path, r->renamedFolders);
                            if (now != f.path) {
                                f.path = now;
                                f.name = FileNameOf(now);
                                f.location = ParentPath(now);
                                f.sortKey.clear();
                                FillShellInfo(f);
                            }
                        }
                        ApplyFilterAndSort(i, t, nullptr);
                    }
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
        // The tree too, without waiting for Windows' notification (about a second).
        treeRefreshDirs_.insert(treeRefreshDirs_.end(), r->affected.begin(), r->affected.end());
        KillTimer(hwnd_, kTimerTreeRefresh);
        RefreshTreeFolders();

        if (r->aborted) {
            FlashStatus(T(S::OpInterrupted));
        } else if (FAILED(r->hr) && r->hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            FlashStatus(Fmt(S::OpFailedFmt, static_cast<unsigned>(r->hr)));
        }
    }
    UpdateOpsState();
    if (r && r->request.replyTo && IsWindow(r->request.replyTo)) {
        PostMessageW(r->request.replyTo, WM_SYNC_DONE, r->changed, static_cast<LPARAM>(r->notRemoved));
    }
    if (closeWhenIdle_ && RunningOps() == 0) {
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
        FlashStatus(T(S::NothingToUndo));
        return;
    }
    const UndoRecord& rec = undo_.back();
    FileOpRequest req;
    req.isUndo = true;
    switch (rec.type) {
    case UndoType::RecycleCreated: {
        // Undoing a copy = sending the copies to the Recycle Bin (never a permanent delete).
        for (const auto& it : rec.items) {
            if (GetFileAttributesW(it.src.c_str()) != INVALID_FILE_ATTRIBUTES) {
                req.sources.push_back(it.src);
            }
        }
        if (req.sources.empty()) {
            undo_.pop_back();
            UpdateMenuChecks();
            FlashStatus(T(S::UndoCopiesGone));
            return;
        }
        const std::wstring text = Fmt(S::UndoCopyConfirmFmt, UndoText(rec).c_str(), req.sources.size());
        if (MessageBoxW(hwnd_, text.c_str(), T(S::UndoTitle), MB_ICONQUESTION | MB_YESNO) != IDYES) {
            return;
        }
        req.kind = FileOpKind::Recycle;
        break;
    }
    case UndoType::MoveBack:
        req.kind = FileOpKind::MoveBack;
        req.items = rec.items;
        break;
    case UndoType::Rename:
        req.kind = FileOpKind::Rename;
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

void ExplorerWindow::FlashStatus(const std::wstring& text) {
    flash_ = text;
    SetTimer(hwnd_, kTimerFlash, 5000, nullptr);
    UpdateStatus();
}

// =================================================================================================
// Drives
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
        return;  // a newer request is in progress
    }
    const std::vector<DriveInfo> before = std::move(drives_);
    drives_ = std::move(r->drives);
    // Tabs on a drive that was removed: refreshed, so that they leave it (see LeaveMissingFolder).
    for (const auto& d : before) {
        const int now = DriveIndexByRoot(drives_, d.root);
        if (!d.ready || (now >= 0 && drives_[static_cast<size_t>(now)].ready)) {
            continue;
        }
        for (int i = 0; i < 2; ++i) {
            for (auto& t : panes_[i].tabList) {
                if (t->searchMode || t->path.empty() || !IsSameOrInside(d.root, t->path)) {
                    continue;
                }
                if (IsDisplayed(i, *t) && (i == 0 || dual_) && !t->loading) {
                    BeginEnum(i, *t);
                } else {
                    t->stale = true;
                }
            }
        }
    }
    bool dropped = false;
    for (const auto& p : panes_) {
        if (p.drives && SendMessageW(p.drives, CB_GETDROPPEDSTATE, 0, 0)) {
            dropped = true;
        }
    }
    if (dropped) {
        // Rebuilding an open list would close it: only the texts are updated.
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
        SendMessageW(c, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(std::max(Scale(340), TextScale(340))), 0);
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
        SendMessageW(p.drives, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);  // no notification is sent
    }
}

void ExplorerWindow::NavigateToDrive(int paneIndex, int comboIndex) {
    const std::wstring root = ComboText(panes_[paneIndex].drives, comboIndex);
    if (root.empty()) {
        return;
    }
    SetActivePane(paneIndex, false);
    // Checked in the background: "drive not ready" (empty drive) is reported in the status
    // bar and the dropdown goes back to the current drive (NavigationFailed).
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
    // Removed drives (USB stick unplugged…).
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
    mis->itemHeight = static_cast<UINT>(mis->itemID == static_cast<UINT>(-1) ? Scale(20) : std::max(Scale(28), textH_ + Scale(12)));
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
        // UNC network path or folder without a drive letter.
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
            right = T(S::DriveNoMedia);
        } else if (d.hasSpace) {
            right = Fmt(S::DriveFreeFmt, FormatSize(d.freeBytes).c_str(), FormatSize(d.totalBytes).c_str());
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
// Folder sizes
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
    ++tab.sizeGen;  // results still in flight are ignored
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
// Help
// =================================================================================================

void ExplorerWindow::ShowHelp(int id) {
    const wchar_t* title = L"Native Explorer";
    std::wstring text;
    switch (id) {
    case IDM_HELP_SHORTCUTS:
        title = T(S::HelpShortcutsTitle);
        text = T(S::HelpShortcuts);
        break;
    case IDM_HELP_SEARCH:
        title = T(S::HelpSearchTitle);
        text = T(S::HelpSearch);
        break;
    default:
        title = T(S::HelpAboutTitle);
        text = Fmt(S::HelpAboutFmt, APP_VERSION_WSTR);
        break;
    }
    MessageBoxW(hwnd_, text.c_str(), title, MB_ICONINFORMATION | MB_OK);
}
