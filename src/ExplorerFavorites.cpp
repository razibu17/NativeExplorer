// Pinned favorites: folders that the user adds below the personal folders of the tree.
// The registry holds the list. It is read again before each change, so that two windows do not erase
// each other's favorites.
#include "ExplorerWindow.h"

#include "ShellOps.h"

namespace {

constexpr wchar_t kValue[] = L"Favorites";
constexpr size_t kMaxFavorites = 100;

std::vector<std::wstring> ReadFavorites() {
    std::vector<std::wstring> out;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        out = RegReadMulti(key, kValue, kMaxFavorites);
        RegCloseKey(key);
    }
    return out;
}

void WriteFavorites(const std::vector<std::wstring>& list) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegWriteMulti(key, kValue, list);
        RegCloseKey(key);
    }
}

std::vector<std::wstring>::iterator Find(std::vector<std::wstring>& list, const std::wstring& path) {
    return std::find_if(list.begin(), list.end(), [&](const std::wstring& p) { return EqualsPath(p, path); });
}

}  // namespace

// Adds the pinned folders to the tree, or replaces them. They are not checked: one that is not
// available now (network, USB drive) stays in the list.
void ExplorerWindow::ReloadFavorites() {
    HTREEITEM root = TreeView_GetRoot(tree_);
    if (!root) {
        return;
    }
    ignoreTreeSel_ = true;  // removing the selected item must not trigger a navigation
    for (HTREEITEM c = TreeView_GetChild(tree_, root); c;) {
        HTREEITEM next = TreeView_GetNextSibling(tree_, c);
        if (Find(pinned_, TreeItemPath(c)) != pinned_.end()) {
            TreeView_DeleteItem(tree_, c);
        }
        c = next;
    }
    pinned_.clear();
    const int icon = GetFileIconIndex(L"", true, FILE_ATTRIBUTE_DIRECTORY);
    for (const auto& path : ReadFavorites()) {
        if (!FindChildByPath(root, path)) {  // already there as a personal folder
            AddTreeItem(root, FileNameOf(path), path, true, kTreeFolder, icon);
            pinned_.push_back(path);
        }
    }
    ignoreTreeSel_ = false;
}

bool ExplorerWindow::IsFavorite(const std::wstring& path) {
    HTREEITEM root = TreeView_GetRoot(tree_);
    return root && FindChildByPath(root, path) != nullptr;
}

void ExplorerWindow::AddFavorite(const std::wstring& path) {
    auto list = ReadFavorites();
    if (Find(list, path) == list.end() && !IsFavorite(path)) {
        if (list.size() >= kMaxFavorites) {
            MessageBeep(MB_ICONWARNING);
            return;
        }
        list.push_back(path);
        WriteFavorites(list);
    }
    ReloadFavorites();
    SyncTreeToPath(ActiveTab().path);
    FlashStatus(Fmt(S::FavAddedFmt, path.c_str()));
}

// Menu of a pinned folder. Windows' own menu would open the folder, which may not be available.
// Returns false if the item is not a pinned folder.
bool ExplorerWindow::ShowFavoriteMenu(HTREEITEM item, POINT screenPt) {
    const std::wstring path = TreeItemPath(item);
    if (path.empty() || TreeView_GetParent(tree_, item) != TreeView_GetRoot(tree_) || Find(pinned_, path) == pinned_.end()) {
        return false;
    }
    enum : UINT { kOpenTab = 1, kUp, kDown, kRemove };
    const bool first = EqualsPath(pinned_.front(), path);
    const bool last = EqualsPath(pinned_.back(), path);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kOpenTab, T(S::MenuOpenNewTab));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (first ? MF_GRAYED : 0), kUp, T(S::FavUp));
    AppendMenuW(menu, MF_STRING | (last ? MF_GRAYED : 0), kDown, T(S::FavDown));
    AppendMenuW(menu, MF_STRING, kRemove, T(S::FavRemove));
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd == 0) {
        return true;
    }
    if (cmd == kOpenTab) {
        NewTab(activePane_, path, true);
        return true;
    }
    auto list = ReadFavorites();
    const auto it = Find(list, path);
    if (it != list.end()) {
        if (cmd == kRemove) {
            list.erase(it);
        } else if (cmd == kUp && it != list.begin()) {
            std::iter_swap(it, it - 1);
        } else if (cmd == kDown && it + 1 != list.end()) {
            std::iter_swap(it, it + 1);
        }
        WriteFavorites(list);
    }
    ReloadFavorites();
    SyncTreeToPath(ActiveTab().path);  // the selected item may have been one of them
    return true;
}
