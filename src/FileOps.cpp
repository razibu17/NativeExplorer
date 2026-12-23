#include "FileOps.h"

#include "RenamePlan.h"

#include <process.h>
#include <sherrors.h>

#include <cwctype>
#include <unordered_set>

#ifdef FILEOPS_TRACE
#include <cstdio>
#define TRACE(...) (fwprintf(stderr, __VA_ARGS__), fflush(stderr))
#else
#define TRACE(...) ((void)0)
#endif

#ifdef FILEOPS_TEST
bool g_testEngine = false;  // batch rename: everything goes through Windows' engine
int g_testStopAfter = -1;  // batch rename: simulates a cancellation after this many items
#endif

namespace {

std::wstring LowerKey(const std::wstring& path) {
    std::wstring s = StripTrailingSlash(path);
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// Long form of an existing path ("C:\PROGRA~1" -> "C:\Program Files"); the path itself otherwise.
// The copy engine reports long paths: a source given with 8.3 components (e.g. %TEMP% on
// some machines) must still be recognized, or its undo record would be lost.
std::wstring LongPath(const std::wstring& path) {
    const DWORD n = GetLongPathNameW(path.c_str(), nullptr, 0);
    if (n == 0) {
        return path;
    }
    std::wstring out(n, L'\0');
    const DWORD m = GetLongPathNameW(path.c_str(), out.data(), n);
    if (m == 0 || m >= n) {
        return path;
    }
    out.resize(m);
    return out;
}

std::wstring ItemPath(IShellItem* item) {
    if (!item) {
        return {};
    }
    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) || !p) {
        return {};
    }
    std::wstring s = p;
    CoTaskMemFree(p);
    return s;
}

std::vector<BYTE> ItemPidl(IShellItem* item) {
    std::vector<BYTE> out;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (item && SUCCEEDED(SHGetIDListFromObject(item, &pidl)) && pidl) {
        const UINT size = ILGetSize(pidl);
        out.assign(reinterpret_cast<const BYTE*>(pidl), reinterpret_cast<const BYTE*>(pidl) + size);
        CoTaskMemFree(pidl);
    }
    return out;
}

// Copy engine success codes that mean "the item was really processed".
// Intentionally excluded: COPYENGINE_S_USER_IGNORED (item skipped) and COPYENGINE_S_MERGE
// (folder merged into an existing folder: undoing would also recycle or move
// the content that was there BEFORE the operation).
bool Processed(HRESULT hr) {
    return hr == S_OK || hr == COPYENGINE_S_YES || hr == COPYENGINE_S_DONT_PROCESS_CHILDREN ||
           hr == COPYENGINE_S_KEEP_BOTH || hr == COPYENGINE_S_COLLISIONRESOLVED;
}

bool Exists(const std::wstring& path) {
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Records the result of each top-level item (not the files inside copied
// folders): this is what makes it possible to undo the operation precisely.
class ProgressSink final : public IFileOperationProgressSink {
public:
    ProgressSink(FileOpResult* result, const std::vector<std::wstring>& topLevel) : result_(result) {
        for (const auto& p : topLevel) {
            top_.insert(LowerKey(p));
            top_.insert(LowerKey(LongPath(p)));  // the sources still exist here
        }
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) {
            delete this;
        }
        return static_cast<ULONG>(r);
    }

    STDMETHODIMP StartOperations() override { return S_OK; }
    STDMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    STDMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostRenameItem(DWORD, IShellItem* item, LPCWSTR, HRESULT hr, IShellItem* created) override {
        if (Processed(hr)) {
            candidates_.push_back({Op::Rename, ItemPath(item), ItemPath(created), {}});
        }
        return S_OK;
    }
    STDMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                              IShellItem* created) override {
        const std::wstring src = ItemPath(item);
        TRACE(L"    PostMove hr=%08X top=%d src=%s created=%s\n", (unsigned)hr, IsTop(src), src.c_str(),
              ItemPath(created).c_str());
        // Across volumes, a folder is reported COPYENGINE_S_NOT_HANDLED BEFORE its content is
        // moved: the candidate is only noted here, and checked once the operation is complete.
        if ((Processed(hr) || hr == COPYENGINE_S_NOT_HANDLED) && IsTop(src)) {
            candidates_.push_back({Op::Move, src, ItemPath(created), {}});
        }
        return S_OK;
    }
    STDMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                              IShellItem* created) override {
        // A skipped or merged item must never be sent to the Recycle Bin by an undo.
        TRACE(L"    PostCopy hr=%08X created=%s\n", (unsigned)hr, ItemPath(created).c_str());
        if (Processed(hr) && IsTop(ItemPath(item))) {
            candidates_.push_back({Op::Copy, ItemPath(item), ItemPath(created), {}});
        }
        return S_OK;
    }
    STDMETHODIMP PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    STDMETHODIMP PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* created) override {
        const std::wstring src = ItemPath(item);
        TRACE(L"    PostDelete hr=%08X top=%d src=%s created=%p\n", (unsigned)hr, IsTop(src), src.c_str(),
              (void*)created);
        if (SUCCEEDED(hr) && IsTop(src)) {
            // created = the item in the Recycle Bin (absent for a permanent delete).
            candidates_.push_back({Op::Delete, src, {}, created ? ItemPidl(created) : std::vector<BYTE>{}});
        }
        return S_OK;
    }
    STDMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override {
        return S_OK;
    }
    STDMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    STDMETHODIMP ResetTimer() override { return S_OK; }
    STDMETHODIMP PauseTimer() override { return S_OK; }
    STDMETHODIMP ResumeTimer() override { return S_OK; }

    // Call after PerformOperations: keeps only what the file system confirms.
    // Undoing an operation must never rely on a progress report alone.
    void Finalize() {
        for (const auto& c : candidates_) {
            switch (c.op) {
            case Op::Move:
            case Op::Rename:
                if (!Exists(c.src) && Exists(c.dst)) {
                    result_->removed.push_back(c.src);
                    if (c.op == Op::Move) {
                        result_->undo.items.push_back(FileOpItem{c.dst, ParentPath(c.src), FileNameOf(c.src), {}});
                        AddAffectedDir(ParentPath(c.dst));
                    }
                }
                break;
            case Op::Copy:
                if (Exists(c.dst)) {
                    result_->undo.items.push_back(FileOpItem{c.dst, {}, {}, {}});
                }
                break;
            case Op::Delete:
                if (!Exists(c.src)) {
                    result_->removed.push_back(c.src);
                    if (!c.pidl.empty()) {
                        result_->undo.items.push_back(FileOpItem{{}, ParentPath(c.src), FileNameOf(c.src), c.pidl});
                    }
                }
                break;
            }
        }
    }

private:
    enum class Op { Copy, Move, Rename, Delete };
    struct Candidate {
        Op op;
        std::wstring src;
        std::wstring dst;
        std::vector<BYTE> pidl;
    };

    bool IsTop(const std::wstring& path) const {
        return top_.empty() || top_.count(LowerKey(path)) > 0 || top_.count(LowerKey(LongPath(path))) > 0;
    }
    void AddAffectedDir(const std::wstring& dir) {
        for (const auto& d : result_->affected) {
            if (EqualsPath(d, dir)) {
                return;
            }
        }
        if (!dir.empty()) {
            result_->affected.push_back(dir);
        }
    }

    LONG ref_ = 1;
    FileOpResult* result_;
    std::unordered_set<std::wstring> top_;
    std::vector<Candidate> candidates_;
};

// Notes which renames were really done.
class RenameSink final : public IFileOperationProgressSink {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the stack of the operation, which outlives the calls.
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP StartOperations() override { return S_OK; }
    STDMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    STDMETHODIMP PreRenameItem(DWORD, IShellItem* item, LPCWSTR) override {
        current_ = ItemPath(item);  // asked now: afterwards, the item can already have its new name
#ifdef FILEOPS_TEST
        if (g_testStopAfter >= 0 && g_testStopAfter-- == 0) {
            return E_ABORT;
        }
#endif
        return S_OK;
    }
    STDMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* created) override {
        const std::wstring now = ItemPath(created);
        if (Processed(hr) && Exists(now)) {
            done[LowerKey(current_)] = now;
        }
        return S_OK;
    }
    STDMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    STDMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    STDMETHODIMP PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    STDMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
    STDMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    STDMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    STDMETHODIMP ResetTimer() override { return S_OK; }
    STDMETHODIMP PauseTimer() override { return S_OK; }
    STDMETHODIMP ResumeTimer() override { return S_OK; }

    std::unordered_map<std::wstring, std::wstring> done;  // old path (lowercase) -> new path

private:
    std::wstring current_;
};

struct Job {
    HWND hwnd = nullptr;
    std::unique_ptr<FileOpResult> result;
};

void AddAffected(FileOpResult& r, const std::wstring& dir) {
    if (dir.empty()) {
        return;
    }
    for (const auto& d : r.affected) {
        if (EqualsPath(d, dir)) {
            return;
        }
    }
    r.affected.push_back(dir);
}

bool SameStamp(const FileStamp& a, const FileStamp& b) {
    return a.exists == b.exists && (!a.exists || (a.size == b.size && CompareFileTime(&a.time, &b.time) == 0));
}

void Perform(IFileOperation* op, FileOpResult& r, const std::vector<std::wstring>& topLevel) {
    auto* sink = new ProgressSink(&r, topLevel);
    DWORD cookie = 0;
    const bool advised = SUCCEEDED(op->Advise(sink, &cookie));
    TRACE(L"  Perform kind=%d\n", (int)r.request.kind);
    r.hr = op->PerformOperations();
    TRACE(L"  Perform done hr=%08X\n", (unsigned)r.hr);
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    r.aborted = aborted != FALSE;
    if (advised) {
        op->Unadvise(cookie);
    }
    sink->Finalize();
    sink->Release();
}

// Folder synchronization: the copies first, then the deletions, only if every copy is in place.
void RunSync(FileOpResult& r) {
    const FileOpRequest& req = r.request;
    // As for the other operations: conflicts and errors are always shown, nothing is confirmed silently.
    DWORD flags = FOF_NOCONFIRMMKDIR | FOFX_SHOWELEVATIONPROMPT | FOF_ALLOWUNDO;
#ifdef FILEOPS_TEST
    flags |= FOF_NOCONFIRMATION;  // automated test bench only, never in the application
#endif
    ComPtr<IFileOperation> copy;
    ComPtr<IFileOperation> remove;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(copy.Put()))) || !copy ||
        FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(remove.Put()))) || !remove) {
        r.hr = E_FAIL;
        return;
    }
    copy->SetOperationFlags(flags);
    remove->SetOperationFlags(flags | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING);

    bool allCopied = true;
    std::vector<const FileOpItem*> copies;
    std::vector<std::wstring> top;
    std::unordered_set<std::wstring> existing;  // replaced files: undoing must not recycle them
    ComPtr<IShellItem> dest;
    std::wstring destDir;
    for (const auto& it : req.items) {
        if (it.remove) {
            continue;
        }
        const std::wstring target = JoinPath(it.destDir, it.newName);
        if (!SameStamp(StampOf(it.src), it.from) || (it.to.exists ? !SameStamp(StampOf(target), it.to) : Exists(target))) {
            ++r.changed;
            allCopied = false;
            continue;
        }
        if (!dest || it.destDir != destDir) {
            dest.Reset();
            destDir = it.destDir;
            if (!Exists(destDir)) {
                SHCreateDirectoryExW(nullptr, destDir.c_str(), nullptr);
            }
            if (FAILED(SHCreateItemFromParsingName(destDir.c_str(), nullptr, IID_PPV_ARGS(dest.Put())))) {
                dest.Reset();
            }
            AddAffected(r, destDir);
            AddAffected(r, ParentPath(destDir));
        }
        ComPtr<IShellItem> item;
        if (!dest || FAILED(SHCreateItemFromParsingName(it.src.c_str(), nullptr, IID_PPV_ARGS(item.Put()))) || !item ||
            FAILED(copy->CopyItem(item.Get(), dest.Get(), it.newName.c_str(), nullptr))) {
            r.hr = HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
            allCopied = false;
            continue;
        }
        if (it.to.exists) {
            existing.insert(LowerKey(target));
            existing.insert(LowerKey(LongPath(target)));
        }
        copies.push_back(&it);
        top.push_back(it.src);
    }
    if (!copies.empty()) {
        const HRESULT before = r.hr;
        Perform(copy.Get(), r, top);
        if (SUCCEEDED(r.hr) && FAILED(before)) {
            r.hr = before;
        }
        auto& made = r.undo.items;
        made.erase(std::remove_if(made.begin(), made.end(),
                                  [&](const FileOpItem& f) { return existing.count(LowerKey(f.src)) > 0; }),
                   made.end());
        r.undo.type = made.empty() ? UndoType::None : UndoType::RecycleCreated;
        r.undo.label = UndoLabel::Copy;
        // The progress reports are not enough (a conflict can be skipped): the files themselves are checked.
        for (const FileOpItem* it : copies) {
            const FileStamp now = StampOf(JoinPath(it->destDir, it->newName));
            const bool written = !it->to.exists || it->from.size != it->to.size || !SameStamp(now, it->to);
            if (!now.exists || now.size != it->from.size || !written) {
                allCopied = false;
            }
        }
        allCopied = allCopied && SUCCEEDED(r.hr) && !r.aborted;
    }

    int removals = 0;
    top.clear();
    for (const auto& it : req.items) {
        if (!it.remove) {
            continue;
        }
        if (!allCopied) {
            ++r.notRemoved;
            continue;
        }
        // Still the same file, and still missing on the other side.
        if (!SameStamp(StampOf(it.src), it.from) || Exists(JoinPath(it.destDir, it.newName))) {
            ++r.changed;
            continue;
        }
        ComPtr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemFromParsingName(it.src.c_str(), nullptr, IID_PPV_ARGS(item.Put()))) && item &&
            SUCCEEDED(remove->DeleteItem(item.Get(), nullptr))) {
            ++removals;
            top.push_back(it.src);
            AddAffected(r, ParentPath(it.src));
        }
    }
    if (removals) {
        UndoRecord made = std::move(r.undo);
        r.undo = UndoRecord{};
        Perform(remove.Get(), r, top);
        r.undoRemoved = std::move(r.undo);
        r.undoRemoved.type = r.undoRemoved.items.empty() ? UndoType::None : UndoType::Restore;
        r.undoRemoved.label = UndoLabel::Delete;
        r.undo = std::move(made);
    }
    r.nothingToDo = copies.empty() && removals == 0;
}

#ifdef FILEOPS_TEST
bool ForceEngine() {
    return g_testEngine;
}
#else
constexpr bool ForceEngine() {
    return false;
}
#endif

template <class Moved>
void RenameWithEngine(FileOpResult& r, const std::vector<RenameStep>& steps, const std::vector<std::wstring>& now, Moved moved) {
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.Put()))) || !op) {
        r.hr = E_FAIL;
        return;
    }
    op->SetOperationFlags(FOF_NOCONFIRMMKDIR | FOFX_SHOWELEVATIONPROMPT | FOF_ALLOWUNDO);
    std::unordered_set<std::wstring> leaving;
    int queued = 0;
    for (const auto& step : steps) {
        const std::wstring& source = now[step.item];
        const std::wstring target = JoinPath(ParentPath(source), step.newName);
        if (!EqualsPath(target, source) && leaving.count(LowerKey(target)) == 0 && Exists(target)) {
            continue;
        }
        ComPtr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemFromParsingName(source.c_str(), nullptr, IID_PPV_ARGS(item.Put()))) && item &&
            SUCCEEDED(op->RenameItem(item.Get(), step.newName.c_str(), nullptr))) {
            leaving.insert(LowerKey(source));
            ++queued;
        }
    }
    if (queued == 0) {
        return;
    }
    RenameSink sink;
    DWORD cookie = 0;
    const bool advised = SUCCEEDED(op->Advise(&sink, &cookie));
    const HRESULT hr = op->PerformOperations();
    if (FAILED(hr)) {
        r.hr = hr;
    }
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    r.aborted = r.aborted || aborted != FALSE;
    if (advised) {
        op->Unadvise(cookie);
    }
    for (const auto& step : steps) {
        const auto done = sink.done.find(LowerKey(now[step.item]));
        if (done != sink.done.end()) {
            const std::wstring to = done->second;
            moved(step.item, to);
        }
    }
}

// Batch rename. A name that is taken is never overwritten: the item keeps its name.
void RunRename(FileOpResult& r) {
    const auto& items = r.request.items;
    std::vector<RenameTarget> targets;
    std::unordered_map<std::wstring, size_t> holders;  // current path -> item
    std::unordered_map<std::wstring, std::wstring> longFolders;
    for (const auto& it : items) {
        if (!Exists(it.src) || !IsValidFileName(it.newName)) {
            ++r.changed;
            continue;
        }
        const std::wstring folder = ParentPath(it.src);
        auto known = longFolders.find(folder);
        if (known == longFolders.end()) {
            known = longFolders.emplace(folder, LongPath(folder)).first;
        }
        const std::wstring path = JoinPath(known->second, FileNameOf(it.src));
        holders[LowerKey(path)] = targets.size();
        targets.push_back({path, it.newName});
    }
    // An item whose new name is held by something that stays there cannot be renamed, nor those waiting for it.
    std::vector<bool> blocked(targets.size(), false);
    for (bool again = true; again;) {
        again = false;
        for (size_t i = 0; i < targets.size(); ++i) {
            const std::wstring wanted = JoinPath(ParentPath(targets[i].path), targets[i].newName);
            const auto holder = holders.find(LowerKey(wanted));
            const bool taken = holder == holders.end() ? Exists(wanted) : holder->second != i && blocked[holder->second];
            if (!blocked[i] && taken) {
                blocked[i] = again = true;
            }
        }
    }
    std::vector<RenameTarget> free;
    for (size_t i = 0; i < targets.size(); ++i) {
        if (blocked[i]) {
            ++r.changed;
        } else {
            free.push_back(std::move(targets[i]));
        }
    }
    if (free.empty()) {
        r.nothingToDo = true;
        r.hr = S_FALSE;
        return;
    }
    std::vector<std::wstring> now;  // current path of each item
    for (const auto& t : free) {
        now.push_back(t.path);
        AddAffected(r, ParentPath(t.path));
    }
    auto moved = [&](size_t i, const std::wstring& to) {
        if (GetFileAttributesW(to.c_str()) & FILE_ATTRIBUTE_DIRECTORY) {
            r.renamedFolders.emplace_back(now[i], to);
        }
        now[i] = to;
    };
    for (const auto& group : PlanRenames(free)) {
        const bool finishing = group.front().fromTemporary;
        if (r.aborted && !finishing) {
            continue;  // cancelled: only the temporary names are still replaced
        }
        std::vector<RenameStep> refused;
        for (const auto& step : group) {
            const std::wstring& source = now[step.item];
            if (step.fromTemporary && EqualsPath(source, free[step.item].path)) {
                continue;  // it never got its temporary name
            }
#ifdef FILEOPS_TEST
            if (g_testStopAfter >= 0 && !g_testEngine && g_testStopAfter-- == 0) {
                r.aborted = true;
                break;
            }
#endif
            const std::wstring target = JoinPath(ParentPath(source), step.newName);
            // Direct rename: immediate, and it fails if the name is taken. Once an item is refused (file in use,
            // administrator rights needed…), Windows' engine does the rest, with its dialogs.
            if (refused.empty() && !ForceEngine() && MoveFileExW(source.c_str(), target.c_str(), 0)) {
                moved(step.item, target);
            } else if (!refused.empty() || ForceEngine() || GetLastError() != ERROR_ALREADY_EXISTS) {
                refused.push_back(step);
            }
        }
        if (!refused.empty() && !r.aborted) {
            RenameWithEngine(r, refused, now, moved);
        }
    }
    // Whatever happened, no temporary name is left: the new name if it is free, otherwise the old one.
    std::unordered_map<std::wstring, std::wstring> folders;  // folder of an item -> its path now
    auto folderNow = [&](size_t i) {
        const std::wstring was = ParentPath(free[i].path);
        auto it = folders.find(was);
        if (it == folders.end()) {
            it = folders.emplace(was, PathAfterRenames(was, r.renamedFolders)).first;
        }
        return it->second;
    };
    for (size_t i = 0; i < free.size(); ++i) {
        const std::wstring name = FileNameOf(now[i]);
        if (name.compare(0, wcslen(kTemporaryPrefix), kTemporaryPrefix) != 0 || free[i].newName == name) {
            continue;
        }
        for (const std::wstring& wanted : {free[i].newName, FileNameOf(free[i].path)}) {
            const std::wstring target = JoinPath(folderNow(i), wanted);
            if (MoveFileExW(JoinPath(folderNow(i), name).c_str(), target.c_str(), 0)) {
                moved(i, target);
                folders.clear();
                break;
            }
        }
    }
    for (const auto& dir : r.affected) {  // Windows Explorer and the other programs
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, dir.c_str(), nullptr);
    }
    for (size_t i = 0; i < free.size(); ++i) {
        if (FileNameOf(now[i]) != free[i].newName) {
            ++r.changed;
        }
        if (now[i] != free[i].path) {
            // The folders that contain it can have been renamed too.
            const std::wstring end = JoinPath(folderNow(i), FileNameOf(now[i]));
            r.renamed.emplace_back(free[i].path, end);
            r.undo.items.push_back(FileOpItem{end, ParentPath(end), FileNameOf(free[i].path), {}});
        }
    }
    if (r.request.isUndo || r.undo.items.empty()) {
        r.undo = UndoRecord{};
        return;
    }
    r.undo.type = UndoType::Rename;
    r.undo.label = UndoLabel::Rename;
    r.undo.labelName = FileNameOf(free.front().path);
}

void Run(FileOpResult& r) {
    const FileOpRequest& req = r.request;
    if (req.kind == FileOpKind::Rename) {
        RunRename(r);
        return;
    }
    if (req.kind == FileOpKind::Sync) {
        RunSync(r);
        return;
    }
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.Put()))) || !op) {
        r.hr = E_FAIL;
        return;
    }
    // No owner window: it belongs to the UI thread, and an owner on another thread
    // would attach the input queues of both threads (the main window could freeze).
    // No FOF_NOERRORUI or FOF_NOCONFIRMATION: errors and conflicts are always shown.
    DWORD flags = FOF_NOCONFIRMMKDIR | FOFX_SHOWELEVATIONPROMPT;
    switch (req.kind) {
    case FileOpKind::Copy:
    case FileOpKind::Move:
    case FileOpKind::MoveBack:
    case FileOpKind::Restore:
        flags |= FOF_ALLOWUNDO;
        break;
    case FileOpKind::Recycle:
        flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING;
#ifdef FILEOPS_TEST
        flags |= FOF_NOCONFIRMATION;  // automated test bench only, never in the application
#endif
        break;
    case FileOpKind::Rename:
    case FileOpKind::Sync:
    case FileOpKind::Delete:
        break;  // permanent delete: the Shell confirmation is still shown
    }

    std::vector<std::wstring> sources = req.sources;
    if (req.kind == FileOpKind::Copy || req.kind == FileOpKind::Move) {
        sources = FilterSources(req.kind, req.sources, req.destDir);
        // Copying into the same folder: create "… - Copy" instead of a conflict.
        bool sameDir = req.kind == FileOpKind::Copy && !sources.empty();
        for (const auto& s : sources) {
            if (!EqualsPath(ParentPath(s), req.destDir)) {
                sameDir = false;
                break;
            }
        }
        if (sameDir) {
            flags |= FOF_RENAMEONCOLLISION;
        }
    }
    op->SetOperationFlags(flags);

    std::vector<std::wstring> topLevel;
    int queued = 0;
    if (req.kind == FileOpKind::MoveBack || req.kind == FileOpKind::Restore) {
        for (const auto& it : req.items) {
            if (GetFileAttributesW(it.destDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
                SHCreateDirectoryExW(nullptr, it.destDir.c_str(), nullptr);  // original folder deleted since
            }
            ComPtr<IShellItem> dest;
            if (FAILED(SHCreateItemFromParsingName(it.destDir.c_str(), nullptr, IID_PPV_ARGS(dest.Put()))) || !dest) {
                continue;
            }
            ComPtr<IShellItem> item;
            HRESULT hr = E_FAIL;
            if (req.kind == FileOpKind::Restore) {
                if (it.pidl.size() >= sizeof(USHORT)) {
                    hr = SHCreateItemFromIDList(reinterpret_cast<PCIDLIST_ABSOLUTE>(it.pidl.data()), IID_PPV_ARGS(item.Put()));
                }
            } else {
                hr = SHCreateItemFromParsingName(it.src.c_str(), nullptr, IID_PPV_ARGS(item.Put()));
            }
            if (FAILED(hr) || !item) {
                continue;
            }
            if (req.kind == FileOpKind::MoveBack && EqualsPath(ParentPath(it.src), it.destDir)) {
                hr = op->RenameItem(item.Get(), it.newName.c_str(), nullptr);
            } else {
                hr = op->MoveItem(item.Get(), dest.Get(), it.newName.c_str(), nullptr);
            }
            if (SUCCEEDED(hr)) {
                ++queued;
                AddAffected(r, it.destDir);
                AddAffected(r, ParentPath(it.src));
            }
        }
    } else {
        ComPtr<IShellItem> dest;
        if (req.kind == FileOpKind::Copy || req.kind == FileOpKind::Move) {
            if (FAILED(SHCreateItemFromParsingName(req.destDir.c_str(), nullptr, IID_PPV_ARGS(dest.Put()))) || !dest) {
                r.hr = HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
                return;
            }
            AddAffected(r, req.destDir);
        }
        for (const auto& s : sources) {
            ComPtr<IShellItem> item;
            if (FAILED(SHCreateItemFromParsingName(s.c_str(), nullptr, IID_PPV_ARGS(item.Put()))) || !item) {
                continue;
            }
            HRESULT hr = E_FAIL;
            switch (req.kind) {
            case FileOpKind::Copy:
                hr = op->CopyItem(item.Get(), dest.Get(), nullptr, nullptr);
                break;
            case FileOpKind::Move:
                hr = op->MoveItem(item.Get(), dest.Get(), nullptr, nullptr);
                break;
            default:
                hr = op->DeleteItem(item.Get(), nullptr);
                break;
            }
            if (SUCCEEDED(hr)) {
                ++queued;
                topLevel.push_back(s);
                if (req.kind != FileOpKind::Copy) {
                    AddAffected(r, ParentPath(s));
                }
            }
        }
    }
    if (queued == 0) {
        r.nothingToDo = true;
        r.hr = S_FALSE;
        return;
    }

    Perform(op.Get(), r, topLevel);

    if (req.isUndo) {
        r.undo = UndoRecord{};
        return;
    }
    UndoRecord& u = r.undo;
    if (u.items.empty()) {
        u.type = UndoType::None;
        return;
    }
    switch (req.kind) {
    case FileOpKind::Copy:
        u.type = UndoType::RecycleCreated;
        u.label = UndoLabel::Copy;
        break;
    case FileOpKind::Move:
        u.type = req.stagingDir.empty() ? UndoType::MoveBack : UndoType::RecycleCreated;
        u.label = req.stagingDir.empty() ? UndoLabel::Move : UndoLabel::Extract;
        break;
    case FileOpKind::Recycle:
        u.type = UndoType::Restore;
        u.label = UndoLabel::Delete;
        break;
    default:
        u = UndoRecord{};
        break;
    }
}

unsigned __stdcall Worker(void* p) {
    std::unique_ptr<Job> job(static_cast<Job*>(p));
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Run(*job->result);
    if (!job->result->request.stagingDir.empty()) {
        RemoveTree(job->result->request.stagingDir);
    }
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    // The window is never destroyed while an operation is running (see WM_CLOSE).
    if (PostMessageW(job->hwnd, WM_FILEOP_DONE, 0, reinterpret_cast<LPARAM>(job->result.get()))) {
        job->result.release();
    }
    return 0;
}

}  // namespace

FileStamp StampOf(const std::wstring& path) {
    FileStamp s;
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        s.exists = true;
        s.size = (static_cast<std::uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
        s.time = d.ftLastWriteTime;
    }
    return s;
}

bool RemoveTree(const std::wstring& dir) {
    // An empty or relative path would designate the current folder, which can be any folder of the user.
    if (PathIsRelativeW(dir.c_str())) {
        SetLastError(ERROR_INVALID_NAME);
        return false;
    }
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring path = JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
                SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
            }
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                DeleteFileW(path.c_str());
            } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                RemoveDirectoryW(path.c_str());  // the link itself
            } else {
                RemoveTree(path);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_DIRECTORY);
    return RemoveDirectoryW(dir.c_str()) != FALSE;
}

std::vector<std::wstring> FilterSources(FileOpKind kind, const std::vector<std::wstring>& sources,
                                        const std::wstring& destDir) {
    std::vector<std::wstring> out;
    for (const auto& s : sources) {
        if (kind == FileOpKind::Move && EqualsPath(ParentPath(s), destDir)) {
            continue;  // moving into its own folder: nothing to do
        }
        if ((kind == FileOpKind::Copy || kind == FileOpKind::Move) && IsSameOrInside(s, destDir)) {
            continue;  // a folder cannot be copied into itself
        }
        out.push_back(s);
    }
    return out;
}

std::wstring PathAfterRenames(const std::wstring& path,
                              const std::vector<std::pair<std::wstring, std::wstring>>& renamed) {
    std::wstring now = path;
    for (const auto& [from, to] : renamed) {
        if (IsSameOrInside(from, now)) {
            now = to + now.substr(StripTrailingSlash(from).size());
        }
    }
    return now;
}

bool FileOpManager::Start(HWND notify, FileOpRequest request) {
    auto job = std::make_unique<Job>();
    job->hwnd = notify;
    job->result = std::make_unique<FileOpResult>();
    job->result->id = nextId_++;
    job->result->request = std::move(request);
    const uintptr_t th = _beginthreadex(nullptr, 0, Worker, job.get(), 0, nullptr);
    if (!th) {
        return false;
    }
    job.release();
    CloseHandle(reinterpret_cast<HANDLE>(th));
    ++running_;
    return true;
}
