#include "SilentVideo.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>

namespace {

template <class T>
T* Ref(T* p) {
    if (p) {
        p->AddRef();
    }
    return p;
}

bool IsSound(IMFStreamDescriptor* stream) {
    ComPtr<IMFMediaTypeHandler> handler;
    GUID type{};
    return SUCCEEDED(stream->GetMediaTypeHandler(handler.Put())) && SUCCEEDED(handler->GetMajorType(&type)) && type == MFMediaType_Audio;
}

// Passes everything on to the real source, except the sound streams.
class SilentSource : public IMFMediaSource, public IMFGetService {
public:
    explicit SilentSource(IMFMediaSource* source) { *source_.Put() = Ref(source); }

    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEventGenerator) || iid == __uuidof(IMFMediaSource)) {
            *out = static_cast<IMFMediaSource*>(this);
        } else if (iid == __uuidof(IMFGetService)) {
            *out = static_cast<IMFGetService*>(this);
        } else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG left = --refs_;
        if (!left) {
            delete this;
        }
        return left;
    }

    IFACEMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override { return source_->GetEvent(flags, event); }
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override { return source_->BeginGetEvent(callback, state); }
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override { return source_->EndGetEvent(result, event); }
    IFACEMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override {
        return source_->QueueEvent(type, extended, status, value);
    }

    IFACEMETHODIMP GetCharacteristics(DWORD* flags) override { return source_->GetCharacteristics(flags); }
    IFACEMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override {
        ComPtr<IMFPresentationDescriptor> all;
        DWORD count = 0;
        HRESULT hr = source_->CreatePresentationDescriptor(all.Put());
        if (SUCCEEDED(hr)) {
            hr = all->GetStreamDescriptorCount(&count);
        }
        std::vector<ComPtr<IMFStreamDescriptor>> kept;
        std::vector<IMFStreamDescriptor*> list;
        std::vector<bool> selected;
        for (DWORD i = 0; SUCCEEDED(hr) && i < count; ++i) {
            BOOL on = FALSE;
            ComPtr<IMFStreamDescriptor> stream;
            hr = all->GetStreamDescriptorByIndex(i, &on, stream.Put());
            if (SUCCEEDED(hr) && !IsSound(stream.Get())) {
                list.push_back(stream.Get());
                kept.push_back(std::move(stream));
                selected.push_back(on != FALSE);
            }
        }
        if (FAILED(hr)) {
            return hr;
        }
        if (list.empty()) {
            return MF_E_INVALIDMEDIATYPE;
        }
        ComPtr<IMFPresentationDescriptor> result;
        hr = MFCreatePresentationDescriptor(static_cast<DWORD>(list.size()), list.data(), result.Put());
        if (SUCCEEDED(hr)) {
            hr = all->CopyAllItems(result.Get());  // the length, in particular
        }
        for (DWORD i = 0; SUCCEEDED(hr) && i < list.size(); ++i) {
            hr = selected[i] ? result->SelectStream(i) : result->DeselectStream(i);
        }
        if (SUCCEEDED(hr)) {
            *out = result.Detach();
        }
        return hr;
    }
    // The real source gets its own description, with the same streams selected.
    IFACEMETHODIMP Start(IMFPresentationDescriptor* wanted, const GUID* format, const PROPVARIANT* position) override {
        if (!wanted) {
            return E_INVALIDARG;
        }
        ComPtr<IMFPresentationDescriptor> all;
        DWORD count = 0;
        DWORD wantedCount = 0;
        HRESULT hr = source_->CreatePresentationDescriptor(all.Put());
        if (FAILED(hr) || FAILED(hr = all->GetStreamDescriptorCount(&count)) || FAILED(hr = wanted->GetStreamDescriptorCount(&wantedCount))) {
            return hr;
        }
        for (DWORD i = 0; i < count; ++i) {
            BOOL on = FALSE;
            DWORD id = 0;
            ComPtr<IMFStreamDescriptor> stream;
            if (FAILED(hr = all->GetStreamDescriptorByIndex(i, &on, stream.Put())) || FAILED(hr = stream->GetStreamIdentifier(&id))) {
                return hr;
            }
            bool select = false;
            for (DWORD j = 0; j < wantedCount; ++j) {
                BOOL wantedOn = FALSE;
                DWORD wantedId = 0;
                ComPtr<IMFStreamDescriptor> other;
                if (SUCCEEDED(wanted->GetStreamDescriptorByIndex(j, &wantedOn, other.Put())) &&
                    SUCCEEDED(other->GetStreamIdentifier(&wantedId)) && wantedId == id) {
                    select = wantedOn != FALSE;
                }
            }
            if (FAILED(hr = select ? all->SelectStream(i) : all->DeselectStream(i))) {
                return hr;
            }
        }
        return source_->Start(all.Get(), format, position);
    }
    IFACEMETHODIMP Stop() override { return source_->Stop(); }
    IFACEMETHODIMP Pause() override { return source_->Pause(); }
    IFACEMETHODIMP Shutdown() override { return source_->Shutdown(); }

    IFACEMETHODIMP GetService(REFGUID service, REFIID iid, void** out) override {
        ComPtr<IMFGetService> services;
        const HRESULT hr = source_->QueryInterface(IID_PPV_ARGS(services.Put()));
        return FAILED(hr) ? MF_E_UNSUPPORTED_SERVICE : services->GetService(service, iid, out);
    }

private:
    virtual ~SilentSource() = default;

    ComPtr<IMFMediaSource> source_;
    std::atomic<ULONG> refs_{1};
};

class SourceExtension : public IMFMediaEngineExtension {
public:
    explicit SourceExtension(IMFMediaSource* source) { *source_.Put() = Ref(source); }

    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEngineExtension)) {
            *out = static_cast<IMFMediaEngineExtension*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG left = --refs_;
        if (!left) {
            delete this;
        }
        return left;
    }
    IFACEMETHODIMP CanPlayType(BOOL, BSTR, MF_MEDIA_ENGINE_CANPLAY* answer) override {
        *answer = MF_MEDIA_ENGINE_CANPLAY_PROBABLY;
        return S_OK;
    }
    IFACEMETHODIMP BeginCreateObject(BSTR, IMFByteStream*, MF_OBJECT_TYPE type, IUnknown** cancel, IMFAsyncCallback* callback,
                                     IUnknown* state) override {
        if (cancel) {
            *cancel = nullptr;
        }
        if (type != MF_OBJECT_MEDIASOURCE) {
            return MF_E_UNEXPECTED;
        }
        ComPtr<IMFAsyncResult> result;
        const HRESULT hr = MFCreateAsyncResult(source_.Get(), callback, state, result.Put());
        return FAILED(hr) ? hr : MFInvokeCallback(result.Get());
    }
    IFACEMETHODIMP CancelObjectCreation(IUnknown*) override { return S_OK; }
    IFACEMETHODIMP EndCreateObject(IMFAsyncResult* result, IUnknown** object) override { return result->GetObject(object); }

private:
    virtual ~SourceExtension() = default;

    ComPtr<IMFMediaSource> source_;
    std::atomic<ULONG> refs_{1};
};

bool HasSound(IMFMediaSource* source) {
    ComPtr<IMFPresentationDescriptor> all;
    DWORD count = 0;
    if (FAILED(source->CreatePresentationDescriptor(all.Put())) || FAILED(all->GetStreamDescriptorCount(&count))) {
        return false;
    }
    for (DWORD i = 0; i < count; ++i) {
        BOOL on = FALSE;
        ComPtr<IMFStreamDescriptor> stream;
        if (SUCCEEDED(all->GetStreamDescriptorByIndex(i, &on, stream.Put())) && IsSound(stream.Get())) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool OpenWithoutSound(IMFByteStream* stream, const std::wstring& path, ComPtr<IMFMediaSource>* source,
                      ComPtr<IMFMediaEngineExtension>* extension) {
    ComPtr<IMFSourceResolver> resolver;
    ComPtr<IUnknown> object;
    ComPtr<IMFMediaSource> whole;
    MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
    if (FAILED(MFCreateSourceResolver(resolver.Put())) ||
        FAILED(resolver->CreateObjectFromByteStream(stream, path.c_str(),
                                                    MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE,
                                                    nullptr, &type, object.Put())) ||
        FAILED(object->QueryInterface(IID_PPV_ARGS(whole.Put())))) {
        return false;
    }
    if (!HasSound(whole.Get())) {
        whole->Shutdown();
        return false;
    }
    *source->Put() = new SilentSource(whole.Get());
    *extension->Put() = new SourceExtension(source->Get());
    return true;
}
