#include "DragDrop.h"

#include "ShellOps.h"

namespace {

class FileDropTarget final : public IDropTarget {
public:
    FileDropTarget(IFileDropHost* host, int pane) : host_(host), pane_(pane) {
        CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(helper_.Put()));
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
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

    // IDropTarget
    STDMETHODIMP DragEnter(IDataObject* obj, DWORD keys, POINTL pt, DWORD* effect) override {
        if (!obj || !effect) {
            return E_INVALIDARG;
        }
        obj->AddRef();
        data_.Reset();
        *data_.Put() = obj;
        inner_.Reset();
        innerDir_.clear();
        *effect = UpdateTarget(keys, pt, *effect);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->DragEnter(host_->Window(), obj, &p, *effect);
        }
        return S_OK;
    }

    STDMETHODIMP DragOver(DWORD keys, POINTL pt, DWORD* effect) override {
        if (!effect) {
            return E_INVALIDARG;
        }
        *effect = UpdateTarget(keys, pt, *effect);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->DragOver(&p, *effect);
        }
        return S_OK;
    }

    STDMETHODIMP DragLeave() override {
        if (helper_) {
            helper_->DragLeave();
        }
        if (inner_) {
            inner_->DragLeave();
        }
        inner_.Reset();
        innerDir_.clear();
        data_.Reset();
        host_->DropLeave(pane_);
        return S_OK;
    }

    STDMETHODIMP Drop(IDataObject* obj, DWORD keys, POINTL pt, DWORD* effect) override {
        if (!obj || !effect) {
            return E_INVALIDARG;
        }
        const DWORD allowed = *effect;
        const DWORD e = UpdateTarget(keys, pt, allowed);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->Drop(obj, &p, e);
        }
        // On garde une référence : le Shell peut ré-entrer (boîtes de dialogue modales).
        AddRef();
        if (inner_ && e != DROPEFFECT_NONE) {
            ComPtr<IDropTarget> inner = std::move(inner_);
            DWORD dropEffect = allowed;
            inner->Drop(obj, keys, pt, &dropEffect);
            *effect = dropEffect;
        } else {
            if (inner_) {
                inner_->DragLeave();
            }
            *effect = DROPEFFECT_NONE;
        }
        inner_.Reset();
        innerDir_.clear();
        data_.Reset();
        host_->DropLeave(pane_);
        host_->DropCompleted(pane_);
        Release();
        return S_OK;
    }

private:
    DWORD UpdateTarget(DWORD keys, POINTL pt, DWORD allowed) {
        const std::wstring dir = host_->DropDirectory(pane_, POINT{pt.x, pt.y});
        if (!EqualsPath(dir, innerDir_)) {
            if (inner_) {
                inner_->DragLeave();
                inner_.Reset();
            }
            innerDir_ = dir;
            if (dir.empty() || !data_) {
                return DROPEFFECT_NONE;
            }
            ComPtr<IShellFolder> folder;
            if (FAILED(BindToFolder(dir, folder.Put())) || !folder) {
                return DROPEFFECT_NONE;
            }
            if (FAILED(folder->CreateViewObject(host_->Window(), IID_PPV_ARGS(inner_.Put()))) || !inner_) {
                return DROPEFFECT_NONE;
            }
            DWORD e = allowed;
            if (FAILED(inner_->DragEnter(data_.Get(), keys, pt, &e))) {
                inner_.Reset();
                return DROPEFFECT_NONE;
            }
            return e;
        }
        if (!inner_) {
            return DROPEFFECT_NONE;
        }
        DWORD e = allowed;
        if (FAILED(inner_->DragOver(keys, pt, &e))) {
            return DROPEFFECT_NONE;
        }
        return e;
    }

    LONG ref_ = 1;
    IFileDropHost* host_;
    int pane_;
    ComPtr<IDropTargetHelper> helper_;
    ComPtr<IDataObject> data_;
    ComPtr<IDropTarget> inner_;
    std::wstring innerDir_;
};

}  // namespace

IDropTarget* CreateFileDropTarget(IFileDropHost* host, int pane) {
    return new FileDropTarget(host, pane);
}

HRESULT DoFileDragDrop(HWND sourceList, const std::vector<std::wstring>& paths, POINT screenPt, DWORD* effect) {
    DWORD dummy = DROPEFFECT_NONE;
    if (!effect) {
        effect = &dummy;
    }
    *effect = DROPEFFECT_NONE;
    ComPtr<IDataObject> data;
    HRESULT hr = CreateDataObjectForPaths(sourceList, paths, data.Put());
    if (FAILED(hr) || !data) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    ComPtr<IDragSourceHelper> helper;
    if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(helper.Put()))) &&
        helper) {
        POINT pt = screenPt;
        ScreenToClient(sourceList, &pt);
        helper->InitializeFromWindow(sourceList, &pt, data.Get());
    }
    return SHDoDragDrop(sourceList, data.Get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, effect);
}
