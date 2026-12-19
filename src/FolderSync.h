#pragma once

#include "FileOps.h"

#include <string>
#include <vector>

// Comparison of two folders and preparation of their synchronization. Nothing here changes a file:
// the result is a FileOpRequest that the window runs like any other operation.

struct SyncSide {
    FileStamp stamp;
    bool isDir = false;
    bool link = false;     // junction or symbolic link: never followed, never replaced
    bool offline = false;  // online-only file (OneDrive…): its content is never read
};

enum class SyncState { Same, LeftNewer, RightNewer, LeftOnly, RightOnly, Different /* no newer side */, Blocked };
enum class SyncAction { None, ToRight, ToLeft, DeleteLeft, DeleteRight };

struct SyncItem {
    std::wstring rel;  // path inside both folders
    SyncSide left;
    SyncSide right;
    SyncState state = SyncState::Same;
    SyncAction action = SyncAction::None;
};

struct SyncOptions {
    bool subfolders = true;
    bool content = false;  // compares the bytes of files of the same size
};

struct SyncResult {
    std::vector<SyncItem> items;         // files only, in folder order
    std::vector<std::wstring> unread;    // folders left out because one side could not be listed completely
    DWORD error = ERROR_SUCCESS;         // one of the two folders themselves could not be read
};

// Dates less than 2 seconds apart are equal (precision of FAT and exFAT).
bool SameTime(const FILETIME& a, const FILETIME& b);

// Why the two folders cannot be synchronized: same folder, or one inside the other.
enum class SyncRoots { Ok, Same, Nested };
SyncRoots CheckSyncRoots(const std::wstring& left, const std::wstring& right);

// Hidden system items (desktop.ini, System Volume Information, $RECYCLE.BIN…) are ignored.
SyncResult CompareTrees(const std::wstring& left, const std::wstring& right, const SyncOptions& options,
                        const std::atomic<bool>& cancel, std::atomic<std::uint64_t>* scanned = nullptr);

// mirror = the right folder becomes identical to the left one.
SyncAction DefaultAction(SyncState state, bool mirror);
// Next choice offered to the user for this item.
SyncAction NextAction(const SyncItem& item);

struct SyncTotals {
    size_t create = 0;
    size_t replace = 0;
    size_t replaceNewer = 0;  // among "replace": the replaced file is the newer one
    size_t remove = 0;
    std::uint64_t bytes = 0;
    bool Empty() const { return create + replace + remove == 0; }
};
SyncTotals CountActions(const std::vector<SyncItem>& items);
FileOpRequest BuildSyncRequest(const std::wstring& left, const std::wstring& right, const std::vector<SyncItem>& items);

// Quick comparison of two listed folders: files of "a" that are missing from "b", newer than there, or of
// the same date with another size.
std::vector<int> FilesToCopy(const std::vector<FileItem>& a, const std::vector<FileItem>& b);
