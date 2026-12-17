#include "FileOps.h"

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

namespace {

std::wstring LowerKey(const std::wstring& path) {
    std::wstring s = StripTrailingSlash(path);
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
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

// Codes de succès du moteur de copie qui signifient « l'élément a réellement été traité ».
// Exclus volontairement : COPYENGINE_S_USER_IGNORED (élément ignoré) et COPYENGINE_S_MERGE
// (dossier fusionné dans un dossier existant : annuler mettrait à la corbeille ou déplacerait
// aussi le contenu qui s'y trouvait AVANT l'opération).
bool Processed(HRESULT hr) {
    return hr == S_OK || hr == COPYENGINE_S_YES || hr == COPYENGINE_S_DONT_PROCESS_CHILDREN ||
           hr == COPYENGINE_S_KEEP_BOTH || hr == COPYENGINE_S_COLLISIONRESOLVED;
}

bool Exists(const std::wstring& path) {
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring CountText(size_t n) {
    return std::to_wstring(n) + (n > 1 ? L" éléments" : L" élément");
}

// Enregistre le résultat de chaque élément de premier niveau (pas les fichiers contenus dans
// les dossiers copiés) : c'est ce qui permet d'annuler précisément l'opération.
class ProgressSink final : public IFileOperationProgressSink {
public:
    ProgressSink(FileOpResult* result, const std::vector<std::wstring>& topLevel) : result_(result) {
        for (const auto& p : topLevel) {
            top_.insert(LowerKey(p));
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
        // Entre volumes, un dossier est signalé COPYENGINE_S_NOT_HANDLED AVANT le déplacement de
        // son contenu : on ne fait que noter le candidat, vérifié une fois l'opération terminée.
        if ((Processed(hr) || hr == COPYENGINE_S_NOT_HANDLED) && IsTop(src)) {
            candidates_.push_back({Op::Move, src, ItemPath(created), {}});
        }
        return S_OK;
    }
    STDMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                              IShellItem* created) override {
        // Un élément ignoré ou fusionné ne doit surtout pas être mis à la corbeille lors d'une annulation.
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
            // created = l'élément dans la Corbeille (absent pour une suppression définitive).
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

    // À appeler après PerformOperations : ne garde que ce que le système de fichiers confirme.
    // Annuler une opération ne doit jamais s'appuyer sur un rapport de progression seul.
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

    bool IsTop(const std::wstring& path) const { return top_.empty() || top_.count(LowerKey(path)) > 0; }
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

void Run(FileOpResult& r) {
    const FileOpRequest& req = r.request;
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.Put()))) || !op) {
        r.hr = E_FAIL;
        return;
    }
    // Pas de fenêtre propriétaire : elle appartient au thread UI, et un propriétaire sur un autre
    // thread lierait les files d'entrée des deux threads (la fenêtre principale pourrait se figer).
    // Pas de FOF_NOERRORUI ni FOF_NOCONFIRMATION : erreurs et conflits sont toujours montrés.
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
        flags |= FOF_NOCONFIRMATION;  // banc d'essai automatisé uniquement, jamais dans l'application
#endif
        break;
    case FileOpKind::Delete:
        break;  // suppression définitive : la confirmation du Shell reste affichée
    }

    std::vector<std::wstring> sources = req.sources;
    if (req.kind == FileOpKind::Copy || req.kind == FileOpKind::Move) {
        sources = FilterSources(req.kind, req.sources, req.destDir);
        // Copier dans le même dossier : créer "… - Copie" au lieu d'un conflit.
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
                SHCreateDirectoryExW(nullptr, it.destDir.c_str(), nullptr);  // dossier d'origine supprimé depuis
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

    auto* sink = new ProgressSink(&r, topLevel);
    DWORD cookie = 0;
    const bool advised = SUCCEEDED(op->Advise(sink, &cookie));
    TRACE(L"  Perform kind=%d queued=%d flags=%08X\n", (int)req.kind, queued, (unsigned)flags);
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
        u.label = L"la copie de " + CountText(u.items.size());
        break;
    case FileOpKind::Move:
        u.type = UndoType::MoveBack;
        u.label = L"le déplacement de " + CountText(u.items.size());
        break;
    case FileOpKind::Recycle:
        u.type = UndoType::Restore;
        u.label = L"la suppression de " + CountText(u.items.size());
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
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
    // La fenêtre n'est jamais détruite tant qu'une opération est en cours (voir WM_CLOSE).
    if (PostMessageW(job->hwnd, WM_FILEOP_DONE, 0, reinterpret_cast<LPARAM>(job->result.get()))) {
        job->result.release();
    }
    return 0;
}

}  // namespace

std::vector<std::wstring> FilterSources(FileOpKind kind, const std::vector<std::wstring>& sources,
                                        const std::wstring& destDir) {
    std::vector<std::wstring> out;
    for (const auto& s : sources) {
        if (kind == FileOpKind::Move && EqualsPath(ParentPath(s), destDir)) {
            continue;  // déplacer vers son propre dossier : rien à faire
        }
        if ((kind == FileOpKind::Copy || kind == FileOpKind::Move) && IsSameOrInside(s, destDir)) {
            continue;  // un dossier ne peut pas être copié dans lui-même
        }
        out.push_back(s);
    }
    return out;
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
