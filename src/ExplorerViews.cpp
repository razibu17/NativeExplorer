// How folders are displayed: views, sizes, and the look remembered for each folder.

#include "ExplorerWindow.h"
#include "MediaInfo.h"
#include "Sorting.h"

namespace {

template <size_t N>
int Neighbor(const int (&sizes)[N], int size, int step) {
    const auto it = std::find(std::begin(sizes), std::end(sizes), size);
    const int at = it == std::end(sizes) ? 0 : static_cast<int>(it - std::begin(sizes));
    return std::clamp(at + step, 0, static_cast<int>(N) - 1);
}

}  // namespace

// The date is part of the key: a file that changed is read again.
std::wstring MediaKey(const FileItem& item) {
    const ULONGLONG stamp = (static_cast<ULONGLONG>(item.modified.dwHighDateTime) << 32) | item.modified.dwLowDateTime;
    std::wstring key = item.path;
    CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
    return key + L"|" + std::to_wstring(stamp) + L"|" + std::to_wstring(item.size);
}

UINT ViewCommand(const FolderLook& look) {
    switch (look.view) {
    case ViewMode::Photos:
        return IDM_VIEW_PHOTOS;
    case ViewMode::Icons:
        return look.iconSize > 192 ? IDM_VIEW_XLARGE : look.iconSize > 128 ? IDM_VIEW_LARGE : IDM_VIEW_MEDIUM;
    case ViewMode::Small:
        return IDM_VIEW_SMALL;
    case ViewMode::List:
        return IDM_VIEW_LIST;
    default:
        return IDM_VIEW_DETAILS;
    }
}

// Ctrl+mouse wheel: details, list, small icons, then larger and larger icons. In the Photos view, the size only.
void ExplorerWindow::CycleView(int paneIndex, int delta) {
    SetActivePane(paneIndex, false);
    const FolderLook& look = ActiveTab().look;
    const int larger = delta < 0 ? 1 : -1;
    if (look.view == ViewMode::Photos) {
        SetView(ViewMode::Photos, kPhotoSizes[Neighbor(kPhotoSizes, look.photoSize, larger)]);
        return;
    }
    if (look.view == ViewMode::Icons && (larger > 0 || look.iconSize != kIconSizes[0])) {
        SetView(ViewMode::Icons, kIconSizes[Neighbor(kIconSizes, look.iconSize, larger)]);
        return;
    }
    const ViewMode order[] = {ViewMode::Details, ViewMode::List, ViewMode::Small, ViewMode::Icons};
    const int at = static_cast<int>(std::find(std::begin(order), std::end(order), look.view) - std::begin(order));
    const ViewMode next = order[std::clamp(at + larger, 0, 3)];
    SetView(next, next == ViewMode::Icons ? kIconSizes[0] : 0);
}

void ExplorerWindow::SetView(ViewMode mode, int size) {
    Tab& t = ActiveTab();
    const FolderLook before = t.look;
    t.look.view = mode;
    if (size > 0) {
        (mode == ViewMode::Photos ? t.look.photoSize : t.look.iconSize) = size;
    }
    if (t.look == before) {
        return;
    }
    LookChanged(t);
    ApplyLook(activePane_);
    UpdateMenuChecks();
}

void ExplorerWindow::ApplyLook(int paneIndex) {
    ApplyView(paneIndex);
    EnsureColumns(paneIndex);
    UpdateSortHeader(paneIndex);
    StartMediaInfo(paneIndex, panes_[paneIndex].Cur());
    InvalidateRect(panes_[paneIndex].list, nullptr, TRUE);
}

void ExplorerWindow::UseFolderLook(Tab& tab) const {
    if (!rememberViews_) {
        return;  // the tab keeps its look from folder to folder
    }
    const FolderLook* own = tab.archive.empty() ? folderViews_.Find(tab.path) : nullptr;
    tab.look = own ? *own : defaultLook_;
}

// Search results and archives are not remembered.
void ExplorerWindow::LookChanged(const Tab& tab) {
    if (!rememberViews_) {
        defaultLook_ = tab.look;
        defaultLook_.sortCol = kColName;
        defaultLook_.sortAsc = true;
        return;
    }
    if (tab.searchMode || !tab.archive.empty() || tab.path.empty()) {
        return;
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        folderViews_.Set(tab.path, tab.look);
        return;
    }
    folderViews_.Load(RegReadMulti(key, L"FolderViews", FolderViews::kMax));  // another window may have added some
    folderViews_.Set(tab.path, tab.look);
    RegWriteMulti(key, L"FolderViews", folderViews_.Lines());
    RegCloseKey(key);
}

void ExplorerWindow::ForgetViews() {
    folderViews_.Clear();
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_WRITE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, L"FolderViews");
        RegCloseKey(key);
    }
    for (int i = 0; i < 2; ++i) {
        for (auto& t : panes_[i].tabList) {
            if (!t->searchMode) {
                const bool sort = t->look.sortCol != defaultLook_.sortCol || t->look.sortAsc != defaultLook_.sortAsc;
                t->look = defaultLook_;
                if (sort) {
                    ApplyFilterAndSort(i, *t, nullptr);
                }
            }
        }
        ApplyLook(i);
    }
    UpdateMenuChecks();
}

void ExplorerWindow::UseViewForAll() {
    const size_t count = folderViews_.Count();
    if (count > 0 && MessageBoxW(hwnd_, Fmt(S::ViewForAllFmt, count).c_str(), L"Native Explorer",
                                 MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }
    defaultLook_ = ActiveTab().look;
    if (defaultLook_.sortCol == kColLocation) {
        defaultLook_.sortCol = kColName;
    }
    ForgetViews();
    FlashStatus(T(S::ViewForAllDone));
}

void ExplorerWindow::SetRememberViews(bool remember) {
    rememberViews_ = remember;
    if (!remember) {
        defaultLook_.view = ActiveTab().look.view;  // from here on, one view for the folders opened next
        defaultLook_.iconSize = ActiveTab().look.iconSize;
        defaultLook_.photoSize = ActiveTab().look.photoSize;
    }
    UpdateMenuChecks();
}

// Large preview of the selected item (Space).
void ExplorerWindow::ToggleQuickView() {
    if (quickView_.IsOpen()) {
        quickView_.Close();
        return;
    }
    if (!ActiveTab().archive.empty()) {
        FlashStatus(T(S::QuickViewArchive));
        return;
    }
    if (SelectedIndices(activePane_).empty()) {
        MessageBeep(MB_OK);
        return;
    }
    if (quickView_.Show(hwnd_, instance_, font_, iconFontOk_ ? iconFont_ : nullptr, pal_)) {
        preview_.Suspend(true);  // one at a time
        UpdateQuickView();
    }
}

void ExplorerWindow::UpdateQuickView() {
    if (!quickView_.IsOpen()) {
        return;
    }
    const Tab& t = ActiveTab();
    const auto idx = SelectedIndices(activePane_);
    const HWND focus = GetFocus();
    if (idx.empty() || !t.archive.empty()) {
        quickView_.ShowPath({}, false);
    } else {
        // Several items selected: the one with the focus.
        const int focused = ListView_GetNextItem(ActivePane().list, -1, LVNI_FOCUSED);
        const bool use = std::find(idx.begin(), idx.end(), focused) != idx.end();
        const FileItem& it = t.viewItems[static_cast<size_t>(use ? focused : idx[0])];
        quickView_.ShowPath(it.path, it.isDir);
    }
    if (focus && GetFocus() != focus && IsWindow(focus)) {
        SetFocus(focus);  // taken by some preview handlers
    }
}

// --- Photos view ----------------------------------------------------------------------------------

void ExplorerWindow::UpdatePhotos(int paneIndex) {
    Pane& p = panes_[paneIndex];
    // An empty list shows its message (empty folder, loading, error).
    const bool show = p.Cur().look.view == ViewMode::Photos && IsWindowVisible(p.list) && ListView_GetItemCount(p.list) > 0;
    if (show && p.photos.Shown()) {
        p.photos.Reload();
    } else {
        p.photos.Show(show);
    }
}

void ExplorerWindow::RedrawList(int paneIndex) {
    InvalidateRect(panes_[paneIndex].list, nullptr, FALSE);
    panes_[paneIndex].photos.Invalidate();
}

int ExplorerWindow::HitItem(int paneIndex, POINT client) const {
    const Pane& p = panes_[paneIndex];
    if (p.photos.Shown()) {
        return p.photos.Hit(client);
    }
    LVHITTESTINFO hit{};
    hit.pt = client;
    const int index = ListView_HitTest(p.list, &hit);
    return (hit.flags & LVHT_ONITEM) ? index : -1;
}

void ExplorerWindow::EditItemName(int paneIndex, int index) {
    Pane& p = panes_[paneIndex];
    if (BlockedInArchive(p.Cur())) {
        return;
    }
    if (p.photos.Shown()) {
        p.photos.EditName(index);
    } else {
        ListView_EditLabel(p.list, index);
    }
}

PhotoItem ExplorerWindow::PhotoAt(int pane, int index) {
    PhotoItem item;
    const Pane& p = panes_[pane];
    const Tab& t = *p.tabList[static_cast<size_t>(p.active)];
    if (index < 0 || index >= static_cast<int>(t.viewItems.size())) {
        return item;
    }
    const FileItem& f = t.viewItems[static_cast<size_t>(index)];
    item.name = f.name;
    item.key = MediaKey(f);
    item.isDir = f.isDir;
    if (!t.archive.empty()) {
        // Inside an archive: the pictures, read by the archive reader (see ThumbnailLoader). Videos keep their icon.
        item.media = !f.isDir && IsPictureFile(f.name);
        item.thumbnail = item.media;
        item.noPlay = true;
        item.dimmed = (f.attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
        item.target = index == p.dropHighlight;
        return item;
    }
    item.media = !f.isDir && IsMediaFile(f.name);
    item.video = item.media && IsVideoFile(f.name);
    item.durationMs = f.durationMs;
    item.thumbnail = item.media || (f.isDir && OnFixedDrive(f.path));
    item.cloud = (f.attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
                                  FILE_ATTRIBUTE_RECALL_ON_OPEN)) != 0;
    item.dimmed = (f.attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
    item.target = index == p.dropHighlight;
    item.ratio = f.width && f.height ? static_cast<float>(f.width) / static_cast<float>(f.height) : 0.0f;
    return item;
}

int ExplorerWindow::PhotoIcon(int pane, int index) {
    const auto& items = panes_[pane].Cur().viewItems;
    return index >= 0 && index < static_cast<int>(items.size()) ? SystemIcon(items[static_cast<size_t>(index)]) : -1;
}

std::wstring ExplorerWindow::PhotoArchive(int pane) {
    return panes_[pane].Cur().archive;
}

std::wstring ExplorerWindow::PhotoPath(int pane, int index) {
    const auto& items = panes_[pane].Cur().viewItems;
    return index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].path : std::wstring();
}

void ExplorerWindow::PhotoOpen(int pane) {
    SetActivePane(pane, false);
    OpenSelection();
}

void ExplorerWindow::PhotoOpenTab(int pane, int index) {
    const auto& items = panes_[pane].Cur().viewItems;
    if (index < static_cast<int>(items.size()) && items[static_cast<size_t>(index)].isDir) {
        NewTab(pane, items[static_cast<size_t>(index)].path, false);
    }
}

void ExplorerWindow::PhotoHover(int pane, int index) {
    const auto& items = panes_[pane].Cur().viewItems;
    photoHover_ = index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].name : L"";
    UpdateStatus();
}

void ExplorerWindow::PhotoRenamed(int pane, int index, const std::wstring& name) {
    RenameInPlace(pane, index, name);
}
