#include "Archive.h"

#include "ArchiveHost.h"
#include "FileOps.h"
#include "ShellOps.h"
#include "Tools.h"

#include <bit7z/bitarchivewriter.hpp>
#include <bit7z/biterror.hpp>
#include <bit7z/bitexception.hpp>
#include <bit7z/bitformat.hpp>

#include <list>
#include <unordered_map>
#include <unordered_set>

namespace {

std::wstring LowerText(std::wstring s) {
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

bool EndsWith(const std::wstring& lower, const wchar_t* end) {
    const size_t n = wcslen(end);
    return lower.size() > n && lower.compare(lower.size() - n, n, end) == 0;
}

ArcError FromException(const bit7z::BitException& e, const ArcProgress& progress) {
    ArcError r;
    if (!e.failedFiles().empty()) {
        r.file = e.failedFiles().front().first;
    }
    if (progress.cancel) {
        r.status = ArcStatus::Cancelled;
        return r;
    }
    r.status = ArcStatus::Failed;
    const HRESULT hr = e.hresultCode();
    r.code = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? static_cast<DWORD>(HRESULT_CODE(hr)) : static_cast<DWORD>(hr);
    return r;
}

// Runs a bit7z call: no exception ever leaves this file.
template <typename Fn>
ArcError Guarded(const ArcProgress& progress, Fn&& fn) {
    try {
        fn();
        return {};
    } catch (const bit7z::BitException& e) {
        return FromException(e, progress);
    } catch (const std::system_error& e) {
        return {ArcStatus::Failed, static_cast<DWORD>(e.code().value()), {}};
    } catch (const std::bad_alloc&) {
        return {ArcStatus::Failed, ERROR_NOT_ENOUGH_MEMORY, {}};
    } catch (const std::exception&) {
        return {ArcStatus::Failed, ERROR_INTERNAL_ERROR, {}};
    }
}

template <typename Handler>
void Connect(Handler& h, ArcProgress& progress) {
    h.setTotalCallback([&progress](std::uint64_t n) { progress.total = n; });
    h.setProgressCallback([&progress](std::uint64_t n) {
        progress.done = n;
        return !progress.cancel.load();
    });
}

// Safe path of an entry. A plain .gz may store no name, or an unusable one: the archive's name is used.
bool EntryPath(const RawEntry& entry, const std::wstring& archive, std::wstring* path) {
    if (SafeEntryPath(entry.path, path)) {
        return true;
    }
    if (ArchiveKindOf(FileNameOf(archive)) == ArchiveKind::GZip) {
        *path = ArchiveStem(FileNameOf(archive));
        return true;
    }
    return false;
}

// Which entries an extraction concerns: those below base, and among them the items with everything below them.
class Selection {
public:
    Selection(const std::vector<std::wstring>& items, const std::wstring& base)
        : prefix_(base.empty() ? std::wstring() : LowerText(base) + L"\\") {
        for (const auto& i : items) {
            wanted_.insert(LowerText(i));
        }
    }
    size_t PrefixSize() const { return prefix_.size(); }
    bool Has(const std::wstring& lower) const {
        if (lower.size() <= prefix_.size() || lower.compare(0, prefix_.size(), prefix_) != 0) {
            return false;
        }
        if (wanted_.empty()) {
            return true;
        }
        for (size_t end = lower.size(); end != std::wstring::npos && end > 0; end = lower.rfind(L'\\', end - 1)) {
            if (wanted_.count(lower.substr(0, end))) {
                return true;
            }
        }
        return false;
    }

private:
    std::wstring prefix_;
    std::unordered_set<std::wstring> wanted_;
};

// --- Extracted files ---------------------------------------------------------------------------

constexpr DWORD kKeptAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;

FILETIME FileTimeOf(std::uint64_t t) {
    return {static_cast<DWORD>(t), static_cast<DWORD>(t >> 32)};
}

struct ChosenEntry {
    std::uint32_t index = 0;
    std::wstring path;  // relative to the destination
};
struct ChosenEntries {
    std::vector<ChosenEntry> files;
    std::vector<ChosenEntry> folders;  // those that the archive stores
    std::uint64_t size = 0;
};

ChosenEntries Choose(const std::vector<RawEntry>& entries, const std::wstring& archive, const Selection& selection,
                     size_t* skipped) {
    ChosenEntries chosen;
    std::unordered_set<std::wstring> files;
    std::unordered_set<std::wstring> folders;
    for (size_t n = 0; n < entries.size(); ++n) {
        const RawEntry& entry = entries[n];
        std::wstring path;
        if (!EntryPath(entry, archive, &path)) {
            ++*skipped;
            continue;
        }
        const std::wstring lower = LowerText(path);
        if (!selection.Has(lower)) {
            continue;
        }
        // Left out: links, the same file twice, and a name used both for a file and for a folder.
        bool clash = entry.link || files.count(lower) || (!entry.isDir && folders.count(lower));
        for (size_t i = lower.find(L'\\'); i != std::wstring::npos && !clash; i = lower.find(L'\\', i + 1)) {
            clash = files.count(lower.substr(0, i)) != 0;
        }
        if (clash) {
            ++*skipped;
            continue;
        }
        for (size_t i = lower.find(L'\\'); i != std::wstring::npos; i = lower.find(L'\\', i + 1)) {
            folders.insert(lower.substr(0, i));
        }
        (entry.isDir ? folders : files).insert(lower);
        (entry.isDir ? chosen.folders : chosen.files)
            .push_back({static_cast<std::uint32_t>(n), path.substr(selection.PrefixSize())});
        if (!entry.isDir && entry.sizeKnown) {
            chosen.size = entry.size > ~0ull - chosen.size ? ~0ull : chosen.size + entry.size;
        }
    }
    return chosen;
}

// Creates the extracted files and folders, in a folder that only holds them.
class ExtractionWriter {
public:
    explicit ExtractionWriter(const std::wstring& destDir) : destDir_(destDir) {}
    ExtractionWriter(const ExtractionWriter&) = delete;
    ExtractionWriter& operator=(const ExtractionWriter&) = delete;
    ~ExtractionWriter() { CloseHandleOnly(); }

    // Creates a folder with those above it.
    ArcError MakeFolder(const std::wstring& path) {
        for (size_t i = path.find(L'\\');; i = path.find(L'\\', i + 1)) {
            const std::wstring folder = path.substr(0, i);
            if (created_.insert(LowerText(folder)).second && !CreateDirectoryW(JoinPath(destDir_, folder).c_str(), nullptr) &&
                GetLastError() != ERROR_ALREADY_EXISTS) {
                return {ArcStatus::Failed, GetLastError(), folder, {}};
            }
            if (i == std::wstring::npos) {
                return {};
            }
        }
    }
    ArcError BeginFile(const std::wstring& path, const RawEntry& entry) {
        ArcError e = EndFile();
        const size_t slash = path.rfind(L'\\');
        if (e.Ok() && slash != std::wstring::npos) {
            e = MakeFolder(path.substr(0, slash));
        }
        if (!e.Ok()) {
            return e;
        }
        name_ = path;
        entry_ = &entry;
        file_ = CreateFileW(JoinPath(destDir_, path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
        return file_ == INVALID_HANDLE_VALUE ? Failed() : ArcError{};
    }
    ArcError Write(const BYTE* data, DWORD size) {
        if (size > allowance_) {  // the free space is checked regularly: other programs use it too
            allowance_ = std::min<std::uint64_t>(DiskBudget(destDir_), 64u << 20);
            if (size > allowance_) {
                return {ArcStatus::Failed, ERROR_DISK_FULL, name_, {}};
            }
        }
        allowance_ -= size;
        DWORD written = 0;
        return WriteFile(file_, data, size, &written, nullptr) && written == size ? ArcError{} : Failed();
    }
    // Date and attributes of the last file.
    ArcError EndFile() {
        if (file_ == INVALID_HANDLE_VALUE) {
            return {};
        }
        if (entry_->modified) {
            const FILETIME time = FileTimeOf(entry_->modified);
            SetFileTime(file_, nullptr, nullptr, &time);
        }
        const bool closed = CloseHandle(file_) != FALSE;
        file_ = INVALID_HANDLE_VALUE;
        if (!closed) {
            return Failed();
        }
        if (const DWORD attributes = entry_->attributes & kKeptAttributes) {
            SetFileAttributesW(JoinPath(destDir_, name_).c_str(), attributes | FILE_ATTRIBUTE_ARCHIVE);
        }
        return {};
    }
    // Once the content is written, which changes the date of the folder.
    void FinishFolder(const std::wstring& path, const RawEntry& entry) {
        const std::wstring full = JoinPath(destDir_, path);
        if (entry.modified) {
            const HANDLE h = CreateFileW(full.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                const FILETIME time = FileTimeOf(entry.modified);
                SetFileTime(h, nullptr, nullptr, &time);
                CloseHandle(h);
            }
        }
        if (const DWORD attributes = entry.attributes & kKeptAttributes) {
            SetFileAttributesW(full.c_str(), attributes);
        }
    }

private:
    ArcError Failed() const { return {ArcStatus::Failed, GetLastError(), name_, {}}; }
    void CloseHandleOnly() {
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
        }
    }
    std::wstring destDir_;
    std::unordered_set<std::wstring> created_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::wstring name_;
    const RawEntry* entry_ = nullptr;
    std::uint64_t allowance_ = 0;
};

ArcError ExtractChosen(ArchiveHostClient& client, const ChosenEntries& chosen, const std::wstring& destDir,
                       ArcProgress& progress) {
    if (chosen.size > DiskBudget(destDir)) {
        return {ArcStatus::Failed, ERROR_DISK_FULL, {}, {}};
    }
    progress.done = 0;
    progress.total = chosen.size;
    ExtractionWriter writer(destDir);
    for (const auto& folder : chosen.folders) {
        const ArcError e = writer.MakeFolder(folder.path);
        if (!e.Ok()) {
            return e;
        }
    }
    std::vector<std::uint32_t> indices;
    for (const auto& file : chosen.files) {
        indices.push_back(file.index);
    }
    size_t next = 0;  // the client guarantees the order
    const bool countHere = !client.Type().empty();  // .rpa: nothing is compressed, the reader reports no progress
    ArchiveHostClient::Sink sink;
    sink.begin = [&](std::uint32_t index) { return writer.BeginFile(chosen.files[next++].path, client.Entries()[index]); };
    sink.write = [&](const BYTE* data, DWORD size) {
        if (countHere) {
            progress.done += size;
        }
        return writer.Write(data, size);
    };
    ArcError e = client.Extract(indices, sink);
    if (e.Ok()) {
        e = writer.EndFile();
    }
    if (e.Ok()) {
        for (auto it = chosen.folders.rbegin(); it != chosen.folders.rend(); ++it) {
            writer.FinishFolder(it->path, client.Entries()[it->index]);
        }
    }
    return e;
}

// --- Cache of lists ----------------------------------------------------------------------------

struct CachedList {
    std::wstring key;  // path, date and size of the archive
    std::shared_ptr<const ArchiveList> list;
};
SRWLOCK g_listLock = SRWLOCK_INIT;
std::list<CachedList>& ListCache() {
    static std::list<CachedList> cache;  // most recent first
    return cache;
}
constexpr size_t kMaxCachedLists = 4;

std::wstring CacheKey(const std::wstring& archive) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(archive.c_str(), GetFileExInfoStandard, &d)) {
        return {};
    }
    wchar_t stamp[80];
    swprintf_s(stamp, L"|%08lx%08lx|%08lx%08lx", d.ftLastWriteTime.dwHighDateTime, d.ftLastWriteTime.dwLowDateTime,
               d.nFileSizeHigh, d.nFileSizeLow);
    return LowerText(archive) + stamp;
}

SRWLOCK g_tempLock = SRWLOCK_INIT;
std::wstring g_tempRoot;
constexpr wchar_t kTempPrefix[] = L"NativeExplorer-";
constexpr wchar_t kTempSuffix[] = L".archive";

}  // namespace

// =================================================================================================
// Names
// =================================================================================================

bool IsArchiveName(const std::wstring& name) {
    const std::wstring s = LowerText(name);
    for (const wchar_t* ext : {L".zip", L".7z", L".rar", L".gz", L".tgz", L".tar", L".rpa"}) {
        if (EndsWith(s, ext)) {
            return true;
        }
    }
    return false;
}

bool NeedsSevenZip(const std::wstring& name) {
    return !EndsWith(LowerText(name), L".rpa");
}

std::wstring ArchiveStem(const std::wstring& name) {
    if (EndsWith(LowerText(name), L".tar.gz")) {
        return name.substr(0, name.size() - 7);
    }
    const size_t dot = name.rfind(L'.');
    return dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
}

bool SplitArchivePath(const std::wstring& path, std::wstring* archive, std::wstring* inner) {
    const std::wstring full = StripTrailingSlash(path);
    for (size_t end = full.find(L'\\', 2);; end = full.find(L'\\', end + 1)) {
        const std::wstring part = full.substr(0, end);
        if (IsArchiveName(part)) {  // the disk is only read for such names
            const DWORD attr = GetFileAttributesW(part.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                return false;
            }
            if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                *archive = part;
                *inner = end == std::wstring::npos ? std::wstring() : full.substr(end + 1);
                return true;
            }
        }
        if (end == std::wstring::npos) {
            return false;
        }
    }
}

bool SafeEntryPath(const std::wstring& raw, std::wstring* safe) {
    safe->clear();
    if (raw.empty() || raw[0] == L'\\' || raw[0] == L'/') {
        return false;
    }
    if (std::any_of(raw.begin(), raw.end(), [](wchar_t c) { return (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069); })) {
        return false;
    }
    size_t start = 0;
    while (start < raw.size()) {
        size_t end = raw.find_first_of(L"\\/", start);
        if (end == std::wstring::npos) {
            end = raw.size();
        }
        const std::wstring part = raw.substr(start, end - start);
        start = end + 1;
        if (part.empty() || part == L".") {
            continue;
        }
        if (!IsValidFileName(part)) {  // also refuses "..", "C:" and "file:stream"
            return false;
        }
        *safe += (safe->empty() ? L"" : L"\\") + part;
    }
    return !safe->empty();
}

bool IsHarmlessToOpen(const std::wstring& name) {
    const std::wstring s = LowerText(name);
    for (const wchar_t* ext :
         {L".jpg", L".jpeg", L".png", L".gif", L".webp", L".bmp", L".tif", L".tiff", L".ico", L".avif", L".heic", L".jxl",  //
          L".mp3", L".ogg", L".opus", L".wav", L".flac", L".m4a", L".aac", L".wma",                                         //
          L".mp4", L".m4v", L".mov", L".avi", L".mkv", L".webm", L".wmv", L".mpg", L".mpeg", L".ogv",                       //
          L".txt", L".log", L".md", L".csv", L".json", L".srt", L".pdf", L".docx", L".xlsx", L".pptx", L".odt", L".ods"}) {
        if (EndsWith(s, ext)) {
            return true;
        }
    }
    return false;
}

std::wstring ArchiveTypeText(const std::wstring& type) {
    return type.empty() ? std::wstring() : type == L"?" ? std::wstring(T(S::ArcRpaUnknown)) : Fmt(S::ArcRpaTypeFmt, type.c_str());
}

std::wstring ArcError::Text() const {
    std::wstring s;
    switch (status) {
    case ArcStatus::Ok:
        return {};
    case ArcStatus::Cancelled:
        return T(S::OpInterrupted);
    case ArcStatus::NoEngine:
        return T(S::ArcNeeds7Zip);
    case ArcStatus::Password:
        return T(S::ArcWrongPassword);
    case ArcStatus::Damaged:
        s = T(S::ArcDamaged);
        break;
    case ArcStatus::Failed:
        s = SystemErrorText(code);
        break;
    case ArcStatus::Unsupported:
        s = T(S::ArcUnsupported);
        break;
    case ArcStatus::RunsCode:
        s = T(S::ArcRunsCode);
        break;
    case ArcStatus::ReaderStopped:
        s = T(S::ArcReaderStopped);
        break;
    case ArcStatus::NoSandbox:
        s = std::wstring(T(S::ArcNoSandbox)) + (code ? L"\n" + SystemErrorText(code) : std::wstring());
        break;
    }
    if (!type.empty()) {
        s = ArchiveTypeText(type) + L"\n" + s;
    }
    return file.empty() ? s : file + L"\n" + s;
}

// =================================================================================================
// Listing
// =================================================================================================

std::shared_ptr<const ArchiveList> ListArchive(const std::wstring& dll, const std::wstring& archive,
                                               const std::wstring& password, ArcProgress& progress, ArcError* error) {
    *error = {};
    const std::wstring key = CacheKey(archive);
    std::shared_ptr<const ArchiveList> found;
    AcquireSRWLockExclusive(&g_listLock);
    auto& cache = ListCache();
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (!key.empty() && it->key == key) {
            cache.splice(cache.begin(), cache, it);
            found = cache.front().list;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_listLock);
    if (found) {
        return found;
    }

    auto list = std::make_shared<ArchiveList>();
    const ArcError unexpected = Guarded(progress, [&] {
        ArchiveHostClient client(progress);
        *error = client.Open(dll, archive, password, kMaxArchiveEntries);
        if (!error->Ok()) {
            return;
        }
        list->type = client.Type();
        list->truncated = client.Truncated();
        for (const RawEntry& raw : client.Entries()) {
            ArchiveEntry e;
            if (!EntryPath(raw, archive, &e.path)) {
                ++list->skipped;
                continue;
            }
            e.isDir = raw.isDir;
            e.size = raw.isDir ? 0 : raw.size;
            e.modified = FileTimeOf(raw.modified);
            e.attributes = raw.attributes & kKeptAttributes;
            list->entries.push_back(std::move(e));
        }
    });
    if (!unexpected.Ok()) {
        *error = unexpected;
    }
    if (progress.cancel) {
        error->status = ArcStatus::Cancelled;
    }
    if (!error->Ok()) {
        return nullptr;
    }
    if (!key.empty()) {
        AcquireSRWLockExclusive(&g_listLock);
        cache.push_front({key, list});
        if (cache.size() > kMaxCachedLists) {
            cache.pop_back();
        }
        ReleaseSRWLockExclusive(&g_listLock);
    }
    return list;
}

bool ArchiveFolder(const ArchiveList& list, const std::wstring& inner, const std::wstring& virtualPath, bool showHidden,
                   std::vector<FileItem>* items) {
    items->clear();
    const std::wstring self = LowerText(inner);
    const std::wstring prefix = inner.empty() ? std::wstring() : self + L"\\";
    bool exists = inner.empty();
    std::unordered_map<std::wstring, size_t> index;  // lowercase name -> position in items
    for (const auto& e : list.entries) {
        const std::wstring lower = LowerText(e.path);
        if (lower.size() <= prefix.size() || lower.compare(0, prefix.size(), prefix) != 0) {
            exists = exists || (e.isDir && lower == self);
            continue;
        }
        exists = true;
        const size_t slash = lower.find(L'\\', prefix.size());
        const bool direct = slash == std::wstring::npos;
        const std::wstring key = lower.substr(prefix.size(), direct ? slash : slash - prefix.size());
        const auto [it, added] = index.emplace(key, items->size());
        if (added) {
            FileItem item;
            item.name = e.path.substr(prefix.size(), key.size());
            item.path = JoinPath(virtualPath, item.name);
            item.location = virtualPath;
            item.isDir = !direct || e.isDir;  // many archives only store the files: folders are deduced
            item.attributes = item.isDir ? FILE_ATTRIBUTE_DIRECTORY : 0;
            item.dirSizeState = item.isDir ? 2 : 0;
            items->push_back(std::move(item));
        }
        FileItem& item = (*items)[it->second];
        item.size += e.size;  // folder: total of its content
        if (direct) {
            item.modified = e.modified;
            item.attributes |= e.attributes;
        }
    }
    if (!showHidden) {
        std::erase_if(*items, [](const FileItem& i) {
            return (i.attributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
        });
    }
    return exists;
}

// =================================================================================================
// Extraction
// =================================================================================================

ArcError ExtractArchive(const std::wstring& dll, const std::wstring& archive, const std::vector<std::wstring>& items,
                        const std::wstring& base, const std::wstring& destDir, const std::wstring& password,
                        ArcProgress& progress, size_t* skipped) {
    *skipped = 0;
    const Selection selection(items, base);
    ArcError e;
    const ArcError unexpected = Guarded(progress, [&] {
        ArchiveHostClient client(progress);
        e = client.Open(dll, archive, password, 0);
        if (e.Ok()) {
            e = ExtractChosen(client, Choose(client.Entries(), archive, selection, skipped), destDir, progress);
        }
    });
    if (!unexpected.Ok()) {
        e = unexpected;
    }
    if (progress.cancel) {
        e.status = ArcStatus::Cancelled;
    }
    return e;
}

// =================================================================================================
// Creation
// =================================================================================================

namespace {

struct NewEntry {
    std::wstring path;
    std::wstring name;  // in the archive
    bool isDir = false;
};

// Adds a file, or a folder with its content. False (with *failed) if something cannot be read.
bool CollectTree(const std::wstring& path, const std::wstring& name, const std::atomic<bool>& cancel,
                 std::vector<NewEntry>* out, ArcError* failed) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        *failed = {ArcStatus::Failed, GetLastError(), path};
        return false;
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        out->push_back({path, name, false});
        return true;
    }
    std::vector<std::pair<std::wstring, std::wstring>> stack{{path, name}};
    while (!stack.empty()) {
        const auto [dir, dirName] = std::move(stack.back());
        stack.pop_back();
        if (cancel) {
            *failed = {ArcStatus::Cancelled, 0, {}};
            return false;
        }
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(JoinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            *failed = {ArcStatus::Failed, GetLastError(), dir};
            return false;
        }
        bool empty = true;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = JoinPath(dir, fd.cFileName);
            const std::wstring childName = dirName + L"\\" + fd.cFileName;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                out->push_back({child, childName, false});
                empty = false;
            } else if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !IsReparseTagNameSurrogate(fd.dwReserved0)) {
                stack.emplace_back(child, childName);
                empty = false;
            }
        } while (FindNextFileW(h, &fd));
        const DWORD end = GetLastError();
        FindClose(h);
        if (end != ERROR_NO_MORE_FILES) {
            *failed = {ArcStatus::Failed, end, dir};
            return false;
        }
        if (empty) {
            out->push_back({dir, dirName, true});
        }
    }
    return true;
}

}  // namespace

ArcError CreateArchive(const std::wstring& dll, ArcFormat format, const std::vector<std::wstring>& sources,
                       const std::wstring& output, ArcProgress& progress) {
    if (dll.empty()) {
        return {ArcStatus::NoEngine, 0, {}};
    }
    std::vector<NewEntry> entries;
    std::unordered_set<std::wstring> names;
    for (const auto& s : sources) {
        // Search results may hold items with the same name: "a.txt", "a (2).txt"…
        const std::wstring name = FileNameOf(s);
        const bool dir = (GetFileAttributesW(s.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const size_t dot = dir ? std::wstring::npos : name.rfind(L'.');
        const size_t cut = dot == std::wstring::npos || dot == 0 ? name.size() : dot;
        std::wstring unique = name;
        for (int i = 2; !names.insert(LowerText(unique)).second; ++i) {
            unique = name.substr(0, cut) + L" (" + std::to_wstring(i) + L")" + name.substr(cut);
        }
        ArcError e;
        if (!CollectTree(s, unique, progress.cancel, &entries, &e)) {
            return e;
        }
    }
    std::unique_ptr<bit7z::Bit7zLibrary> lib;
    try {
        lib = std::make_unique<bit7z::Bit7zLibrary>(dll);
    } catch (const std::exception&) {
        return {ArcStatus::NoEngine, 0, {}};
    }
    ArcError e = Guarded(progress, [&] {
        bit7z::BitArchiveWriter writer(*lib, format == ArcFormat::Zip ? bit7z::BitFormat::Zip : bit7z::BitFormat::SevenZip);
        if (format == ArcFormat::Zip) {
            writer.setFormatProperty(L"cu", true);  // names always in UTF-8: readable on any computer
        }
        Connect(writer, progress);
        std::vector<std::pair<std::wstring, std::wstring>> folders;
        for (const auto& n : entries) {
            if (n.isDir) {
                folders.emplace_back(n.path, n.name);
            } else {
                writer.addFile(n.path, n.name);
            }
        }
        writer.addItems(folders);
        writer.compressTo(output);
    });
    if (progress.cancel) {
        e.status = ArcStatus::Cancelled;
    }
    if (!e.Ok()) {
        DeleteFileW(output.c_str());
    }
    return e;
}

// =================================================================================================
// Internet mark, temporary files
// =================================================================================================

void CopyInternetMark(const std::wstring& from, const std::wstring& dir) {
    std::string mark(4096, '\0');
    HANDLE h = CreateFileW((from + L":Zone.Identifier").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD size = 0;
    const bool read = ReadFile(h, mark.data(), static_cast<DWORD>(mark.size()), &size, nullptr) && size > 0;
    CloseHandle(h);
    if (!read) {
        return;
    }
    std::vector<std::wstring> stack{dir};
    while (!stack.empty()) {
        const std::wstring current = std::move(stack.back());
        stack.pop_back();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(JoinPath(current, L"*").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0 ||
                (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                continue;
            }
            const std::wstring path = JoinPath(current, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(path);
                continue;
            }
            const bool readOnly = (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
            if (readOnly) {
                SetFileAttributesW(path.c_str(), fd.dwFileAttributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
            }
            HANDLE out = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (out != INVALID_HANDLE_VALUE) {  // FAT and exFAT volumes cannot hold the mark
                DWORD written = 0;
                WriteFile(out, mark.data(), size, &written, nullptr);
                CloseHandle(out);
                HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                          nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    SetFileTime(file, nullptr, nullptr, &fd.ftLastWriteTime);  // writing the mark changed it
                    CloseHandle(file);
                }
            }
            if (readOnly) {
                SetFileAttributesW(path.c_str(), fd.dwFileAttributes);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
}

std::wstring NewArchiveTempDir() {
    AcquireSRWLockExclusive(&g_tempLock);
    if (g_tempRoot.empty()) {
        const std::wstring root = NewTempPath(kTempSuffix);
        if (!root.empty() && CreateDirectoryW(root.c_str(), nullptr)) {
            g_tempRoot = root;
        }
    }
    const std::wstring root = g_tempRoot;
    ReleaseSRWLockExclusive(&g_tempLock);
    if (root.empty()) {
        return {};
    }
    for (int i = 1; i < 100000; ++i) {
        const std::wstring dir = JoinPath(root, std::to_wstring(i));
        if (CreateDirectoryW(dir.c_str(), nullptr)) {
            return dir;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            return {};
        }
    }
    return {};
}

void CleanArchiveTemp() {
    CleanArchiveHost();  // its copy of the program is in this folder
    AcquireSRWLockExclusive(&g_tempLock);
    const std::wstring root = g_tempRoot;
    g_tempRoot.clear();
    ReleaseSRWLockExclusive(&g_tempLock);
    if (!root.empty()) {
        RemoveTree(root);  // files still open in another program stay: removed by a later run
    }
    // Folders left by a run that did not end normally, or whose files were still open.
    wchar_t temp[MAX_PATH + 1]{};
    const DWORD n = GetTempPathW(static_cast<DWORD>(std::size(temp)), temp);
    if (n == 0 || n >= std::size(temp)) {
        return;
    }
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const std::uint64_t limit = ((static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime) -
                                7ull * 24 * 3600 * 10000000;  // one week: another window may be using a recent one
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPath(temp, std::wstring(kTempPrefix) + L"*" + kTempSuffix).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        const std::uint64_t t =
            (static_cast<std::uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && t < limit) {
            RemoveTree(JoinPath(temp, fd.cFileName));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
