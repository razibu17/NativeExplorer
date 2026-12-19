#include "FolderSync.h"

#include <map>

namespace {

struct NameLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};
using Listing = std::map<std::wstring, std::pair<SyncSide, bool /* system item */>, NameLess>;

DWORD ListFolder(const std::wstring& dir, Listing* out) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(JoinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : e;  // empty drive root
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        const DWORD attr = fd.dwFileAttributes;
        SyncSide s;
        s.stamp.exists = true;
        s.stamp.size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        s.stamp.time = fd.ftLastWriteTime;
        s.isDir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        // OneDrive files are reparse points too, but not links.
        s.link = (attr & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
        s.offline = (attr & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN)) != 0;
        constexpr DWORD kSystem = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
        (*out)[fd.cFileName] = {s, (attr & kSystem) == kSystem};
    } while (FindNextFileW(h, &fd));
    const DWORD e = GetLastError();
    FindClose(h);
    return e == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : e;
}

struct File {
    HANDLE h;
    explicit File(const std::wstring& path)
        : h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {}
    ~File() {
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

// False if the contents differ or could not be read.
bool SameContent(const std::wstring& a, const std::wstring& b, const std::atomic<bool>& cancel) {
    const File fa(a);
    const File fb(b);
    if (fa.h == INVALID_HANDLE_VALUE || fb.h == INVALID_HANDLE_VALUE) {
        return false;
    }
    constexpr DWORD kBlock = 1 << 20;
    std::vector<BYTE> ba(kBlock);
    std::vector<BYTE> bb(kBlock);
    for (;;) {
        DWORD na = 0;
        DWORD nb = 0;
        if (cancel || !ReadFile(fa.h, ba.data(), kBlock, &na, nullptr) || !ReadFile(fb.h, bb.data(), kBlock, &nb, nullptr) ||
            na != nb || memcmp(ba.data(), bb.data(), na) != 0) {
            return false;
        }
        if (na == 0) {
            return true;
        }
    }
}

SyncState CompareDates(const FileStamp& l, const FileStamp& r) {
    if (SameTime(l.time, r.time)) {
        return SyncState::Different;
    }
    return CompareFileTime(&l.time, &r.time) > 0 ? SyncState::LeftNewer : SyncState::RightNewer;
}

bool FolderId(const std::wstring& dir, BY_HANDLE_FILE_INFORMATION* info) {
    HANDLE h = CreateFileW(dir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool ok = GetFileInformationByHandle(h, info) != FALSE;
    CloseHandle(h);
    return ok;
}

// Real path of the folder: no drive substitution, link or short name left.
std::wstring FinalPath(const std::wstring& dir) {
    HANDLE h = CreateFileW(dir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return dir;
    }
    std::wstring out(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, out.data(), static_cast<DWORD>(out.size()), 0);
    CloseHandle(h);
    if (n == 0 || n >= out.size()) {
        return dir;
    }
    out.resize(n);
    return out;
}

}  // namespace

bool SameTime(const FILETIME& a, const FILETIME& b) {
    const ULONGLONG x = (static_cast<ULONGLONG>(a.dwHighDateTime) << 32) | a.dwLowDateTime;
    const ULONGLONG y = (static_cast<ULONGLONG>(b.dwHighDateTime) << 32) | b.dwLowDateTime;
    return (x > y ? x - y : y - x) <= 2 * 10000000ull;
}

SyncRoots CheckSyncRoots(const std::wstring& left, const std::wstring& right) {
    BY_HANDLE_FILE_INFORMATION a{};
    BY_HANDLE_FILE_INFORMATION b{};
    const std::wstring l = FinalPath(left);
    const std::wstring r = FinalPath(right);
    if (EqualsPath(l, r) || (FolderId(left, &a) && FolderId(right, &b) && a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
                             a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow)) {
        return SyncRoots::Same;
    }
    return IsSameOrInside(l, r) || IsSameOrInside(r, l) ? SyncRoots::Nested : SyncRoots::Ok;
}

SyncResult CompareTrees(const std::wstring& left, const std::wstring& right, const SyncOptions& options,
                        const std::atomic<bool>& cancel, std::atomic<std::uint64_t>* scanned) {
    SyncResult out;
    struct Folder {
        std::wstring rel;
        bool left;
        bool right;
    };
    std::vector<Folder> stack{{L"", true, true}};
    while (!stack.empty() && !cancel) {
        const Folder f = std::move(stack.back());
        stack.pop_back();
        Listing ll;
        Listing rl;
        const DWORD le = f.left ? ListFolder(JoinPath(left, f.rel), &ll) : ERROR_SUCCESS;
        const DWORD re = f.right ? ListFolder(JoinPath(right, f.rel), &rl) : ERROR_SUCCESS;
        if (le || re) {
            // Safety: the files of a folder that cannot be read would look "missing".
            if (f.rel.empty()) {
                out.error = le ? le : re;
                return out;
            }
            out.unread.push_back(f.rel);
            continue;
        }
        Listing names = ll;
        names.insert(rl.begin(), rl.end());
        std::vector<Folder> sub;
        for (const auto& entry : names) {
            const std::wstring& name = entry.first;
            const auto li = ll.find(name);
            const auto ri = rl.find(name);
            if ((li != ll.end() && li->second.second) || (ri != rl.end() && ri->second.second)) {
                continue;
            }
            if (scanned) {
                ++*scanned;
            }
            SyncItem item;
            item.rel = f.rel.empty() ? name : JoinPath(f.rel, name);
            if (li != ll.end()) {
                item.left = li->second.first;
            }
            if (ri != rl.end()) {
                item.right = ri->second.first;
            }
            const bool l = item.left.stamp.exists;
            const bool r = item.right.stamp.exists;
            if (item.left.link || item.right.link || (l && r && item.left.isDir != item.right.isDir)) {
                item.state = SyncState::Blocked;
            } else if (item.left.isDir || item.right.isDir) {
                if (options.subfolders) {
                    sub.push_back({item.rel, l, r});
                }
                continue;
            } else if (!r) {
                item.state = SyncState::LeftOnly;
            } else if (!l) {
                item.state = SyncState::RightOnly;
            } else {
                const bool sameSize = item.left.stamp.size == item.right.stamp.size;
                if (sameSize && options.content && !item.left.offline && !item.right.offline) {
                    item.state = SameContent(JoinPath(left, item.rel), JoinPath(right, item.rel), cancel)
                                     ? SyncState::Same
                                     : CompareDates(item.left.stamp, item.right.stamp);
                } else {
                    item.state = CompareDates(item.left.stamp, item.right.stamp);
                    if (sameSize && item.state == SyncState::Different) {
                        item.state = SyncState::Same;
                    }
                }
            }
            out.items.push_back(std::move(item));
        }
        for (auto it = sub.rbegin(); it != sub.rend(); ++it) {
            stack.push_back(std::move(*it));
        }
    }
    return out;
}

SyncAction DefaultAction(SyncState state, bool mirror) {
    switch (state) {
    case SyncState::LeftNewer:
    case SyncState::LeftOnly:
        return SyncAction::ToRight;
    case SyncState::RightNewer:
        return mirror ? SyncAction::ToRight : SyncAction::ToLeft;
    case SyncState::RightOnly:
        return mirror ? SyncAction::DeleteRight : SyncAction::ToLeft;
    default:
        return SyncAction::None;  // same date but different files: the user decides
    }
}

SyncAction NextAction(const SyncItem& item) {
    if (item.state == SyncState::Same || item.state == SyncState::Blocked) {
        return SyncAction::None;
    }
    if (item.state == SyncState::LeftOnly) {
        return item.action == SyncAction::None      ? SyncAction::ToRight
               : item.action == SyncAction::ToRight ? SyncAction::DeleteLeft
                                                    : SyncAction::None;
    }
    if (item.state == SyncState::RightOnly) {
        return item.action == SyncAction::None     ? SyncAction::ToLeft
               : item.action == SyncAction::ToLeft ? SyncAction::DeleteRight
                                                   : SyncAction::None;
    }
    return item.action == SyncAction::None      ? SyncAction::ToRight
           : item.action == SyncAction::ToRight ? SyncAction::ToLeft
                                                : SyncAction::None;
}

SyncTotals CountActions(const std::vector<SyncItem>& items) {
    SyncTotals t;
    for (const auto& it : items) {
        if (it.action == SyncAction::None) {
            continue;
        }
        if (it.action == SyncAction::DeleteLeft || it.action == SyncAction::DeleteRight) {
            ++t.remove;
            continue;
        }
        const bool toRight = it.action == SyncAction::ToRight;
        t.bytes += (toRight ? it.left : it.right).stamp.size;
        if (!(toRight ? it.right : it.left).stamp.exists) {
            ++t.create;
        } else {
            ++t.replace;
            if (it.state == (toRight ? SyncState::RightNewer : SyncState::LeftNewer)) {
                ++t.replaceNewer;
            }
        }
    }
    return t;
}

FileOpRequest BuildSyncRequest(const std::wstring& left, const std::wstring& right, const std::vector<SyncItem>& items) {
    FileOpRequest req;
    req.kind = FileOpKind::Sync;
    for (const auto& it : items) {
        if (it.action == SyncAction::None) {
            continue;
        }
        const bool fromLeft = it.action == SyncAction::ToRight || it.action == SyncAction::DeleteLeft;
        const std::wstring from = JoinPath(fromLeft ? left : right, it.rel);
        const std::wstring to = JoinPath(fromLeft ? right : left, it.rel);
        FileOpItem op;
        op.src = from;
        op.destDir = ParentPath(to);
        op.newName = FileNameOf(it.rel);
        op.from = (fromLeft ? it.left : it.right).stamp;
        op.to = (fromLeft ? it.right : it.left).stamp;
        op.remove = it.action == SyncAction::DeleteLeft || it.action == SyncAction::DeleteRight;
        req.items.push_back(std::move(op));
    }
    return req;
}

std::vector<int> FilesToCopy(const std::vector<FileItem>& a, const std::vector<FileItem>& b) {
    std::map<std::wstring, const FileItem*, NameLess> other;
    for (const auto& f : b) {
        other[f.name] = &f;
    }
    std::vector<int> out;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].isDir) {
            continue;
        }
        const auto found = other.find(a[i].name);
        bool mark = found == other.end();
        if (!mark && !found->second->isDir) {
            const FileItem& f = *found->second;
            mark = SameTime(a[i].modified, f.modified) ? a[i].size != f.size
                                                       : CompareFileTime(&a[i].modified, &f.modified) > 0;
        }
        if (mark) {
            out.push_back(static_cast<int>(i));
        }
    }
    return out;
}
