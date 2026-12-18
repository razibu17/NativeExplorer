#pragma once

#include "Common.h"

#include <functional>
#include <memory>

// System image lists: SHIL_SMALL (16), SHIL_LARGE (32), SHIL_EXTRALARGE (48).
HIMAGELIST GetShellImageList(int shil);
int GetFileIconIndex(const std::wstring& path, bool isDir, DWORD attributes);
int GetRealIconIndex(const std::wstring& path);  // reads the actual file (drives, special folders)
std::wstring GetTypeName(const std::wstring& path, bool isDir, DWORD attributes);
// Icon + type, cached per extension (thread-safe). onDisk = false: the path is never opened.
void FillShellInfo(FileItem& item, bool onDisk = true);

bool OpenPath(const std::wstring& path, bool isDir);
bool ShowProperties(HWND hwnd, const std::wstring& path);

struct ContextMenuResult {
    bool invoked = false;     // a Shell command was executed
    // Internal verb for the caller to handle: "rename", "copy", "cut", "paste" or "delete"
    // (these operations go through our own asynchronous, undoable functions).
    std::wstring verb;
    bool shift = false;       // Shift was held when the item was chosen (permanent delete)
    UINT extraCommand = 0;    // id of an entry added by the caller
};
struct ContextMenuExtra {
    UINT id = 0;              // must be >= 0x8000 (outside the Shell's range)
    std::wstring text;        // empty: separator
    std::vector<ContextMenuExtra> children;  // not empty: submenu (id is then ignored)
    bool heading = false;     // grayed title of a group
};
// Inserts the entries at the top of a menu, or at the given position. Returns the next position.
UINT InsertMenuExtras(HMENU menu, const std::vector<ContextMenuExtra>& extras, UINT position = 0);
ContextMenuResult ShowShellContextMenu(HWND hwnd, const std::vector<std::wstring>& paths, const POINT& screenPt,
                                       const std::wstring& folderPath, bool background,
                                       const std::vector<ContextMenuExtra>& extras = {});
// Call from the WndProc: forwards menu messages to IContextMenu2/3 ("Send to", "New"… submenus).
bool HandleContextMenuMessage(UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result);

bool RenameItem(HWND hwnd, const std::wstring& path, const std::wstring& newName);
bool CreateNewFolder(const std::wstring& parent, std::wstring* createdPath);
bool CopyPathsToClipboard(HWND hwnd, const std::vector<std::wstring>& paths, bool cut);
bool CopyTextToClipboard(HWND hwnd, const std::wstring& text);
// Reads the clipboard files (CF_HDROP) and the requested effect (cut => move).
// *sequence receives GetClipboardSequenceNumber() at the time of reading.
bool ReadClipboardFiles(HWND hwnd, std::vector<std::wstring>* paths, bool* move, DWORD* sequence);
void OpenTerminalHere(const std::wstring& dir);

std::wstring SystemErrorText(DWORD error);  // system message, in the Windows language
std::wstring KnownFolder(REFKNOWNFOLDERID id);
std::vector<std::wstring> EnumDrives();

struct DriveInfo {
    std::wstring root;        // "C:\\"
    std::wstring label;       // "Windows (C:)"
    int icon = 0;             // index in the system image list
    UINT type = DRIVE_UNKNOWN;
    std::uint64_t freeBytes = 0;
    std::uint64_t totalBytes = 0;
    bool hasSpace = false;    // freeBytes/totalBytes are valid
    bool ready = true;        // false: removable drive with no media
};
// Can be slow (optical drive spinning up): call it from a worker thread.
// Network drives are never queried (an unreachable server would block).
std::vector<DriveInfo> QueryDrives();

// Size of a directory tree (does not follow junctions). incomplete = unreadable subfolders.
void ComputeDirSize(const std::wstring& root, const std::atomic<bool>& cancel, std::uint64_t* bytes,
                    std::uint64_t* files, bool* incomplete);
std::vector<FileItem> EnumerateDirectory(const std::wstring& path, bool showHidden, DWORD* error = nullptr);

struct SearchStats {
    std::uint64_t scannedDirs = 0;
    std::uint64_t found = 0;
    bool truncated = false;
};
// Name filter:
//  - normal mode: * and ? wildcards, several patterns separated by ';' ("*.jpg;*.png").
//    A pattern without wildcards matches anywhere in the name ("report" => "*report*").
//  - regex mode: case-insensitive ECMAScript regular expression, searched in the name.
// Thread-safe for reading: one instance can be shared between threads.
class NameMatcher {
public:
    NameMatcher(const std::wstring& query, bool regex);
    ~NameMatcher();
    NameMatcher(const NameMatcher&) = delete;
    NameMatcher& operator=(const NameMatcher&) = delete;
    bool Valid() const { return error_.empty(); }
    const std::wstring& Error() const { return error_; }
    bool Empty() const { return empty_; }
    // isDir: "file:" / "dir:" prefixes. size: "size:" option. The "ext:" and "size:"
    // options only match files.
    bool Match(const wchar_t* name, bool isDir = false, std::uint64_t size = 0) const;

    enum class Kind { Any, Files, Dirs };
    Kind TypeFilter() const { return kind_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Kind kind_ = Kind::Any;
    std::wstring error_;
    bool empty_ = true;
};

// Recursive search (iterative; does not follow junctions/symbolic links, to avoid loops).
void SearchTree(const std::wstring& root, const NameMatcher& matcher, bool showHidden, const std::atomic<bool>& cancel,
                size_t maxResults, const std::function<void(std::vector<FileItem>&&)>& emit, SearchStats* stats);

HGLOBAL CreateHDrop(const std::vector<std::wstring>& paths);
std::vector<std::wstring> PathsFromHDrop(HDROP drop);

// Shell data object for drag and drop (handles items from different folders).
HRESULT CreateDataObjectForPaths(HWND hwnd, const std::vector<std::wstring>& paths, IDataObject** out);
HRESULT BindToFolder(const std::wstring& folderPath, IShellFolder** folder);

// Internet origin mark (Mark-of-the-Web, ZoneId >= 3).
bool IsFromInternetZone(const std::wstring& path);
