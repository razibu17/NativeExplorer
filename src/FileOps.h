#pragma once

#include "Common.h"

// File operations (copy, move, delete, undo) run on a worker thread: the window stays
// usable during the operation. The standard Windows progress dialog (pause, cancel, name
// conflicts) is kept.
//
// Safety: no operation runs with FOF_NOCONFIRMATION; conflicts are always presented to the
// user. A running operation is never interrupted by closing the
// application (see ExplorerWindow: WM_CLOSE / WM_QUERYENDSESSION).

enum class FileOpKind {
    Copy,      // sources -> destDir
    Move,      // sources -> destDir
    Recycle,   // sources -> Recycle Bin
    Delete,    // sources permanently deleted (Shell confirmation)
    MoveBack,  // items: src -> destDir/newName (undo of a move or rename)
    Restore,   // items: Recycle Bin item (pidl) -> destDir/newName (undo of a move to the Recycle Bin)
    Rename,    // items: src -> newName in the same folder (batch rename and its undo)
    Sync,      // items: copy src -> destDir/newName, or recycle src (folder synchronization)
};

// What was known of a file when the user decided what to do with it.
struct FileStamp {
    bool exists = false;
    std::uint64_t size = 0;
    FILETIME time{};
};
FileStamp StampOf(const std::wstring& path);  // folders and links do not count as files

struct FileOpItem {
    std::wstring src;          // path of the item (MoveBack)
    std::wstring destDir;      // original folder to restore to
    std::wstring newName;      // original name
    std::vector<BYTE> pidl;    // absolute IDList of the item in the Recycle Bin (Restore)
    // Sync only. A file that no longer matches its stamp is skipped.
    FileStamp from = {};       // src
    FileStamp to = {};         // destDir/newName
    bool remove = false;       // send src to the Recycle Bin instead of copying it
};

enum class UndoType { None, RecycleCreated, MoveBack, Restore, Rename };

// What the undo entry describes; the menu text is built from it in the current GUI language.
enum class UndoLabel { Copy, Move, Delete, Rename, Extract, Compress };

struct UndoRecord {
    UndoType type = UndoType::None;
    std::vector<FileOpItem> items;  // RecycleCreated: items[i].src = item created by the copy
    UndoLabel label = UndoLabel::Copy;
    std::wstring labelName;         // Rename: the original name
};

struct FileOpRequest {
    FileOpKind kind = FileOpKind::Copy;
    std::vector<std::wstring> sources;
    std::wstring destDir;
    std::vector<FileOpItem> items;
    DWORD clipboardSeq = 0;  // cut/paste: empty the clipboard only if it has not changed
    bool isUndo = false;
    // Move of extracted files out of their temporary staging folder: the folder is removed at the
    // end, and undoing sends the new files to the Recycle Bin.
    std::wstring stagingDir;
    HWND replyTo = nullptr;  // window told when the operation ends (WM_SYNC_DONE)
};

// Deletes a folder created by this application, with its content. Links inside it are removed, never followed.
bool RemoveTree(const std::wstring& dir);

struct FileOpResult {
    std::uint64_t id = 0;
    FileOpRequest request;
    HRESULT hr = S_OK;
    bool aborted = false;
    bool nothingToDo = false;
    UndoRecord undo;
    UndoRecord undoRemoved;              // Sync: the recycled files (undo holds the copies)
    size_t changed = 0;                  // Sync: files skipped because they changed since the comparison.
                                         // Rename: items not renamed (name taken meanwhile, refused…)
    std::vector<std::pair<std::wstring, std::wstring>> renamed;         // Rename: old and final paths
    std::vector<std::pair<std::wstring, std::wstring>> renamedFolders;  // Rename: every step, in the order done
    size_t notRemoved = 0;               // Sync: files kept because not every copy succeeded
    std::vector<std::wstring> removed;   // items that left their location (moved/deleted)
    std::vector<std::wstring> affected;  // folders whose contents changed
};

// Removes sources that would have no effect (moving into their own folder, a folder into itself).
std::vector<std::wstring> FilterSources(FileOpKind kind, const std::vector<std::wstring>& sources,
                                        const std::wstring& destDir);

// Path of an item after the renames, done in this order, of that item or of folders that contain it.
std::wstring PathAfterRenames(const std::wstring& path, const std::vector<std::pair<std::wstring, std::wstring>>& renamed);

class FileOpManager {
public:
    // Starts the operation on a worker thread. The result (FileOpResult*) is posted to
    // notify with WM_FILEOP_DONE; the receiver takes ownership of it.
    bool Start(HWND notify, FileOpRequest request);
    // To be called by the UI thread when it receives WM_FILEOP_DONE.
    void Finished() {
        if (running_ > 0) {
            --running_;
        }
    }
    int Running() const { return running_; }

private:
    int running_ = 0;
    std::uint64_t nextId_ = 1;
};
