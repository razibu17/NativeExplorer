#include "SevenZipReader.h"

#include <7zip/Archive/IArchive.h>
#include <7zip/IPassword.h>

namespace {

constexpr GUID InterfaceId(BYTE group, BYTE id) {
    return {0x23170F69, 0x40C1, 0x278A, {0, 0, 0, group, 0, id, 0, 0}};
}
constexpr GUID kProgress = InterfaceId(0, 0x05);
constexpr GUID kSequentialInStream = InterfaceId(3, 0x01);
constexpr GUID kSequentialOutStream = InterfaceId(3, 0x02);
constexpr GUID kInStream = InterfaceId(3, 0x03);
constexpr GUID kGetTextPassword = InterfaceId(5, 0x10);
constexpr GUID kOpenCallback = InterfaceId(6, 0x10);
constexpr GUID kExtractCallback = InterfaceId(6, 0x20);
constexpr GUID kOpenVolumeCallback = InterfaceId(6, 0x30);
constexpr GUID kInArchive = InterfaceId(6, 0x60);

using CreateObjectFn = HRESULT(WINAPI*)(const GUID* classId, const GUID* interfaceId, void** object);

// Value of a property.
struct Prop {
    PROPVARIANT v{};
    Prop() = default;
    Prop(const Prop&) = delete;
    Prop& operator=(const Prop&) = delete;
    ~Prop() {
        if (v.vt == VT_BSTR) {
            SysFreeString(v.bstrVal);
        }
    }
    std::wstring Text() const {
        return v.vt == VT_BSTR && v.bstrVal ? std::wstring(v.bstrVal, SysStringLen(v.bstrVal)) : std::wstring();
    }
    bool Number(std::uint64_t* n) const {
        if (v.vt == VT_UI8) {
            *n = v.uhVal.QuadPart;
        } else if (v.vt == VT_UI4) {
            *n = v.ulVal;
        } else {
            return false;
        }
        return true;
    }
    bool IsTrue() const { return v.vt == VT_BOOL && v.boolVal != VARIANT_FALSE; }
};

class References {
public:
    ULONG Add() { return static_cast<ULONG>(InterlockedIncrement(&n_)); }
    ULONG Remove() { return static_cast<ULONG>(InterlockedDecrement(&n_)); }

private:
    LONG n_ = 1;
};

HRESULT GivePassword(const std::wstring& password, BSTR* out) {
    *out = SysAllocStringLen(password.data(), static_cast<UINT>(password.size()));
    return *out ? S_OK : E_OUTOFMEMORY;
}

class FileStream final : public IInStream {
public:
    FileStream(HANDLE file, bool owned) : file_(file), owned_(owned) {}
    STDMETHODIMP QueryInterface(REFIID id, void** o) noexcept override {
        if (id == IID_IUnknown || id == kInStream || id == kSequentialInStream) {
            *o = static_cast<IInStream*>(this);
            AddRef();
            return S_OK;
        }
        *o = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() noexcept override { return refs_.Add(); }
    STDMETHODIMP_(ULONG) Release() noexcept override {
        const ULONG n = refs_.Remove();
        if (n == 0) {
            delete this;
        }
        return n;
    }
    STDMETHODIMP Read(void* data, UInt32 size, UInt32* processed) noexcept override {
        DWORD got = 0;
        const BOOL ok = ReadFile(file_, data, size, &got, nullptr);
        if (processed) {
            *processed = got;
        }
        return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    STDMETHODIMP Seek(Int64 offset, UInt32 origin, UInt64* position) noexcept override {
        if (origin > FILE_END) {
            return STG_E_INVALIDFUNCTION;
        }
        LARGE_INTEGER to{};
        LARGE_INTEGER now{};
        to.QuadPart = offset;
        if (!SetFilePointerEx(file_, to, &now, origin)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        if (position) {
            *position = static_cast<UInt64>(now.QuadPart);
        }
        return S_OK;
    }

private:
    ~FileStream() {
        if (owned_) {
            CloseHandle(file_);
        }
    }
    HANDLE file_;
    bool owned_;
    References refs_;
};

class OpenCallback final : public IArchiveOpenCallback, public IArchiveOpenVolumeCallback, public ICryptoGetTextPassword {
public:
    explicit OpenCallback(const SevenZipReader::Source& source) : source_(source) {}
    bool PasswordAsked() const { return asked_; }

    STDMETHODIMP QueryInterface(REFIID id, void** o) noexcept override {
        *o = nullptr;
        if (id == IID_IUnknown || id == kOpenCallback) {
            *o = static_cast<IArchiveOpenCallback*>(this);
        } else if (id == kOpenVolumeCallback) {
            *o = static_cast<IArchiveOpenVolumeCallback*>(this);
        } else if (id == kGetTextPassword) {
            *o = static_cast<ICryptoGetTextPassword*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() noexcept override { return refs_.Add(); }
    STDMETHODIMP_(ULONG) Release() noexcept override {
        const ULONG n = refs_.Remove();
        if (n == 0) {
            delete this;
        }
        return n;
    }
    STDMETHODIMP SetTotal(const UInt64*, const UInt64*) noexcept override { return S_OK; }
    STDMETHODIMP SetCompleted(const UInt64*, const UInt64*) noexcept override { return S_OK; }
    STDMETHODIMP GetProperty(PROPID id, PROPVARIANT* value) noexcept override {
        value->vt = VT_EMPTY;
        if (id == kpidName) {
            value->bstrVal = SysAllocStringLen(source_.name.data(), static_cast<UINT>(source_.name.size()));
            if (!value->bstrVal) {
                return E_OUTOFMEMORY;
            }
            value->vt = VT_BSTR;
        }
        return S_OK;
    }
    STDMETHODIMP GetStream(const wchar_t* name, IInStream** stream) noexcept override try {
        *stream = nullptr;
        const HANDLE file = name && source_.openVolume ? source_.openVolume(name) : nullptr;
        if (!file) {
            return S_FALSE;
        }
        *stream = new FileStream(file, true);
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    STDMETHODIMP CryptoGetTextPassword(BSTR* password) noexcept override {
        asked_ = true;
        *password = nullptr;
        return source_.password.empty() ? E_ABORT : GivePassword(source_.password, password);
    }

private:
    ~OpenCallback() = default;
    const SevenZipReader::Source& source_;
    bool asked_ = false;
    References refs_;
};

class OutStream final : public ISequentialOutStream {
public:
    explicit OutStream(const SevenZipReader::Output& output) : output_(output) {}
    STDMETHODIMP QueryInterface(REFIID id, void** o) noexcept override {
        if (id == IID_IUnknown || id == kSequentialOutStream) {
            *o = static_cast<ISequentialOutStream*>(this);
            AddRef();
            return S_OK;
        }
        *o = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() noexcept override { return refs_.Add(); }
    STDMETHODIMP_(ULONG) Release() noexcept override {
        const ULONG n = refs_.Remove();
        if (n == 0) {
            delete this;
        }
        return n;
    }
    STDMETHODIMP Write(const void* data, UInt32 size, UInt32* processed) noexcept override try {
        if (processed) {
            *processed = 0;
        }
        if (size && !output_.write(data, size)) {
            return E_ABORT;
        }
        if (processed) {
            *processed = size;
        }
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }

private:
    ~OutStream() = default;
    const SevenZipReader::Output& output_;
    References refs_;
};

ReadResult FromHresult(HRESULT hr) {
    if (hr == S_FALSE) {
        return {ReadStatus::Damaged, 0};
    }
    if (hr == E_OUTOFMEMORY) {
        return {ReadStatus::Failed, ERROR_NOT_ENOUGH_MEMORY};
    }
    return {ReadStatus::Failed, HRESULT_FACILITY(hr) == FACILITY_WIN32 ? static_cast<DWORD>(HRESULT_CODE(hr)) : static_cast<DWORD>(hr)};
}

class ExtractCallback final : public IArchiveExtractCallback, public ICryptoGetTextPassword {
public:
    ExtractCallback(IInArchive* archive, const std::wstring& password, const SevenZipReader::Output& output)
        : archive_(archive), password_(password), output_(output) {}
    const ReadResult& Result() const { return result_; }

    STDMETHODIMP QueryInterface(REFIID id, void** o) noexcept override {
        *o = nullptr;
        if (id == IID_IUnknown || id == kExtractCallback || id == kProgress) {
            *o = static_cast<IArchiveExtractCallback*>(this);
        } else if (id == kGetTextPassword) {
            *o = static_cast<ICryptoGetTextPassword*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() noexcept override { return refs_.Add(); }
    STDMETHODIMP_(ULONG) Release() noexcept override {
        const ULONG n = refs_.Remove();
        if (n == 0) {
            delete this;
        }
        return n;
    }
    STDMETHODIMP SetTotal(UInt64 total) noexcept override {
        total_ = total;
        return S_OK;
    }
    STDMETHODIMP SetCompleted(const UInt64* done) noexcept override try {
        return !done || output_.progress(*done, total_) ? S_OK : E_ABORT;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    STDMETHODIMP GetStream(UInt32 index, ISequentialOutStream** stream, Int32 mode) noexcept override try {
        *stream = nullptr;
        Prop encrypted;
        archive_->GetProperty(index, kpidEncrypted, &encrypted.v);
        encrypted_ = encrypted.IsTrue();
        Prop dir;
        archive_->GetProperty(index, kpidIsDir, &dir.v);
        if (mode != NArchive::NExtract::NAskMode::kExtract || dir.IsTrue()) {
            return S_OK;
        }
        if (!output_.begin(index)) {
            return E_ABORT;
        }
        *stream = new OutStream(output_);
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    STDMETHODIMP PrepareOperation(Int32) noexcept override { return S_OK; }
    STDMETHODIMP SetOperationResult(Int32 result) noexcept override {
        namespace R = NArchive::NExtract::NOperationResult;
        if (result == R::kOK) {
            return S_OK;
        }
        if (result == R::kWrongPassword || (encrypted_ && (result == R::kCRCError || result == R::kDataError))) {
            result_ = {ReadStatus::Password, 0};
        } else if (result == R::kUnsupportedMethod) {
            result_ = {ReadStatus::Failed, ERROR_NOT_SUPPORTED};
        } else {
            result_ = {ReadStatus::Damaged, 0};
        }
        return E_FAIL;  // an extraction is complete or fails
    }
    STDMETHODIMP CryptoGetTextPassword(BSTR* password) noexcept override {
        *password = nullptr;
        if (password_.empty()) {
            result_ = {ReadStatus::Password, 0};
            return E_ABORT;
        }
        return GivePassword(password_, password);
    }

private:
    ~ExtractCallback() = default;
    IInArchive* archive_;
    const std::wstring& password_;
    const SevenZipReader::Output& output_;
    std::atomic<UInt64> total_{0};
    bool encrypted_ = false;
    ReadResult result_;
    References refs_;
};

std::vector<BYTE> FormatsOf(ArchiveKind kind) {
    switch (kind) {
    case ArchiveKind::Zip:
        return {0x01};
    case ArchiveKind::SevenZip:
        return {0x07};
    case ArchiveKind::Rar:
        return {0xCC, 0x03};  // version 5, then the older ones
    case ArchiveKind::Tar:
        return {0xEE};
    case ArchiveKind::GZip:
        return {0xEF};
    default:
        return {};
    }
}

// Unix file type other than file or folder, in the high part of the attributes.
bool IsSpecialUnixFile(std::uint32_t mode) {
    const std::uint32_t type = mode & 0xF000;
    return type != 0 && type != 0x8000 && type != 0x4000;
}

}  // namespace

struct SevenZipReader::State {
    CreateObjectFn create = nullptr;
    ComPtr<IInArchive> archive;
    Source source;
    ArchiveKind kind = ArchiveKind::Zip;
    std::uint32_t count = 0;
};

SevenZipReader::SevenZipReader() : s_(std::make_unique<State>()) {}

SevenZipReader::~SevenZipReader() {
    Close();
}

ReadResult SevenZipReader::Load(const std::wstring& dll) {
    // Never unloaded: the process ends after one archive.
    const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);  // for what it needs
    s_->create = module ? reinterpret_cast<CreateObjectFn>(GetProcAddress(module, "CreateObject")) : nullptr;
    return {s_->create ? ReadStatus::Ok : ReadStatus::NoEngine, 0};
}

ReadResult SevenZipReader::Open(ArchiveKind kind, Source source) {
    Close();
    s_->source = std::move(source);
    s_->kind = kind;
    ReadResult result{ReadStatus::Unsupported, 0};
    for (const BYTE format : FormatsOf(kind)) {
        const GUID classId = {0x23170F69, 0x40C1, 0x278A, {0x10, 0, 0, 1, 0x10, format, 0, 0}};
        ComPtr<IInArchive> archive;
        if (FAILED(s_->create(&classId, &kInArchive, reinterpret_cast<void**>(archive.Put())))) {
            result = {ReadStatus::NoEngine, 0};
            continue;
        }
        ComPtr<IInStream> stream;
        *stream.Put() = new FileStream(s_->source.file, false);
        ComPtr<OpenCallback> callback;
        *callback.Put() = new OpenCallback(s_->source);
        stream.Get()->Seek(0, FILE_BEGIN, nullptr);
        const UInt64 maxStart = 0;  // the archive starts with the file
        const HRESULT hr = archive.Get()->Open(stream.Get(), &maxStart, callback.Get());
        if (hr == S_OK) {
            UInt32 count = 0;
            if (FAILED(archive.Get()->GetNumberOfItems(&count))) {
                return {ReadStatus::Damaged, 0};
            }
            s_->count = count;
            s_->archive = std::move(archive);
            return {};
        }
        if (callback.Get()->PasswordAsked()) {
            return {ReadStatus::Password, 0};
        }
        result = FromHresult(hr);
        Prop flags;
        std::uint64_t n = 0;
        archive.Get()->GetArchiveProperty(kpidErrorFlags, &flags.v);
        if (flags.Number(&n) && n != 0) {
            result = {ReadStatus::Damaged, 0};
        }
    }
    return result;
}

void SevenZipReader::Close() {
    if (s_->archive.Get()) {
        s_->archive.Get()->Close();
        s_->archive.Reset();
    }
    s_->count = 0;
    if (!s_->source.password.empty()) {
        SecureZeroMemory(s_->source.password.data(), s_->source.password.size() * sizeof(wchar_t));
        s_->source.password.clear();
    }
}

std::uint32_t SevenZipReader::Count() const {
    return s_->count;
}

RawEntry SevenZipReader::Entry(std::uint32_t index) const {
    IInArchive* a = s_->archive.Get();
    RawEntry e;
    Prop path, dir, size, modified, attributes, unix, symLink, hardLink, anti;
    a->GetProperty(index, kpidPath, &path.v);
    a->GetProperty(index, kpidIsDir, &dir.v);
    a->GetProperty(index, kpidSize, &size.v);
    a->GetProperty(index, kpidMTime, &modified.v);
    a->GetProperty(index, kpidAttrib, &attributes.v);
    a->GetProperty(index, kpidPosixAttrib, &unix.v);
    a->GetProperty(index, kpidSymLink, &symLink.v);
    a->GetProperty(index, kpidHardLink, &hardLink.v);
    a->GetProperty(index, kpidIsAnti, &anti.v);
    e.path = path.Text();
    e.isDir = dir.IsTrue();
    // .gz: the size is stored modulo 4 GB.
    e.sizeKnown = size.Number(&e.size) && s_->kind != ArchiveKind::GZip;
    if (modified.v.vt == VT_FILETIME) {
        e.modified = static_cast<std::uint64_t>(modified.v.filetime.dwHighDateTime) << 32 | modified.v.filetime.dwLowDateTime;
    }
    std::uint64_t n = 0;
    std::uint64_t mode = 0;
    attributes.Number(&n);
    e.attributes = static_cast<std::uint32_t>(n);
    unix.Number(&mode);
    constexpr std::uint32_t kUnixExtension = 0x8000;  // the high part holds the Unix mode
    e.link = !symLink.Text().empty() || !hardLink.Text().empty() || anti.IsTrue() ||
             (e.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || IsSpecialUnixFile(static_cast<std::uint32_t>(mode)) ||
             ((e.attributes & kUnixExtension) != 0 && IsSpecialUnixFile(e.attributes >> 16));
    return e;
}

ReadResult SevenZipReader::Extract(const std::vector<std::uint32_t>& indices, const Output& output) {
    if (indices.empty()) {
        return {};
    }
    ComPtr<ExtractCallback> callback;
    *callback.Put() = new ExtractCallback(s_->archive.Get(), s_->source.password, output);
    const HRESULT hr = s_->archive.Get()->Extract(indices.data(), static_cast<UInt32>(indices.size()), 0, callback.Get());
    if (!callback.Get()->Result().Ok()) {
        return callback.Get()->Result();
    }
    return hr == S_OK ? ReadResult{} : FromHresult(hr);
}
