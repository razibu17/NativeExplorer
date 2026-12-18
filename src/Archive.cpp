#include "Archive.h"

#include "FileOps.h"
#include "ShellOps.h"
#include "Tools.h"

#include <bit7z/bitarchivereader.hpp>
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

bool IsTarGz(const std::wstring& name) {
    const std::wstring s = LowerText(name);
    return EndsWith(s, L".tar.gz") || EndsWith(s, L".tgz");
}

// Formats to try, in order.
std::vector<const bit7z::BitInFormat*> FormatsOf(const std::wstring& name) {
    const std::wstring s = LowerText(name);
    if (EndsWith(s, L".zip")) {
        return {&bit7z::BitFormat::Zip};
    }
    if (EndsWith(s, L".7z")) {
        return {&bit7z::BitFormat::SevenZip};
    }
    if (EndsWith(s, L".rar")) {
        return {&bit7z::BitFormat::Rar5, &bit7z::BitFormat::Rar};
    }
    if (EndsWith(s, L".tar")) {
        return {&bit7z::BitFormat::Tar};
    }
    return {&bit7z::BitFormat::GZip};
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
    using Source = bit7z::BitFailureSource;
    if (e.code() == Source::WrongPassword) {
        r.status = ArcStatus::Password;
        return r;
    }
    for (Source s : {Source::CRCError, Source::DataAfterEnd, Source::DataError, Source::InvalidArchive,
                     Source::FormatDetectionError, Source::HeadersError, Source::UnavailableData, Source::UnexpectedEnd}) {
        if (e.code() == s) {
            r.status = ArcStatus::Damaged;
            return r;
        }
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

// Folder removed with everything in it at the end of the scope.
struct TempDir {
    std::wstring path;
    ~TempDir() {
        if (!path.empty()) {
            RemoveTree(path);
        }
    }
};

// An open archive. For .tar.gz, the .tar is first unpacked into a temporary folder.
struct OpenArchive {
    TempDir temp;  // destroyed last, once the reader has closed the file
    std::unique_ptr<bit7z::Bit7zLibrary> lib;
    std::unique_ptr<bit7z::BitArchiveReader> reader;
};

void OpenWith(OpenArchive& a, const std::wstring& file, const std::wstring& name, const std::wstring& password) {
    const auto formats = FormatsOf(name);
    for (size_t i = 0; i < formats.size(); ++i) {
        try {
            a.reader = std::make_unique<bit7z::BitArchiveReader>(*a.lib, file, bit7z::ArchiveStartOffset::FileStart,
                                                                 *formats[i], password);
            return;
        } catch (const bit7z::BitException& e) {
            if (i + 1 == formats.size() || e.code() == bit7z::BitFailureSource::WrongPassword) {
                throw;
            }
        }
    }
}

ArcError Open(OpenArchive& a, const std::wstring& dll, const std::wstring& archive, const std::wstring& password,
              ArcProgress& progress) {
    if (dll.empty()) {
        return {ArcStatus::NoEngine, 0, {}};
    }
    if (GetFileAttributesW(archive.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return {ArcStatus::Failed, GetLastError(), archive};
    }
    try {
        a.lib = std::make_unique<bit7z::Bit7zLibrary>(dll);
    } catch (const std::exception&) {
        return {ArcStatus::NoEngine, 0, {}};
    }
    const std::wstring name = FileNameOf(archive);
    ArcError e = Guarded(progress, [&] { OpenWith(a, archive, name, password); });
    if (!e.Ok() || !IsTarGz(name)) {
        return e;
    }
    a.temp.path = NewArchiveTempDir();
    if (a.temp.path.empty()) {
        return {ArcStatus::Failed, ERROR_CANNOT_MAKE, {}};
    }
    return Guarded(progress, [&] {
        Connect(*a.reader, progress);
        a.reader->extractTo(a.temp.path, bit7z::RenameCallback([](const bit7z::BitArchiveItem& item) {
                                return item.isDir() ? std::wstring() : std::wstring(L"inner.tar");
                            }));
        a.reader.reset();
        OpenWith(a, JoinPath(a.temp.path, L"inner.tar"), L"inner.tar", {});
    });
}

// Safe path of an entry. A plain .gz may store no name, or an unusable one: the archive's name is used.
bool EntryPath(const bit7z::BitArchiveItem& item, const std::wstring& archive, std::wstring* path) {
    if (SafeEntryPath(item.path(), path)) {
        return true;
    }
    if (EndsWith(LowerText(archive), L".gz") && !IsTarGz(archive)) {
        *path = ArchiveStem(FileNameOf(archive));
        return true;
    }
    return false;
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
    for (const wchar_t* ext : {L".zip", L".7z", L".rar", L".gz", L".tgz", L".tar"}) {
        if (EndsWith(s, ext)) {
            return true;
        }
    }
    return false;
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

    OpenArchive a;
    *error = Open(a, dll, archive, password, progress);
    if (!error->Ok()) {
        return nullptr;
    }
    auto list = std::make_shared<ArchiveList>();
    *error = Guarded(progress, [&] {
        for (const auto& item : *a.reader) {
            if (progress.cancel) {
                break;
            }
            if (list->entries.size() >= kMaxArchiveEntries) {
                list->truncated = true;
                break;
            }
            ArchiveEntry e;
            if (!EntryPath(item, archive, &e.path)) {
                ++list->skipped;
                continue;
            }
            e.isDir = item.isDir();
            e.size = e.isDir ? 0 : item.size();
            const bit7z::BitPropVariant time = item.itemProperty(bit7z::BitProperty::MTime);
            if (time.isFileTime()) {
                e.modified = time.getFileTime();
            }
            e.attributes = item.attributes() & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
            list->entries.push_back(std::move(e));
        }
    });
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
    OpenArchive a;
    ArcError e = Open(a, dll, archive, password, progress);
    if (!e.Ok()) {
        return e;
    }
    std::unordered_set<std::wstring> wanted;
    for (const auto& i : items) {
        wanted.insert(LowerText(i));
    }
    const std::wstring prefix = base.empty() ? std::wstring() : LowerText(base) + L"\\";
    auto selected = [&](const std::wstring& lower) {
        if (lower.size() <= prefix.size() || lower.compare(0, prefix.size(), prefix) != 0) {
            return false;
        }
        if (wanted.empty()) {
            return true;
        }
        for (size_t end = lower.size(); end != std::wstring::npos && end > 0; end = lower.rfind(L'\\', end - 1)) {
            if (wanted.count(lower.substr(0, end))) {
                return true;
            }
        }
        return false;
    };
    std::unordered_set<std::wstring> written;
    e = Guarded(progress, [&] {
        Connect(*a.reader, progress);
        a.reader->setOverwriteMode(bit7z::OverwriteMode::None);
        // Returning an empty name skips the entry.
        a.reader->extractTo(destDir, bit7z::RenameCallback([&](const bit7z::BitArchiveItem& item) -> std::wstring {
                                std::wstring path;
                                if (!EntryPath(item, archive, &path)) {
                                    ++*skipped;
                                    return {};
                                }
                                const std::wstring lower = LowerText(path);
                                if (!selected(lower)) {
                                    return {};
                                }
                                const bool link = item.isSymLink() ||
                                                  item.itemProperty(bit7z::BitProperty::HardLink).isString();
                                if (link || (!item.isDir() && !written.insert(lower).second)) {
                                    ++*skipped;
                                    return {};
                                }
                                return path.substr(prefix.size());
                            }));
    });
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
