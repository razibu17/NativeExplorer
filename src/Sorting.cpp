#include "Sorting.h"

#include "MediaInfo.h"

std::string NameSortKey(const std::wstring& name) {
    constexpr DWORD kFlags = LCMAP_SORTKEY | NORM_IGNORECASE | SORT_DIGITSASNUMBERS;
    BYTE buffer[1024];
    const int length = static_cast<int>(name.size());
    if (length == 0) {
        return {};
    }
    int n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, kFlags, name.c_str(), length, reinterpret_cast<LPWSTR>(buffer),
                          sizeof(buffer), nullptr, nullptr, 0);
    if (n > 0) {
        return std::string(reinterpret_cast<const char*>(buffer), static_cast<size_t>(n));
    }
    n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, kFlags, name.c_str(), length, nullptr, 0, nullptr, nullptr, 0);
    std::string key(static_cast<size_t>(std::max(n, 0)), '\0');
    if (n > 0) {
        LCMapStringEx(LOCALE_NAME_USER_DEFAULT, kFlags, name.c_str(), length, reinterpret_cast<LPWSTR>(key.data()), n,
                      nullptr, nullptr, 0);
    }
    return key;
}

void FillSortKeys(std::vector<FileItem>& items) {
    for (auto& item : items) {
        if (item.sortKey.empty()) {
            item.sortKey = NameSortKey(item.name);
        }
    }
}

void SortRows(std::vector<const FileItem*>& rows, int column, bool ascending) {
    std::stable_sort(rows.begin(), rows.end(), [=](const FileItem* pa, const FileItem* pb) {
        const FileItem& a = *pa;
        const FileItem& b = *pb;
        if (a.isDir != b.isDir) {
            return a.isDir;
        }
        int cmp = 0;
        switch (column) {
        case kColDimensions:
        case kColDuration: {
            const bool hasA = column == kColDimensions ? a.width != 0 : a.durationMs != 0;
            const bool hasB = column == kColDimensions ? b.width != 0 : b.durationMs != 0;
            if (hasA != hasB) {
                return hasA;  // files without a value last, whatever the direction
            }
            if (!hasA) {
                return a.sortKey < b.sortKey;
            }
            const MediaInfo ma{a.width, a.height, a.durationMs};
            const MediaInfo mb{b.width, b.height, b.durationMs};
            cmp = column == kColDimensions ? CompareDimensions(ma, mb) : CompareDuration(ma, mb);
            break;
        }
        case kColDate:
            cmp = CompareFileTime(&a.modified, &b.modified);
            break;
        case kColCreated:
            cmp = CompareFileTime(&a.created, &b.created);
            break;
        case kColType:
            cmp = CompareStringOrdinal(a.typeName.c_str(), -1, b.typeName.c_str(), -1, TRUE) - CSTR_EQUAL;
            break;
        case kColSize:
            cmp = (a.size > b.size) - (a.size < b.size);
            break;
        case kColAttributes:
            cmp = FormatAttributes(a.attributes).compare(FormatAttributes(b.attributes));
            break;
        case kColLocation:
            cmp = StrCmpLogicalW(a.location.c_str(), b.location.c_str());
            break;
        default:
            break;
        }
        if (cmp == 0) {
            cmp = a.sortKey.compare(b.sortKey);
        }
        return ascending ? cmp < 0 : cmp > 0;
    });
}

std::wstring FormatAttributes(DWORD attributes) {
    static constexpr struct {
        DWORD flag;
        wchar_t letter;
    } kLetters[] = {{FILE_ATTRIBUTE_READONLY, L'R'},   {FILE_ATTRIBUTE_HIDDEN, L'H'},
                    {FILE_ATTRIBUTE_SYSTEM, L'S'},     {FILE_ATTRIBUTE_ARCHIVE, L'A'},
                    {FILE_ATTRIBUTE_COMPRESSED, L'C'}, {FILE_ATTRIBUTE_ENCRYPTED, L'E'},
                    {FILE_ATTRIBUTE_REPARSE_POINT, L'L'}, {FILE_ATTRIBUTE_OFFLINE, L'O'}};
    std::wstring text;
    for (const auto& l : kLetters) {
        if (attributes & l.flag) {
            text += l.letter;
        }
    }
    return text;
}

bool SameListing(const std::vector<FileItem>& a, const std::vector<FileItem>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const FileItem& x, const FileItem& y) {
        return x.isDir == y.isDir && x.attributes == y.attributes &&
               (x.isDir || x.size == y.size) &&  // the size of a folder is computed on demand
               CompareFileTime(&x.modified, &y.modified) == 0 && CompareFileTime(&x.created, &y.created) == 0 &&
               x.name == y.name && x.iconIndex == y.iconIndex && x.typeName == y.typeName;
    });
}
