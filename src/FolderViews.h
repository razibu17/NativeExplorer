#pragma once

#include "Common.h"

#include <list>
#include <optional>
#include <unordered_map>

enum class ViewMode { Icons = 0, Small = 2, List = 3, Details = 4, Photos = 5 };  // saved in the registry

// When a media column is shown.
enum class ColumnShow { Auto = 0, Always = 1, Never = 2 };

// Sizes offered, in logical pixels (96 dpi).
inline constexpr int kIconSizes[] = {96, 128, 160, 192, 224, 256};
inline constexpr int kPhotoSizes[] = {100, 140, 180, 220, 280, 360, 460};  // row height of the Photos view

// How a folder is displayed.
struct FolderLook {
    ViewMode view = ViewMode::Details;
    int iconSize = 192;
    int photoSize = 220;
    int sortCol = 0;  // kCol…
    bool sortAsc = true;
    ColumnShow dimensions = ColumnShow::Auto;
    ColumnShow duration = ColumnShow::Auto;
    bool created = false;
    bool attributes = false;

    bool operator==(const FolderLook&) const = default;
};

// "4;192;220;0;1;0;0;0;0|C:\Folder". Reading returns nothing for an unknown format or value.
std::wstring FolderLookText(const std::wstring& path, const FolderLook& look);
std::optional<std::pair<std::wstring, FolderLook>> ReadFolderLook(const std::wstring& text);

// Folders displayed differently from the default, the most recently changed first.
class FolderViews {
public:
    static constexpr size_t kMax = 500;

    void Load(const std::vector<std::wstring>& lines);
    std::vector<std::wstring> Lines() const;
    const FolderLook* Find(const std::wstring& path) const;
    void Set(const std::wstring& path, const FolderLook& look);
    void Clear();
    size_t Count() const { return entries_.size(); }

private:
    using Entry = std::pair<std::wstring, FolderLook>;
    std::list<Entry> entries_;
    std::unordered_map<std::wstring, std::list<Entry>::iterator> index_;  // by lowercase path
};
