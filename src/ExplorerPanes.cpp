// ExplorerWindow commands that act on both panes: swap, same folder, compare, synchronize.
#include "ExplorerWindow.h"

#include "FolderSync.h"
#include "SyncWindow.h"

bool ExplorerWindow::TwoFolders() {
    if (!dual_) {
        MessageBeep(MB_OK);
        FlashStatus(T(S::NeedTwoPanes));
        return false;
    }
    for (auto& p : panes_) {
        const Tab& t = p.Cur();
        if (t.path.empty() || t.searchMode || !t.archive.empty() || t.error) {
            MessageBeep(MB_OK);
            FlashStatus(T(S::NeedTwoFolders));
            return false;
        }
    }
    return true;
}

// Exchanges the displayed tabs, with their history, view and selection. Background work follows
// the tab (it is addressed by tab id); thumbnails belong to the pane and are requested again.
void ExplorerWindow::SwapPanes() {
    if (!dual_) {
        MessageBeep(MB_OK);
        FlashStatus(T(S::NeedTwoPanes));
        return;
    }
    for (int i = 0; i < 2; ++i) {
        Tab& t = panes_[i].Cur();
        if (!t.hasSaved) {  // otherwise a selection is already waiting for the list to load
            t.saved = CaptureSelection(i);
            t.saved.top = 0;
            t.hasSaved = true;
        }
        SetDropHighlight(i, -1);
    }
    Pane& l = panes_[0];
    Pane& r = panes_[1];
    std::swap(l.tabList[static_cast<size_t>(l.active)], r.tabList[static_cast<size_t>(r.active)]);
    ShowTab(0);
    ShowTab(1);
    UpdateChrome();
    SyncTreeToPath(ActiveTab().path);
    UpdatePreview();
}

void ExplorerWindow::SameFolderInOtherPane() {
    const std::wstring path = ActiveTab().path;
    if (path.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    if (!dual_) {
        SetDualPane(true);
    }
    Navigate(OtherPaneIndex(), path, true);
}

void ExplorerWindow::ComparePanes() {
    if (!TwoFolders()) {
        return;
    }
    if (EqualsPath(panes_[0].Cur().path, panes_[1].Cur().path)) {
        FlashStatus(T(S::CompareSameFolder));
        return;
    }
    size_t count[2]{};
    for (int i = 0; i < 2; ++i) {
        // All the files of the other side, even those hidden by its filter.
        const std::vector<int> found = FilesToCopy(panes_[i].Cur().viewItems, panes_[1 - i].Cur().allItems);
        HWND list = panes_[i].list;
        ListView_SetItemState(list, -1, 0, LVIS_SELECTED);
        for (int row : found) {
            ListView_SetItemState(list, row, LVIS_SELECTED, LVIS_SELECTED);
        }
        if (!found.empty()) {
            ListView_EnsureVisible(list, found.front(), FALSE);
            panes_[i].photos.EnsureVisible(found.front());
        }
        count[i] = found.size();
    }
    FlashStatus(count[0] + count[1] ? Fmt(S::CompareResultFmt, count[0], count[1]) : std::wstring(T(S::CompareIdentical)));
}

void ExplorerWindow::SyncPanes() {
    if (!TwoFolders()) {
        return;
    }
    const std::wstring& left = panes_[0].Cur().path;
    const std::wstring& right = panes_[1].Cur().path;
    const SyncRoots roots = CheckSyncRoots(left, right);
    if (roots != SyncRoots::Ok) {
        MessageBeep(MB_OK);
        FlashStatus(T(roots == SyncRoots::Same ? S::CompareSameFolder : S::CompareNested));
        return;
    }
    ShowSyncWindow(hwnd_, instance_, left, right, font_, *pal_);
}
