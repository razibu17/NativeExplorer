#include "FolderViews.h"

#include "Sorting.h"

namespace {

std::wstring Key(const std::wstring& path) {
    std::wstring s = StripTrailingSlash(path);
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

template <size_t N>
bool OneOf(int value, const int (&values)[N]) {
    return std::find(std::begin(values), std::end(values), value) != std::end(values);
}

}  // namespace

std::wstring FolderLookText(const std::wstring& path, const FolderLook& l) {
    wchar_t buf[100]{};
    swprintf_s(buf, L"%d;%d;%d;%d;%d;%d;%d;%d;%d|", static_cast<int>(l.view), l.iconSize, l.photoSize, l.sortCol, l.sortAsc,
               static_cast<int>(l.dimensions), static_cast<int>(l.duration), l.created, l.attributes);
    return buf + path;
}

std::optional<std::pair<std::wstring, FolderLook>> ReadFolderLook(const std::wstring& text) {
    const size_t bar = text.find(L'|');
    if (bar == std::wstring::npos || bar + 1 >= text.size()) {
        return std::nullopt;
    }
    int v[9]{};
    int used = 0;
    if (swscanf_s(text.c_str(), L"%d;%d;%d;%d;%d;%d;%d;%d;%d%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7],
                  &v[8], &used) != 9 || static_cast<size_t>(used) != bar) {
        return std::nullopt;
    }
    auto flag = [&](int i) { return v[i] == 0 || v[i] == 1; };
    if (v[0] < 0 || v[0] == 1 || v[0] > 5 || !OneOf(v[1], kIconSizes) || !OneOf(v[2], kPhotoSizes) || v[3] < 0 ||
        v[3] > kColAttributes || v[3] == kColLocation || !flag(4) || v[5] < 0 || v[5] > 2 || v[6] < 0 || v[6] > 2 ||
        !flag(7) || !flag(8)) {
        return std::nullopt;
    }
    FolderLook l;
    l.view = static_cast<ViewMode>(v[0]);
    l.iconSize = v[1];
    l.photoSize = v[2];
    l.sortCol = v[3];
    l.sortAsc = v[4] != 0;
    l.dimensions = static_cast<ColumnShow>(v[5]);
    l.duration = static_cast<ColumnShow>(v[6]);
    l.created = v[7] != 0;
    l.attributes = v[8] != 0;
    return std::pair{text.substr(bar + 1), l};
}

void FolderViews::Load(const std::vector<std::wstring>& lines) {
    Clear();
    for (const auto& line : lines) {
        auto entry = ReadFolderLook(line);
        if (!entry || entries_.size() >= kMax || index_.count(Key(entry->first))) {
            continue;
        }
        entries_.push_back(std::move(*entry));
        index_[Key(entries_.back().first)] = std::prev(entries_.end());
    }
}

std::vector<std::wstring> FolderViews::Lines() const {
    std::vector<std::wstring> lines;
    for (const auto& [path, look] : entries_) {
        lines.push_back(FolderLookText(path, look));
    }
    return lines;
}

const FolderLook* FolderViews::Find(const std::wstring& path) const {
    const auto it = index_.find(Key(path));
    return it == index_.end() ? nullptr : &it->second->second;
}

void FolderViews::Set(const std::wstring& path, const FolderLook& look) {
    const std::wstring key = Key(path);
    if (const auto it = index_.find(key); it != index_.end()) {
        entries_.erase(it->second);
        index_.erase(it);
    }
    entries_.emplace_front(path, look);
    index_[key] = entries_.begin();
    if (entries_.size() > kMax) {
        index_.erase(Key(entries_.back().first));
        entries_.pop_back();
    }
}

void FolderViews::Clear() {
    entries_.clear();
    index_.clear();
}
