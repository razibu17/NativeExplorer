#include "ArchiveHost.h"

#include "PictureLoader.h"
#include "RpaArchive.h"

#include <mutex>
#include <process.h>
#include <unordered_map>
#include <userenv.h>

#pragma comment(lib, "userenv.lib")

#ifdef FILEOPS_TEST
#include <winsock2.h>
#pragma comment(lib, "ws2_32.lib")
#endif

// Windows 10 1607 and later; not declared for our _WIN32_WINNT.
#ifndef PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY
#define PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY ProcThreadAttributeValue(14, FALSE, TRUE, FALSE)
#endif
#ifndef PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY
#define PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY ProcThreadAttributeValue(15, FALSE, TRUE, FALSE)
#endif

#ifdef FILEOPS_TEST
std::uint32_t g_testReader = 0;
std::wstring g_testReaderText;
bool g_testReaderCopy = false;
std::uint64_t g_testDiskBudget = ~0ull;
DWORD g_testPictureSilenceMs = kPictureSilenceMs;
DWORD g_testPictureBatchMs = kPictureBatchMs;
std::uint32_t g_testDecoder = 0;
#endif

namespace {

constexpr std::uint32_t kProtocol = 1;  // the local copy of the program is always of the same version
constexpr DWORD kBlock = 1u << 20;
constexpr DWORD kMaxAnswer = 4u << 20;      // largest message accepted from the reader
constexpr size_t kMaxEntryText = 32767;
constexpr size_t kMaxListBytes = 512u << 20;  // of a whole list
constexpr size_t kListBatch = 256u << 10;
constexpr int kMaxVolumes = 10000;

// To the reader
constexpr DWORD kMsgOpen = 1;
constexpr DWORD kMsgVolumeAnswer = 2;
constexpr DWORD kMsgExtract = 3;
constexpr DWORD kMsgFetch = 4;
// From the reader
constexpr DWORD kMsgVolume = 10;
constexpr DWORD kMsgOpened = 11;
constexpr DWORD kMsgEntries = 12;
constexpr DWORD kMsgListEnd = 13;
constexpr DWORD kMsgBegin = 14;
constexpr DWORD kMsgData = 15;
constexpr DWORD kMsgProgress = 16;
constexpr DWORD kMsgDone = 17;
constexpr DWORD kMsgFetchDone = 18;
constexpr std::uint32_t kNoEntry = 0xFFFFFFFF;
// Picture decoder
constexpr DWORD kMsgDecode = 30;
constexpr DWORD kMsgPicture = 31;

struct OpenRequest {
    ArchiveKind kind = ArchiveKind::Zip;
    std::uint32_t maxEntries = 0;
    bool hasIndexFile = false;  // .rpa: there is an .rpi file next to it
    std::wstring dll;
    std::wstring name;
    std::wstring password;
#ifdef FILEOPS_TEST
    std::uint32_t test = 0;
    std::wstring testText;
#endif
};

std::vector<BYTE> EncodeOpen(const OpenRequest& r) {
    WireWriter w;
    w.U32(kProtocol);
    w.U32(static_cast<std::uint32_t>(r.kind));
    w.U32(r.maxEntries);
    w.U32(r.hasIndexFile);
    w.Text(r.dll);
    w.Text(r.name);
    w.Text(r.password);
#ifdef FILEOPS_TEST
    w.U32(r.test);
    w.Text(r.testText);
#endif
    return std::move(w.bytes);
}

bool DecodeOpen(const std::vector<BYTE>& bytes, OpenRequest* r) {
    WireReader in(bytes);
    std::uint32_t protocol = 0;
    std::uint32_t kind = 0;
    if (!in.U32(&protocol) || protocol != kProtocol || !in.U32(&kind) || kind > static_cast<std::uint32_t>(ArchiveKind::Rpa) ||
        !in.U32(&r->maxEntries) || !in.Flag(&r->hasIndexFile) || !in.Text(&r->dll) || !in.Text(&r->name) ||
        !in.Text(&r->password)) {
        return false;
    }
#ifdef FILEOPS_TEST
    if (!in.U32(&r->test) || !in.Text(&r->testText)) {
        return false;
    }
#endif
    r->kind = static_cast<ArchiveKind>(kind);
    return in.AtEnd();
}

void Wipe(std::vector<BYTE>& bytes) {
    if (!bytes.empty()) {
        SecureZeroMemory(bytes.data(), bytes.size());
    }
}

std::vector<BYTE> EncodeResult(const ReadResult& result, const std::wstring& type) {
    WireWriter w;
    w.U32(static_cast<std::uint32_t>(result.status));
    w.U32(result.code);
    w.Text(type);
    return std::move(w.bytes);
}

// Only the characters of a signature: this text is displayed.
bool IsTypeName(const std::wstring& s) {
    return s.size() <= 16 && (s == L"?" || std::all_of(s.begin(), s.end(), [](wchar_t c) {
                                  return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
                                         c == L'-' || c == L'.';
                              }));
}

bool DecodeResult(const std::vector<BYTE>& bytes, ArcError* error) {
    WireReader in(bytes);
    std::uint32_t status = 0;
    std::uint32_t code = 0;
    if (!in.U32(&status) || !in.U32(&code) || !in.Text(&error->type) || !in.AtEnd() || !IsTypeName(error->type)) {
        return false;
    }
    switch (static_cast<ReadStatus>(status)) {
    case ReadStatus::Ok:
        error->status = ArcStatus::Ok;
        break;
    case ReadStatus::NoEngine:
        error->status = ArcStatus::NoEngine;
        break;
    case ReadStatus::Password:
        error->status = ArcStatus::Password;
        break;
    case ReadStatus::Damaged:
        error->status = ArcStatus::Damaged;
        break;
    case ReadStatus::Unsupported:
        error->status = ArcStatus::Unsupported;
        break;
    case ReadStatus::RunsCode:
        error->status = ArcStatus::RunsCode;
        break;
    case ReadStatus::Failed:
        error->status = ArcStatus::Failed;
        error->code = code;
        break;
    default:
        return false;
    }
    return true;
}

// =================================================================================================
// Reader process
// =================================================================================================

struct Host {
    HANDLE in = nullptr;
    HANDLE out = nullptr;
    HANDLE file = nullptr;
    HANDLE temp = nullptr;  // .tar.gz only
    std::mutex sending;     // 7-Zip reports its progress from several threads

    bool Send(DWORD type, const void* data, size_t size) {
        const std::lock_guard<std::mutex> lock(sending);
        return SendHelperMessage(out, type, data, size);
    }
    bool Send(DWORD type, const std::vector<BYTE>& data = {}) { return Send(type, data.data(), data.size()); }
    bool SendData(const void* data, size_t size) {
        const auto* p = static_cast<const BYTE*>(data);
        while (size > 0) {
            const size_t n = std::min<size_t>(size, kBlock);
            if (!Send(kMsgData, p, n)) {
                return false;
            }
            p += n;
            size -= n;
        }
        return true;
    }
    HANDLE AskVolume(const std::wstring& name) {
        WireWriter w;
        w.Text(name);
        DWORD type = 0;
        std::vector<BYTE> data;
        if (!Send(kMsgVolume, w.bytes) || !ReceiveHelperMessage(in, &type, &data) || type != kMsgVolumeAnswer) {
            return nullptr;
        }
        std::uint64_t value = 0;
        WireReader r(data);
        return r.U64(&value) ? reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value)) : nullptr;
    }
};

#ifdef FILEOPS_TEST
void TestReader(Host& host, const OpenRequest& request);
#endif

// At most 20 messages per second.
std::function<bool(std::uint64_t, std::uint64_t)> ProgressSender(Host& host) {
    auto last = std::make_shared<std::atomic<ULONGLONG>>(0);
    return [&host, last](std::uint64_t done, std::uint64_t total) {
        const ULONGLONG now = GetTickCount64();
        if (now - last->load() < 50) {
            return true;
        }
        *last = now;
        const std::uint64_t values[2] = {done, total};
        return host.Send(kMsgProgress, values, sizeof(values));
    };
}

ReadResult Unpack(Host& host, SevenZipReader& reader, SevenZipReader::Source source) {
    const std::wstring name = source.name;
    ReadResult r = reader.Open(ArchiveKind::GZip, std::move(source));
    if (!r.Ok()) {
        return r;
    }
    SevenZipReader::Output output;
    output.begin = [](std::uint32_t) { return true; };
    output.write = [&](const void* data, DWORD size) {
        DWORD written = 0;
        return WriteFile(host.temp, data, size, &written, nullptr) && written == size;
    };
    output.progress = ProgressSender(host);
    r = reader.Extract({0}, output);
    if (!r.Ok()) {
        return r;
    }
    SevenZipReader::Source tar;
    tar.file = host.temp;
    tar.name = L"inner.tar";
    return reader.Open(ArchiveKind::Tar, std::move(tar));
}

RawEntry RpaRawEntry(const RpaEntry& e) {
    RawEntry raw;
    const int size = static_cast<int>(e.name.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e.name.data(), size, nullptr, 0);
    if (n > 0) {  // otherwise the empty name is refused by the main process
        raw.path.resize(static_cast<size_t>(n));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e.name.data(), size, raw.path.data(), n);
    }
    raw.size = e.size;
    raw.sizeKnown = true;
    return raw;
}

ReadResult ExtractRpa(Host& host, const std::vector<RpaEntry>& entries, const std::vector<std::uint32_t>& indices) {
    std::vector<BYTE> buffer(kBlock);
    for (const std::uint32_t i : indices) {
        if (!host.Send(kMsgBegin, &i, sizeof(i))) {
            return {ReadStatus::Failed, ERROR_BROKEN_PIPE};
        }
        for (const auto& s : entries[i].segments) {
            if (s.prefix && !host.SendData(s.prefix->data(), s.prefix->size())) {
                return {ReadStatus::Failed, ERROR_BROKEN_PIPE};
            }
            for (std::uint64_t done = 0; done < s.length;) {
                const DWORD n = static_cast<DWORD>(std::min<std::uint64_t>(kBlock, s.length - done));
                if (!ReadFileAt(host.file, s.offset + done, buffer.data(), n)) {
                    return {ReadStatus::Failed, GetLastError()};
                }
                if (!host.SendData(buffer.data(), n)) {
                    return {ReadStatus::Failed, ERROR_BROKEN_PIPE};
                }
                done += n;
            }
        }
    }
    return {};
}

ReadResult ExtractSevenZip(Host& host, SevenZipReader& reader, const std::vector<std::uint32_t>& indices) {
    SevenZipReader::Output output;
    output.begin = [&](std::uint32_t index) { return host.Send(kMsgBegin, &index, sizeof(index)); };
    output.write = [&](const void* data, DWORD size) { return host.SendData(data, size); };
    output.progress = ProgressSender(host);
    return reader.Extract(indices, output);
}

// --- Small entries (pictures), read into memory: they are decoded elsewhere (see RunPictureHost) ---------------

bool SendEntry(Host& host, std::uint32_t index, const std::vector<BYTE>& data) {
    return host.Send(kMsgBegin, &index, sizeof(index)) && (data.empty() || host.SendData(data.data(), data.size()));
}

// False: invalid request or broken pipe. Entries that cannot be read, or are too large, are left out.
bool ServeFetch(Host& host, SevenZipReader& reader, const std::vector<RpaEntry>& rpaEntries, bool rpa,
                const std::vector<BYTE>& request, size_t count) {
    if (request.empty() || request.size() % sizeof(std::uint32_t) != 0) {
        return false;
    }
    std::vector<std::uint32_t> indices(request.size() / sizeof(std::uint32_t));
    memcpy(indices.data(), request.data(), request.size());
    for (size_t k = 0; k < indices.size(); ++k) {
        if (indices[k] >= count || (k > 0 && indices[k] <= indices[k - 1])) {
            return false;
        }
    }
    if (rpa) {
        for (const std::uint32_t i : indices) {
            const RpaEntry& e = rpaEntries[i];
            std::vector<BYTE> data;
            bool ok = e.size <= kMaxPictureBytes;
            for (const auto& s : e.segments) {
                if (!ok) {
                    break;
                }
                if (s.prefix) {
                    data.insert(data.end(), s.prefix->begin(), s.prefix->end());
                }
                const size_t at = data.size();
                ok = data.size() + s.length <= kMaxPictureBytes;
                if (ok && s.length > 0) {
                    data.resize(at + static_cast<size_t>(s.length));
                    ok = ReadFileAt(host.file, s.offset, data.data() + at, static_cast<DWORD>(s.length));
                }
            }
            if (ok && !SendEntry(host, i, data)) {
                return false;
            }
        }
        return host.Send(kMsgFetchDone);
    }
    // One extraction for all of them: a "solid" archive is decompressed only once.
    std::vector<BYTE> data;
    bool tooBig = false;
    bool broken = false;
    std::uint32_t current = kNoEntry;
    std::uint32_t last = kNoEntry;  // last entry done
    const auto finish = [&] {
        if (current == kNoEntry) {
            return true;
        }
        const bool sent = tooBig || SendEntry(host, current, data);
        last = current;
        current = kNoEntry;
        data.clear();
        tooBig = false;
        return sent;
    };
    SevenZipReader::Output output;
    output.begin = [&](std::uint32_t index) {
        broken = !finish();
        current = index;
        return !broken;
    };
    output.write = [&](const void* p, DWORD size) {
        if (data.size() + size > kMaxPictureBytes) {
            tooBig = true;  // a "decompression bomb" is not read to its end
            data.clear();
            return false;
        }
        const auto* b = static_cast<const BYTE*>(p);
        data.insert(data.end(), b, b + size);
        return true;
    };
    output.progress = ProgressSender(host);
    for (;;) {
        std::vector<std::uint32_t> rest;
        for (const std::uint32_t i : indices) {
            if (last == kNoEntry || i > last) {
                rest.push_back(i);
            }
        }
        if (rest.empty()) {
            break;
        }
        const std::uint32_t before = last;
        // An entry that fails (damaged, password…) ends the extraction: it is sent as far as it went, and the
        // decoder does not recognize it. The extraction then goes on after it.
        reader.Extract(rest, output);
        if (broken || !finish()) {
            return false;
        }
        if (last == before) {
            break;  // no progress: the others cannot be read either
        }
    }
    return host.Send(kMsgFetchDone);
}

void Serve(Host& host) {
    DWORD type = 0;
    std::vector<BYTE> data;
    OpenRequest request;
    const bool valid = ReceiveHelperMessage(host.in, &type, &data) && type == kMsgOpen && DecodeOpen(data, &request);
    Wipe(data);
    if (!valid) {
        return;
    }
#ifdef FILEOPS_TEST
    if (request.test) {
        TestReader(host, request);
        return;
    }
#endif
    const bool rpa = request.kind == ArchiveKind::Rpa;
    SevenZipReader reader;
    std::vector<RpaEntry> rpaEntries;
    std::wstring rpaType;
    ReadResult result;
    if (rpa) {
        const RpaType t = IdentifyRpa(host.file, request.hasIndexFile);
        rpaType = t.name;
        DWORD code = 0;
        bool runsCode = false;
        if (!t.supported) {
            result.status = ReadStatus::Unsupported;
        } else if (!ReadRpaIndex(host.file, &rpaEntries, &code, &runsCode)) {
            result = {code ? ReadStatus::Failed : runsCode ? ReadStatus::RunsCode : ReadStatus::Damaged, code};
        }
    } else {
        SevenZipReader::Source source;
        source.file = host.file;
        source.name = request.name;
        source.password = request.password;
        source.openVolume = [&](const std::wstring& name) { return host.AskVolume(name); };
        result = reader.Load(request.dll);
        if (result.Ok()) {
            result = request.kind == ArchiveKind::TarGz ? Unpack(host, reader, std::move(source))
                                                        : reader.Open(request.kind, std::move(source));
        }
    }
    if (!request.password.empty()) {
        SecureZeroMemory(request.password.data(), request.password.size() * sizeof(wchar_t));
    }
    if (!host.Send(kMsgOpened, EncodeResult(result, rpaType)) || !result.Ok()) {
        return;
    }

    const size_t count = rpa ? rpaEntries.size() : reader.Count();
    const size_t listed = request.maxEntries ? std::min<size_t>(count, request.maxEntries) : count;
    WireWriter batch;
    for (size_t i = 0; i < listed; ++i) {
        EncodeEntry(batch, rpa ? RpaRawEntry(rpaEntries[i]) : reader.Entry(static_cast<std::uint32_t>(i)));
        if (batch.bytes.size() >= kListBatch) {
            if (!host.Send(kMsgEntries, batch.bytes)) {
                return;
            }
            batch.bytes.clear();
        }
    }
    const std::uint32_t truncated = listed < count;
    if ((!batch.bytes.empty() && !host.Send(kMsgEntries, batch.bytes)) || !host.Send(kMsgListEnd, &truncated, sizeof(truncated))) {
        return;
    }

    // Small entries, as many times as wanted; or one extraction, which ends the reader.
    for (;;) {
        if (!ReceiveHelperMessage(host.in, &type, &data)) {
            return;  // only the list was wanted
        }
        if (type != kMsgFetch) {
            break;
        }
        if (!ServeFetch(host, reader, rpaEntries, rpa, data, count)) {
            return;
        }
    }
    if (type != kMsgExtract || data.size() % sizeof(std::uint32_t) != 0) {
        return;
    }
    std::vector<std::uint32_t> indices(data.size() / sizeof(std::uint32_t));
    if (!indices.empty()) {
        memcpy(indices.data(), data.data(), data.size());
    }
    if (std::any_of(indices.begin(), indices.end(), [&](std::uint32_t i) { return i >= count; })) {
        return;
    }
    result = rpa ? ExtractRpa(host, rpaEntries, indices) : ExtractSevenZip(host, reader, indices);
    host.Send(kMsgDone, EncodeResult(result, rpaType));
}

// =================================================================================================
// Sandbox
// =================================================================================================

constexpr wchar_t kProfile[] = L"NativeExplorer.ArchiveReader";

SRWLOCK g_sandboxLock = SRWLOCK_INIT;
HANDLE g_profileInUse = nullptr;  // exists as long as a window of the user has registered the sandbox
std::wstring g_copyDir;
std::wstring g_copyPath;
HANDLE g_copyLock = INVALID_HANDLE_VALUE;  // nobody can change the copy while it is open

struct Sid {
    PSID p = nullptr;
    ~Sid() {
        if (p) {
            FreeSid(p);
        }
    }
};

// The registration is shared by all the windows of the user: one at a time may change it.
class RegistrationLock {
public:
    RegistrationLock() : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\NativeExplorer.ArchiveReader.Lock")) {
        const DWORD r = mutex_ ? WaitForSingleObject(mutex_, 15000) : WAIT_FAILED;
        owned_ = r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
    }
    RegistrationLock(const RegistrationLock&) = delete;
    RegistrationLock& operator=(const RegistrationLock&) = delete;
    ~RegistrationLock() {
        if (owned_) {
            ReleaseMutex(mutex_);
        }
        if (mutex_) {
            CloseHandle(mutex_);
        }
    }
    bool Owned() const { return owned_; }

private:
    HANDLE mutex_;
    bool owned_ = false;
};
constexpr wchar_t kInUse[] = L"Local\\NativeExplorer.ArchiveReader.InUse";

// Windows does not start a process in a sandbox that is not registered. Done once: Windows writes files and
// registry keys for it, and refuses if it is already busy with them. again: the registration has disappeared.
bool RegisterSandbox(bool again) {
    const RegistrationLock lock;
    if (!lock.Owned()) {
        SetLastError(ERROR_TIMEOUT);
        return false;
    }
    if (g_profileInUse && !again) {
        return true;
    }
    HRESULT hr = S_OK;
    for (int attempt = 0; attempt < 40; ++attempt) {  // 2 s: an antivirus can hold the files for a moment
        Sid sid;
        hr = CreateAppContainerProfile(kProfile, L"Native Explorer archive reader", L"Native Explorer archive reader", nullptr,
                                       0, &sid.p);
        if (SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
            if (!g_profileInUse) {
                g_profileInUse = CreateSemaphoreW(nullptr, 0, 1, kInUse);
            }
            return true;
        }
        Sleep(50);
    }
    SetLastError(HRESULT_FACILITY(hr) == FACILITY_WIN32 ? static_cast<DWORD>(HRESULT_CODE(hr)) : ERROR_INTERNAL_ERROR);
    return false;
}

// Windows refuses to start a sandboxed process from some places, such as a network share: a copy of this
// program in the temporary folder is used then.
std::wstring LocalCopy() {
    AcquireSRWLockExclusive(&g_sandboxLock);
    if (g_copyPath.empty()) {
        const std::wstring dir = NewArchiveTempDir();
        const std::wstring exe = ProgramPath();
        const std::wstring copy = JoinPath(dir, L"ArchiveReader.exe");
        if (!dir.empty() && !exe.empty() && CopyFileW(exe.c_str(), copy.c_str(), TRUE)) {
            g_copyLock = CreateFileW(copy.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (g_copyLock != INVALID_HANDLE_VALUE) {
                g_copyDir = dir;
                g_copyPath = copy;
            }
        }
    }
    const std::wstring path = g_copyPath;
    ReleaseSRWLockExclusive(&g_sandboxLock);
    return path;
}

HANDLE CreateReaderJob() {
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        return nullptr;
    }
    MEMORYSTATUSEX memory{sizeof(memory)};
    GlobalMemoryStatusEx(&memory);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                              JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    // Large on purpose: a 7z archive can need as much as its dictionary.
    limits.JobMemoryLimit = static_cast<SIZE_T>(std::max<std::uint64_t>(memory.ullTotalPhys / 2, 2ull << 30));
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{JOB_OBJECT_UILIMIT_ALL};
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui))) {
        const DWORD error = GetLastError();
        CloseHandle(job);
        SetLastError(error);
        return nullptr;
    }
    return job;
}

// lessPrivileged: a "less privileged" AppContainer (the archive reader), which cannot use COM nor read most of the
// registry. Otherwise an ordinary one (the picture decoder), like the apps of the Microsoft Store.
bool StartSandboxed(const std::wstring& args, const std::vector<HANDLE>& handles, HANDLE job, PROCESS_INFORMATION* pi,
                    bool lessPrivileged = true) {
    DWORD64 mitigations =
        PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_FONT_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON;
    DWORD noChild = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    DWORD strict = PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT;  // "less privileged" AppContainer
    // No console: a console would be another process.
    constexpr DWORD kFlags = DETACHED_PROCESS;
    Sid sid;
    if (FAILED(DeriveAppContainerSidFromAppContainerName(kProfile, &sid.p))) {
        SetLastError(ERROR_INTERNAL_ERROR);
        return false;
    }
    bool again = false;
    DWORD error = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!RegisterSandbox(again)) {
            return false;
        }
        SECURITY_CAPABILITIES capabilities{};
        capabilities.AppContainerSid = sid.p;
        std::vector<HelperAttribute> attributes = {
            {PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof(capabilities)},
            {PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigations, sizeof(mitigations)},
            {PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &noChild, sizeof(noChild)},
            {PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job)},
        };
        if (lessPrivileged) {
            attributes.push_back({PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY, &strict, sizeof(strict)});
        }
        AcquireSRWLockShared(&g_sandboxLock);
        std::wstring exe = g_copyPath;
        ReleaseSRWLockShared(&g_sandboxLock);
#ifdef FILEOPS_TEST
        if (g_testReaderCopy) {
            exe = LocalCopy();
        }
#endif
        const bool copy = !exe.empty();
        if (!copy) {
            exe = ProgramPath();
        }
        if (exe.empty()) {
            return false;
        }
        if (StartHelper(exe, args, handles, attributes, kFlags, pi)) {
            return true;
        }
        error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) {
            again = true;  // removed by something else, such as a cleaning tool
            continue;
        }
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) {
            Sleep(100);  // Windows or an antivirus is busy with these files
            continue;
        }
        if (copy || LocalCopy().empty()) {
            break;
        }
    }
    SetLastError(error);
    return false;
}

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { Close(); }
    void Close() {
        if (h && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        h = nullptr;
    }
    bool Ok() const { return h && h != INVALID_HANDLE_VALUE; }
};

// Duplicates h into an inheritable handle with these rights only.
bool Inheritable(HANDLE h, DWORD access, Handle* out) {
    return DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &out->h, access, TRUE, 0) != FALSE;
}

std::wstring Lower(std::wstring s) {
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

}  // namespace

int RunArchiveHost(int argc, LPWSTR* argv) {
    if (argc != 6) {
        return 1;
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    Host host;
    host.in = HandleFromArg(argv[2], FILE_TYPE_PIPE);
    host.out = HandleFromArg(argv[3], FILE_TYPE_PIPE);
    host.file = HandleFromArg(argv[4], FILE_TYPE_DISK);
    host.temp = wcscmp(argv[5], L"0") == 0 ? nullptr : HandleFromArg(argv[5], FILE_TYPE_DISK);
    if (!host.in || !host.out || !host.file) {
        return 1;
    }
    try {
        Serve(host);
    } catch (const std::bad_alloc&) {
        host.Send(kMsgDone, EncodeResult({ReadStatus::Failed, ERROR_NOT_ENOUGH_MEMORY}, {}));
    } catch (const std::exception&) {
        return 1;  // the main process sees that the pipe is closed
    }
    // Ends here, without running anything else of 7z.dll.
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

void EncodeEntry(WireWriter& out, const RawEntry& e) {
    out.Text(e.path.size() > kMaxEntryText ? std::wstring() : e.path);
    out.U32((e.isDir ? 1u : 0u) | (e.link ? 2u : 0u) | (e.sizeKnown ? 4u : 0u));
    out.U64(e.size);
    out.U64(e.modified);
    out.U32(e.attributes);
}

bool DecodeEntries(const std::vector<BYTE>& bytes, std::vector<RawEntry>* entries) {
    WireReader in(bytes);
    while (!in.AtEnd()) {
        RawEntry e;
        std::uint32_t flags = 0;
        if (!in.Text(&e.path) || e.path.size() > kMaxEntryText || !in.U32(&flags) || flags > 7 || !in.U64(&e.size) ||
            !in.U64(&e.modified) || !in.U32(&e.attributes)) {
            return false;
        }
        e.isDir = (flags & 1) != 0;
        e.link = (flags & 2) != 0;
        e.sizeKnown = (flags & 4) != 0;
        entries->push_back(std::move(e));
    }
    return true;
}

ArchiveKind ArchiveKindOf(const std::wstring& name) {
    const std::wstring s = Lower(name);
    const std::pair<const wchar_t*, ArchiveKind> kinds[] = {
        {L".tar.gz", ArchiveKind::TarGz}, {L".tgz", ArchiveKind::TarGz}, {L".zip", ArchiveKind::Zip},
        {L".7z", ArchiveKind::SevenZip},  {L".rar", ArchiveKind::Rar},   {L".tar", ArchiveKind::Tar},
        {L".rpa", ArchiveKind::Rpa}};
    for (const auto& [ext, kind] : kinds) {
        if (s.ends_with(ext)) {
            return kind;
        }
    }
    return ArchiveKind::GZip;
}

bool IsVolumeName(const std::wstring& archiveName, const std::wstring& wanted) {
    const std::wstring archive = Lower(archiveName);
    const std::wstring name = Lower(wanted);
    if (!IsValidFileName(wanted) || name == archive) {
        return false;
    }
    const ArchiveKind kind = ArchiveKindOf(archive);
    if (kind != ArchiveKind::Rar && kind != ArchiveKind::Zip) {
        return false;
    }
    auto digits = [](const std::wstring& s) {
        return !s.empty() && s.size() <= 6 && std::all_of(s.begin(), s.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
    };
    std::wstring stem = archive.substr(0, archive.size() - 4);
    if (kind == ArchiveKind::Zip) {  // a.z01, a.z02… a.zip
        return name.starts_with(stem + L".z") && digits(name.substr(stem.size() + 2));
    }
    // a.part1.rar, a.part2.rar…
    if (const size_t part = stem.rfind(L".part"); part != std::wstring::npos && digits(stem.substr(part + 5))) {
        stem = stem.substr(0, part + 5);
        return name.starts_with(stem) && name.ends_with(L".rar") && name.size() > stem.size() + 4 &&
               digits(name.substr(stem.size(), name.size() - stem.size() - 4));
    }
    // a.rar, a.r00… a.r99, a.s00…
    const std::wstring end = name.starts_with(stem + L".") ? name.substr(stem.size() + 1) : std::wstring();
    return end.size() == 3 && end[0] >= L'r' && end[0] <= L'z' && digits(end.substr(1));
}

std::uint64_t DiskBudget(const std::wstring& dir) {
#ifdef FILEOPS_TEST
    if (g_testDiskBudget != ~0ull) {
        return g_testDiskBudget;
    }
#endif
    ULARGE_INTEGER available{};
    ULARGE_INTEGER total{};
    if (!GetDiskFreeSpaceExW(dir.c_str(), &available, &total, nullptr)) {
        return ~0ull;  // unknown: Windows reports a full disk when it happens
    }
    const std::uint64_t reserve = std::min<std::uint64_t>(1ull << 30, total.QuadPart / 20);
    return available.QuadPart > reserve ? available.QuadPart - reserve : 0;
}

// --- Picture decoder process ---------------------------------------------------------------------------------

namespace {

// Request: maxWidth, maxHeight, the length of the extension (characters), the extension, then the bytes.
std::vector<BYTE> EncodeDecode(UINT maxW, UINT maxH, const std::wstring& extension, const std::vector<BYTE>& bytes) {
    WireWriter w;
    w.U32(maxW);
    w.U32(maxH);
    w.Text(extension);
#ifdef FILEOPS_TEST
    w.U32(g_testDecoder);
    w.Text(g_testReaderText);
#endif
    w.bytes.insert(w.bytes.end(), bytes.begin(), bytes.end());
    return std::move(w.bytes);
}

constexpr size_t kMaxExtension = 16;

#ifdef FILEOPS_TEST
void TestDecoder(HANDLE out, std::uint32_t test, const std::wstring& text, UINT maxW, UINT maxH);
#endif

}  // namespace

int RunPictureHost(int argc, LPWSTR* argv) {
    if (argc != 4) {
        return 1;
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    const HANDLE in = HandleFromArg(argv[2], FILE_TYPE_PIPE);
    const HANDLE out = HandleFromArg(argv[3], FILE_TYPE_PIPE);
    if (!in || !out || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {  // the decoders are COM objects
        return 1;
    }
    DWORD type = 0;
    std::vector<BYTE> data;
    while (ReceiveHelperMessage(in, &type, &data, static_cast<DWORD>(kMaxPictureBytes) + 4096) && type == kMsgDecode) {
        WireReader in(data);
        std::uint32_t maxW = 0;
        std::uint32_t maxH = 0;
        std::wstring extension;
        if (!in.U32(&maxW) || !in.U32(&maxH) || !in.Text(&extension) || extension.size() > kMaxExtension || maxW == 0 ||
            maxH == 0 || maxW > kMaxPictureBox || maxH > kMaxPictureBox ||
            static_cast<std::uint64_t>(maxW) * maxH > kMaxPicturePixels) {
            break;
        }
#ifdef FILEOPS_TEST
        std::uint32_t test = 0;
        std::wstring text;
        if (!in.U32(&test) || !in.Text(&text)) {
            break;
        }
        if (test) {
            TestDecoder(out, test, text, maxW, maxH);
            continue;
        }
#endif
        const size_t at = in.Used();
        DecodedPicture picture;
        if (!DecodePicture(data.data() + at, data.size() - at, extension, maxW, maxH, &picture.width, &picture.height,
                           &picture.pixels)) {
            picture = {};
        }
        WireWriter answer;
        answer.U32(picture.width);
        answer.U32(picture.height);
        answer.bytes.insert(answer.bytes.end(), picture.pixels.begin(), picture.pixels.end());
        if (!SendHelperMessage(out, kMsgPicture, answer.bytes)) {
            break;
        }
    }
    CoUninitialize();
    return 0;
}

// =================================================================================================
// Main process
// =================================================================================================

struct SandboxProcess {
    Handle process;
    Handle job;
    Handle toReader;
    Handle fromReader;
    Handle stop;
    Handle watcher;
    std::wstring tempDir;  // .tar.gz
    const std::atomic<bool>* cancel = nullptr;
    std::atomic<bool> diskFull{false};
    std::atomic<ULONGLONG> deadline{0};  // pictures: the reader must have answered by then (0 = none)

    // Ends the reader if the user cancels, even if it does not answer, or if it is filling the disk, or if it takes
    // too long over pictures.
    static unsigned __stdcall Watch(void* arg) {
        auto* p = static_cast<SandboxProcess*>(arg);
        while (WaitForSingleObject(p->stop.h, 50) == WAIT_TIMEOUT) {
            const bool full = !p->tempDir.empty() && DiskBudget(p->tempDir) == 0;
            if (full) {
                p->diskFull = true;
            }
            const ULONGLONG until = p->deadline;
            if (full || *p->cancel || (until && GetTickCount64() > until)) {
                TerminateJobObject(p->job.h, 1);
                break;
            }
        }
        return 0;
    }

    ~SandboxProcess() {
        if (watcher.Ok()) {
            SetEvent(stop.h);
            WaitForSingleObject(watcher.h, INFINITE);
        }
        if (job.Ok()) {
            TerminateJobObject(job.h, 1);
        }
        if (process.Ok()) {
            WaitForSingleObject(process.h, 5000);  // its files can then be removed
        }
        fromReader.Close();
        toReader.Close();
        if (!tempDir.empty()) {
            RemoveDirectoryW(tempDir.c_str());
        }
    }
};

struct ArchiveHostClient::Process : SandboxProcess {};
struct PictureHostClient::Process : SandboxProcess {};

ArchiveHostClient::ArchiveHostClient(ArcProgress& progress) : progress_(progress) {}
ArchiveHostClient::~ArchiveHostClient() = default;

ArcError ArchiveHostClient::Stopped() {
    const bool full = p_ && p_->diskFull;
    p_.reset();
    if (progress_.cancel) {
        return {ArcStatus::Cancelled, 0, {}, {}};
    }
    return full ? ArcError{ArcStatus::Failed, ERROR_DISK_FULL, {}, {}} : ArcError{ArcStatus::ReaderStopped, 0, {}, {}};
}

ArcError ArchiveHostClient::Open(const std::wstring& dll, const std::wstring& archive, const std::wstring& password,
                                 size_t maxEntries) {
    archive_ = archive;
    kind_ = ArchiveKindOf(FileNameOf(archive));
    if (kind_ != ArchiveKind::Rpa && dll.empty()) {
        return {ArcStatus::NoEngine, 0, {}, {}};
    }
    Handle file;
    file.h = CreateFileW(archive.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!file.Ok()) {
        return {ArcStatus::Failed, GetLastError(), archive, {}};
    }
    p_ = std::make_unique<Process>();
    p_->cancel = &progress_.cancel;
    auto failed = [this](ArcStatus status, DWORD code) {
        p_.reset();
        return ArcError{status, code, {}, {}};
    };

    Handle temp;
    Handle sharedTemp;
    if (kind_ == ArchiveKind::TarGz) {
        p_->tempDir = NewArchiveTempDir();
        if (p_->tempDir.empty()) {
            return failed(ArcStatus::Failed, ERROR_CANNOT_MAKE);
        }
        temp.h = CreateFileW(JoinPath(p_->tempDir, L"inner.tar").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (!temp.Ok() || !Inheritable(temp.h, FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &sharedTemp)) {
            return failed(ArcStatus::Failed, GetLastError());
        }
    }
    Handle sharedFile;
    Handle readerIn;
    Handle readerOut;
    if (!Inheritable(file.h, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &sharedFile) ||
        !CreatePipe(&readerIn.h, &p_->toReader.h, nullptr, 0) || !CreatePipe(&p_->fromReader.h, &readerOut.h, nullptr, kBlock) ||
        !SetHandleInformation(readerIn.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
        !SetHandleInformation(readerOut.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        return failed(ArcStatus::Failed, GetLastError());
    }
    p_->job.h = CreateReaderJob();
    if (!p_->job.Ok()) {
        return failed(ArcStatus::NoSandbox, GetLastError());
    }
    std::vector<HANDLE> handles = {readerIn.h, readerOut.h, sharedFile.h};
    if (sharedTemp.Ok()) {
        handles.push_back(sharedTemp.h);
    }
    const std::wstring args = std::wstring(kArchiveHostArg) + L" " + HandleArg(readerIn.h) + L" " + HandleArg(readerOut.h) + L" " +
                              HandleArg(sharedFile.h) + L" " + HandleArg(sharedTemp.h);
    PROCESS_INFORMATION pi{};
    if (!StartSandboxed(args, handles, p_->job.h, &pi)) {
        return failed(ArcStatus::NoSandbox, GetLastError());
    }
    CloseHandle(pi.hThread);
    p_->process.h = pi.hProcess;
    // Only the reader keeps its ends: a pipe then closes when it dies.
    readerIn.Close();
    readerOut.Close();
    p_->stop.h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (p_->stop.Ok()) {
        p_->watcher.h = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, Process::Watch, p_.get(), 0, nullptr));
    }
    if (!p_->watcher.Ok()) {
        return failed(ArcStatus::Failed, ERROR_NOT_ENOUGH_MEMORY);
    }

    OpenRequest request;
    request.kind = kind_;
    request.maxEntries = static_cast<std::uint32_t>(maxEntries);
    if (kind_ == ArchiveKind::Rpa) {
        request.hasIndexFile =
            GetFileAttributesW((archive.substr(0, archive.size() - 4) + L".rpi").c_str()) != INVALID_FILE_ATTRIBUTES;
    }
    request.dll = dll;
    request.name = FileNameOf(archive);
    request.password = password;
#ifdef FILEOPS_TEST
    request.test = g_testReader;
    request.testText = g_testReaderText;
#endif
    std::vector<BYTE> bytes = EncodeOpen(request);
    const bool sent = SendHelperMessage(p_->toReader.h, kMsgOpen, bytes);
    Wipe(bytes);
    SecureZeroMemory(request.password.data(), request.password.size() * sizeof(wchar_t));
    if (!sent) {
        return Stopped();
    }

    DWORD type = 0;
    for (int volumes = 0;;) {
        if (!ReceiveHelperMessage(p_->fromReader.h, &type, &bytes, kMaxAnswer)) {
            return Stopped();
        }
        if (type == kMsgProgress && kind_ == ArchiveKind::TarGz) {
            if (!ReadProgress(bytes)) {
                return Stopped();
            }
            continue;
        }
        if (type != kMsgVolume) {
            break;
        }
        if (++volumes > kMaxVolumes || !AnswerVolume(bytes)) {
            return Stopped();
        }
    }
    ArcError result;
    if (type != kMsgOpened && type != kMsgDone) {
        return Stopped();
    }
    if (!DecodeResult(bytes, &result) || (type == kMsgDone && result.Ok()) ||
        result.type.empty() == (kind_ == ArchiveKind::Rpa && type == kMsgOpened)) {
        return Stopped();
    }
    type_ = result.type;
    if (!result.Ok()) {
        p_.reset();
        return result;
    }
    size_t listBytes = 0;
    for (;;) {
        if (!ReceiveHelperMessage(p_->fromReader.h, &type, &bytes, kMaxAnswer)) {
            return Stopped();
        }
        if (type == kMsgListEnd) {
            break;
        }
        if (type == kMsgDone && DecodeResult(bytes, &result) && !result.Ok()) {  // out of memory
            p_.reset();
            return result;
        }
        listBytes += bytes.size();
        if (type != kMsgEntries || listBytes > kMaxListBytes || !DecodeEntries(bytes, &entries_) ||
            (maxEntries && entries_.size() > maxEntries)) {
            return Stopped();
        }
    }
    WireReader in(bytes);
    if (!in.Flag(&truncated_) || !in.AtEnd()) {
        return Stopped();
    }
    return progress_.cancel ? Stopped() : ArcError{};
}

bool ArchiveHostClient::ReadProgress(const std::vector<BYTE>& message) {
    std::uint64_t done = 0;
    std::uint64_t total = 0;
    WireReader in(message);
    if (!in.U64(&done) || !in.U64(&total) || !in.AtEnd()) {
        return false;
    }
    progress_.total = total;
    progress_.done = std::min(done, total);
    return true;
}

// The reader needs another part of the archive. It gets a read-only handle, or nothing.
bool ArchiveHostClient::AnswerVolume(const std::vector<BYTE>& request) {
    WireReader in(request);
    std::wstring name;
    if (!in.Text(&name) || !in.AtEnd()) {
        return false;
    }
    HANDLE theirs = nullptr;
    if (IsVolumeName(FileNameOf(archive_), name)) {
        Handle file;
        file.h = CreateFileW(JoinPath(ParentPath(archive_), name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        if (file.Ok() && GetFileType(file.h) == FILE_TYPE_DISK && GetFileInformationByHandle(file.h, &info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            if (!DuplicateHandle(GetCurrentProcess(), file.h, p_->process.h, &theirs,
                                 FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, FALSE, 0)) {
                theirs = nullptr;
            }
        }
    }
    WireWriter w;
    w.U64(reinterpret_cast<UINT_PTR>(theirs));
    return SendHelperMessage(p_->toReader.h, kMsgVolumeAnswer, w.bytes);
}

ArcError ArchiveHostClient::Extract(const std::vector<std::uint32_t>& indices, const Sink& sink) {
    if (indices.empty()) {
        return {};
    }
    if (!p_ || !SendHelperMessage(p_->toReader.h, kMsgExtract, indices.data(), indices.size() * sizeof(std::uint32_t))) {
        return Stopped();
    }
    size_t next = 0;             // the reader must follow the order of the request
    std::uint64_t left = 0;      // of the current entry
    bool limited = false;
    bool open = false;
    DWORD type = 0;
    std::vector<BYTE> bytes;
    for (;;) {
        if (!ReceiveHelperMessage(p_->fromReader.h, &type, &bytes, kMaxAnswer)) {
            return Stopped();
        }
        ArcError e;
        if (type == kMsgBegin) {
            std::uint32_t index = 0;
            WireReader in(bytes);
            if (!in.U32(&index) || !in.AtEnd() || next >= indices.size() || indices[next] != index) {
                return Stopped();
            }
            ++next;
            open = true;
            limited = entries_[index].sizeKnown;
            left = entries_[index].size;
            e = sink.begin(index);
        } else if (type == kMsgData) {
            if (!open || bytes.empty() || (limited && bytes.size() > left)) {
                return Stopped();
            }
            left -= limited ? bytes.size() : 0;
            e = sink.write(bytes.data(), static_cast<DWORD>(bytes.size()));
        } else if (type == kMsgProgress) {
            if (!ReadProgress(bytes)) {
                return Stopped();
            }
        } else if (type == kMsgDone) {
            if (!DecodeResult(bytes, &e) || (e.Ok() && next != indices.size())) {
                return Stopped();
            }
            p_.reset();
            return progress_.cancel ? ArcError{ArcStatus::Cancelled, 0, {}, {}} : e;
        } else {
            return Stopped();
        }
        if (!e.Ok()) {
            p_.reset();
            return e;
        }
        if (progress_.cancel) {
            return Stopped();
        }
    }
}

namespace {

DWORD PictureSilence() {
#ifdef FILEOPS_TEST
    return g_testPictureSilenceMs;
#else
    return kPictureSilenceMs;
#endif
}

}  // namespace

ArcError ArchiveHostClient::Fetch(const std::vector<std::uint32_t>& indices,
                                  const std::function<void(std::uint32_t index, std::vector<BYTE>& bytes)>& done) {
    if (indices.empty()) {
        return {};
    }
    if (!p_) {
        return Stopped();
    }
    for (size_t k = 0; k < indices.size(); ++k) {
        if (indices[k] >= entries_.size() || entries_[indices[k]].isDir || (k > 0 && indices[k] <= indices[k - 1])) {
            return {ArcStatus::Failed, ERROR_INVALID_PARAMETER, {}, {}};
        }
    }
#ifdef FILEOPS_TEST
    const ULONGLONG end = GetTickCount64() + g_testPictureBatchMs;
#else
    const ULONGLONG end = GetTickCount64() + kPictureBatchMs;
#endif
    const auto arm = [&] { p_->deadline = std::min(end, GetTickCount64() + PictureSilence()); };
    arm();
    if (!SendHelperMessage(p_->toReader.h, kMsgFetch, indices.data(), indices.size() * sizeof(std::uint32_t))) {
        return Stopped();
    }
    size_t next = 0;  // the entries follow the order of the request; some can be missing
    std::uint32_t current = kNoEntry;
    std::vector<BYTE> content;
    const auto finish = [&] {
        if (current != kNoEntry) {
            p_->deadline = 0;  // the time taken by done does not count
            done(current, content);
            content.clear();
            current = kNoEntry;
            arm();
        }
    };
    DWORD type = 0;
    std::vector<BYTE> bytes;
    for (;;) {
        if (!ReceiveHelperMessage(p_->fromReader.h, &type, &bytes, kMaxAnswer)) {
            return Stopped();
        }
        arm();
        if (progress_.cancel) {
            return Stopped();
        }
        if (type == kMsgProgress) {
            if (!ReadProgress(bytes)) {
                return Stopped();
            }
        } else if (type == kMsgBegin) {
            std::uint32_t index = 0;
            WireReader in(bytes);
            if (!in.U32(&index) || !in.AtEnd()) {
                return Stopped();
            }
            while (next < indices.size() && indices[next] < index) {
                ++next;  // left out: cannot be read
            }
            if (next >= indices.size() || indices[next] != index) {
                return Stopped();
            }
            ++next;
            finish();
            current = index;
        } else if (type == kMsgData) {
            const RawEntry& e = entries_[current == kNoEntry ? 0 : current];
            const std::uint64_t size = content.size() + bytes.size();
            if (current == kNoEntry || bytes.empty() || size > kMaxPictureBytes || (e.sizeKnown && size > e.size)) {
                return Stopped();
            }
            content.insert(content.end(), bytes.begin(), bytes.end());
        } else if (type == kMsgFetchDone) {
            if (!bytes.empty()) {
                return Stopped();
            }
            finish();
            p_->deadline = 0;
            return progress_.cancel ? Stopped() : ArcError{};
        } else {
            return Stopped();
        }
    }
}

PictureHostClient::PictureHostClient(ArcProgress& progress) : progress_(progress) {}
PictureHostClient::~PictureHostClient() = default;

bool PictureHostClient::Start() {
    constexpr int kMaxStarts = 3;
    if (++starts_ > kMaxStarts) {
        return false;  // keeps stopping: the pictures keep their icons
    }
    p_ = std::make_unique<Process>();
    p_->cancel = &progress_.cancel;
    Handle readerIn;
    Handle readerOut;
    if (!CreatePipe(&readerIn.h, &p_->toReader.h, nullptr, 0) || !CreatePipe(&p_->fromReader.h, &readerOut.h, nullptr, kBlock) ||
        !SetHandleInformation(readerIn.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
        !SetHandleInformation(readerOut.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        p_.reset();
        return false;
    }
    p_->job.h = CreateReaderJob();
    const std::wstring args = std::wstring(kPictureHostArg) + L" " + HandleArg(readerIn.h) + L" " + HandleArg(readerOut.h);
    PROCESS_INFORMATION pi{};
    if (!p_->job.Ok() || !StartSandboxed(args, {readerIn.h, readerOut.h}, p_->job.h, &pi, false)) {
        p_.reset();
        return false;
    }
    CloseHandle(pi.hThread);
    p_->process.h = pi.hProcess;
    readerIn.Close();  // only the decoder keeps its ends: a pipe then closes when it dies
    readerOut.Close();
    p_->stop.h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (p_->stop.Ok()) {
        p_->watcher.h = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, SandboxProcess::Watch, p_.get(), 0, nullptr));
    }
    if (!p_->watcher.Ok()) {
        p_.reset();
        return false;
    }
    return true;
}

bool PictureHostClient::Decode(const std::vector<BYTE>& bytes, const std::wstring& extension, UINT maxWidth, UINT maxHeight,
                               DecodedPicture* out) {
    *out = {};
    if (bytes.empty() || bytes.size() > kMaxPictureBytes || extension.size() > kMaxExtension || maxWidth == 0 ||
        maxHeight == 0 || maxWidth > kMaxPictureBox || maxHeight > kMaxPictureBox ||
        static_cast<std::uint64_t>(maxWidth) * maxHeight > kMaxPicturePixels || progress_.cancel) {
        return false;
    }
    if (!p_ && !Start()) {
        return false;
    }
    p_->deadline = GetTickCount64() + PictureSilence();
    DWORD type = 0;
    std::vector<BYTE> answer;
    constexpr size_t kHeader = 2 * sizeof(std::uint32_t);
    if (!SendHelperMessage(p_->toReader.h, kMsgDecode, EncodeDecode(maxWidth, maxHeight, extension, bytes)) ||
        !ReceiveHelperMessage(p_->fromReader.h, &type, &answer, static_cast<DWORD>(kHeader + kMaxPicturePixels * 4)) ||
        type != kMsgPicture || answer.size() < kHeader) {
        p_.reset();  // stopped, or too slow: started again for the next picture
        return false;
    }
    p_->deadline = 0;
    std::uint32_t size[2]{};
    memcpy(size, answer.data(), kHeader);
    if ((size[0] == 0) != (size[1] == 0) || size[0] > maxWidth || size[1] > maxHeight ||
        answer.size() - kHeader != static_cast<std::uint64_t>(size[0]) * size[1] * 4) {
        p_.reset();  // the decoder is not to be trusted any more
        return false;
    }
    if (size[0] == 0) {
        return false;  // not a picture that Windows can read
    }
    out->width = size[0];
    out->height = size[1];
    out->pixels.assign(answer.begin() + kHeader, answer.end());
    return true;
}

void CleanArchiveHost() {
    AcquireSRWLockExclusive(&g_sandboxLock);
    if (g_copyLock != INVALID_HANDLE_VALUE) {
        CloseHandle(g_copyLock);
        g_copyLock = INVALID_HANDLE_VALUE;
    }
    g_copyPath.clear();  // the file goes with the temporary folder
    g_copyDir.clear();
    ReleaseSRWLockExclusive(&g_sandboxLock);
    const RegistrationLock lock;
    if (!g_profileInUse || !lock.Owned()) {
        return;
    }
    // The last window removes the registration, with the private folder of the sandbox.
    CloseHandle(g_profileInUse);
    g_profileInUse = nullptr;
    const HANDLE others = CreateSemaphoreW(nullptr, 0, 1, kInUse);
    if (others && GetLastError() != ERROR_ALREADY_EXISTS) {
        DeleteAppContainerProfile(kProfile);
    }
    if (others) {
        CloseHandle(others);
    }
}

#ifdef FILEOPS_TEST
// =================================================================================================
// Tests: what a hostile archive would try
// =================================================================================================

DWORD TryEverything(const std::wstring& text) {
    const size_t a = text.find(L'|');
    const size_t b = text.find(L'|', a + 1);
    const std::wstring file = text.substr(0, a);
    const DWORD pid = wcstoul(text.c_str() + a + 1, nullptr, 10);
    const USHORT port = static_cast<USHORT>(wcstoul(text.c_str() + b + 1, nullptr, 10));
    DWORD done = 0;
    auto opened = [](const std::wstring& path, DWORD access, DWORD how) {
        const HANDLE h = CreateFileW(path.c_str(), access, 7, nullptr, how, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        return h != INVALID_HANDLE_VALUE;
    };
    done |= opened(file, GENERIC_READ, OPEN_EXISTING) ? 1 : 0;
    done |= opened(file, GENERIC_WRITE, OPEN_EXISTING) ? 2 : 0;
    done |= opened(file + L".new", GENERIC_WRITE, CREATE_ALWAYS) ? 4 : 0;
    HKEY key = nullptr;
    done |= RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_READ, &key) == ERROR_SUCCESS ? 8 : 0;
    done |= RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\NativeExplorerTest", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) ==
                    ERROR_SUCCESS
                ? 16
                : 0;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    wchar_t command[] = L"C:\\Windows\\System32\\whoami.exe";
    done |= CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) ? 32 : 0;
    done |= OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) ? 64 : 0;
    done |= VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) ? 128 : 0;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        const SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        done |= s != INVALID_SOCKET && connect(s, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0 ? 256 : 0;
    }
    return done;
}

namespace {

void TestReader(Host& host, const OpenRequest& request) {
    const std::wstring type = request.kind == ArchiveKind::Rpa ? L"RPA-3.0" : L"";
    const auto ok = [&] { host.Send(kMsgOpened, EncodeResult({}, type)); };
    // A list of two files of 4 bytes, then the request to extract them.
    const auto list = [&] {
        ok();
        WireWriter w;
        for (const wchar_t* name : {L"a.txt", L"b.txt"}) {
            RawEntry e;
            e.path = name;
            e.size = 4;
            e.sizeKnown = true;
            EncodeEntry(w, e);
        }
        host.Send(kMsgEntries, w.bytes);
        const std::uint32_t no = 0;
        host.Send(kMsgListEnd, &no, sizeof(no));
        DWORD message = 0;
        std::vector<BYTE> data;
        ReceiveHelperMessage(host.in, &message, &data);
    };
    const auto begin = [&](std::uint32_t i) { host.Send(kMsgBegin, &i, sizeof(i)); };
    const auto done = [&] { host.Send(kMsgDone, EncodeResult({}, {})); };
    switch (request.test) {
    case 1:  // the sandbox, seen from the inside
        host.Send(kMsgOpened, EncodeResult({ReadStatus::Failed, 0x1000 | TryEverything(request.testText)}, type));
        break;
    case 2:  // crash
        *static_cast<volatile int*>(nullptr) = 1;
        break;
    case 3:  // no answer
        Sleep(INFINITE);
        break;
    case 4: {  // oversized message
        const DWORD head[2] = {kMsgEntries, 0xFFFFFFFF};
        ok();
        DWORD n = 0;
        WriteFile(host.out, head, sizeof(head), &n, nullptr);
        Sleep(INFINITE);
        break;
    }
    case 5:  // list before the answer
        host.Send(kMsgEntries);
        break;
    case 6: {  // damaged list
        const BYTE junk[] = {0xFF, 0xFF, 0xFF, 0x7F, 1, 2, 3};
        ok();
        host.Send(kMsgEntries, junk, sizeof(junk));
        break;
    }
    case 7: {  // part of the archive elsewhere: the answer must be "no"
        const HANDLE h = host.AskVolume(request.testText);
        host.Send(kMsgOpened, EncodeResult({ReadStatus::Failed, h ? 2u : 1u}, {}));
        break;
    }
    case 8:  // text to display that is not a type
        host.Send(kMsgOpened, EncodeResult({ReadStatus::Unsupported, 0}, L"<a href=x>"));
        break;
    case 20:  // correct
        list();
        begin(0);
        host.SendData("aaaa", 4);
        begin(1);
        host.SendData("bbbb", 4);
        done();
        break;
    case 9: {  // a file larger than any disk
        ok();
        WireWriter w;
        RawEntry e;
        e.path = L"a.txt";
        e.size = 1ull << 60;
        e.sizeKnown = true;
        EncodeEntry(w, e);
        host.Send(kMsgEntries, w.bytes);
        const std::uint32_t no = 0;
        host.Send(kMsgListEnd, &no, sizeof(no));
        Sleep(INFINITE);
        break;
    }
    case 21:  // entry that does not exist
        list();
        begin(7);
        break;
    case 22:  // same entry twice
        list();
        begin(0);
        begin(0);
        break;
    case 23:  // more data than announced
        list();
        begin(0);
        host.SendData("aaaaa", 5);
        break;
    case 24:  // data before any entry
        list();
        host.SendData("aaaa", 4);
        break;
    case 25:  // success without the second file
        list();
        begin(0);
        done();
        break;
    case 26:  // crash halfway
        list();
        begin(0);
        host.SendData("aa", 2);
        *static_cast<volatile int*>(nullptr) = 1;
        break;
    case 27:  // stops halfway
        list();
        begin(0);
        host.SendData("aa", 2);
        Sleep(INFINITE);
        break;
    case 30:  // fetch: correct, entry 0 only
    case 31:  // fetch: more than announced
    case 32:  // fetch: out of order
    case 33:  // fetch: silent
    case 34:  // fetch: keeps sending progress, for ever
    case 35:  // fetch: correct twice, in the same reader
    case 36:  // fetch: an entry that was not asked for
    case 37: {  // fetch: data before any entry
        list();  // receives the first request
        for (int round = 0; round < (request.test == 35 ? 2 : 1); ++round) {
            if (round > 0) {
                DWORD message = 0;
                std::vector<BYTE> data;
                ReceiveHelperMessage(host.in, &message, &data);
            }
            switch (request.test) {
            case 30:
            case 35:
                begin(0);
                host.SendData("aaaa", 4);
                break;
            case 31:
                begin(0);
                host.SendData("aaaaa", 5);
                break;
            case 32:
                begin(1);
                begin(0);
                break;
            case 33:
                Sleep(INFINITE);
                break;
            case 34:
                for (;;) {
                    const std::uint64_t values[2] = {1, 2};
                    host.Send(kMsgProgress, values, sizeof(values));
                    Sleep(100);
                }
            case 36:
                begin(5);
                break;
            case 37:
                host.SendData("aaaa", 4);
                break;
            default:
                break;
            }
            host.Send(kMsgFetchDone);
        }
        Sleep(INFINITE);
        break;
    }
    default:
        break;
    }
}

// The picture decoder, misbehaving.
void TestDecoder(HANDLE out, std::uint32_t test, const std::wstring& text, UINT maxW, UINT maxH) {
    WireWriter w;
    switch (test) {
    case 1:  // larger than asked
        w.U32(maxW + 1);
        w.U32(1);
        w.bytes.resize(w.bytes.size() + (maxW + 1) * 4);
        break;
    case 2:  // fewer pixels than announced
        w.U32(2);
        w.U32(2);
        w.bytes.resize(w.bytes.size() + 3 * 4);
        break;
    case 3:  // silent
        Sleep(INFINITE);
        break;
    case 4:  // crash
        *static_cast<volatile int*>(nullptr) = 1;
        break;
    case 5: {  // the sandbox, seen from the inside: what a hostile picture would reach, as the only pixel
        w.U32(1);
        w.U32(1);
        w.U32(TryEverything(text));
        break;
    }
    default:
        break;
    }
    SendHelperMessage(out, kMsgPicture, w.bytes);
}

}  // namespace
#endif
