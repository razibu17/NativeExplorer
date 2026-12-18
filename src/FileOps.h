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
};

struct FileOpItem {
    std::wstring src;          // path of the item (MoveBack)
    std::wstring destDir;      // original folder to restore to
    std::wstring newName;      // original name
    std::vector<BYTE> pidl;    // absolute IDList of the item in the Recycle Bin (Restore)
};

enum class UndoType { None, RecycleCreated, MoveBack, Restore };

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
    std::vector<std::wstring> removed;   // items that left their location (moved/deleted)
    std::vector<std::wstring> affected;  // folders whose contents changed
};

// Removes sources that would have no effect (moving into their own folder, a folder into itself).
std::vector<std::wstring> FilterSources(FileOpKind kind, const std::vector<std::wstring>& sources,
                                        const std::wstring& destDir);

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
