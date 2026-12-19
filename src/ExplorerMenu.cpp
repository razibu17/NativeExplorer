// Context menus of the list and the tree. The Windows menu is shown by the helper process
// (see MenuHost.h) and answers later; our own basic menu replaces it when that fails.

#include "ExplorerWindow.h"

namespace {

// Our entries in the Windows menu.
constexpr UINT kCmdNewTab = 0x8001;
constexpr UINT kCmdOtherPane = 0x8002;
constexpr UINT kCmdOpenLocation = 0x8003;
constexpr UINT kCmdFolderSize = 0x8004;
constexpr UINT kCmdAddFavorite = 0x8005;
// Basic menu.
constexpr UINT kOwnOpen = 0x8101;
constexpr UINT kOwnCut = 0x8103;
constexpr UINT kOwnCopy = 0x8104;
constexpr UINT kOwnPaste = 0x8105;
constexpr UINT kOwnDelete = 0x8106;
constexpr UINT kOwnRename = 0x8107;
constexpr UINT kOwnCopyPath = 0x8108;
constexpr UINT kOwnNewFolder = 0x8109;
constexpr UINT kOwnProperties = 0x810A;
constexpr UINT kOwnWait = 0x810B;

// Building the Windows menu usually takes less than a second. The first one for a type of file can take
// three or four, when many other programs added their extensions. The window stays usable meanwhile.
constexpr UINT kMenuPatienceMs = 8000;
constexpr UINT kMenuLongPatienceMs = 60000;

bool SameParent(const std::vector<std::wstring>& paths) {
    const std::wstring parent = ParentPath(paths[0]);
    return std::all_of(paths.begin(), paths.end(),
                       [&](const std::wstring& p) { return EqualsPath(ParentPath(p), parent); });
}

}  // namespace

void ExplorerWindow::OnContextMenu(HWND from, POINT screenPt) {
    if (menuHost_.Waiting()) {
        return;  // the menu already asked for is on its way
    }
    for (const auto& p : panes_) {
        HWND headerWnd = ListView_GetHeader(p.list);
        RECT header{};
        if ((from == p.list || from == headerWnd) && IsWindowVisible(headerWnd) && GetWindowRect(headerWnd, &header) &&
            PtInRect(&header, screenPt)) {
            ShowColumnMenu(screenPt);
            return;
        }
    }
    if (from == tree_) {
        OnTreeContextMenu(screenPt);
        return;
    }

    int paneIndex = -1;
    for (int i = 0; i < 2; ++i) {
        if (from == panes_[i].list) {
            paneIndex = i;
        }
    }
    if (paneIndex < 0) {
        return;
    }
    SetActivePane(paneIndex, false);
    Pane& p = panes_[paneIndex];
    Tab& t = p.Cur();

    if (screenPt.x == -1 && screenPt.y == -1) {
        // Menu key / Shift+F10: menu at the position of the focused item.
        const int focus = ListView_GetNextItem(p.list, -1, LVNI_FOCUSED | LVNI_SELECTED);
        RECT r{};
        if (focus >= 0 && p.photos.Shown()) {
            p.photos.EnsureVisible(focus);
            r = p.photos.ItemRect(focus);
            screenPt = POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        } else if (focus >= 0 && ListView_GetItemRect(p.list, focus, &r, LVIR_LABEL)) {
            screenPt = POINT{r.left, r.bottom};
        } else {
            screenPt = POINT{Scale(8), Scale(8)};
        }
        ClientToScreen(p.list, &screenPt);
    } else {
        POINT pt = screenPt;
        ScreenToClient(p.list, &pt);
        const int idx = HitItem(paneIndex, pt);
        if (idx < 0) {
            ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED);
        } else if ((ListView_GetItemState(p.list, idx, LVIS_SELECTED) & LVIS_SELECTED) == 0) {
            ListView_SetItemState(p.list, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(p.list, idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }

    if (!t.archive.empty()) {
        ShowInsideArchiveMenu(paneIndex, screenPt);  // the Shell knows nothing about these paths
        return;
    }
    menu_ = MenuTarget{};
    menu_.pane = paneIndex;
    menu_.tabId = t.id;
    menu_.folder = t.path;
    menu_.paths = SelectedPaths(paneIndex);
    menu_.pt = screenPt;
    for (int i : SelectedIndices(paneIndex)) {
        const FileItem& it = t.viewItems[static_cast<size_t>(i)];
        if (it.isDir) {
            menu_.dirs.push_back(it.path);
        }
    }
    auto& extras = menu_.extras;
    const auto& paths = menu_.paths;
    if (paths.size() == 1 && menu_.dirs.size() == 1) {
        extras.push_back({kCmdNewTab, T(S::MenuOpenNewTab)});
        if (dual_) {
            extras.push_back({kCmdOtherPane, T(S::MenuOpenOtherPane)});
        }
        if (!IsFavorite(paths[0])) {
            extras.push_back({kCmdAddFavorite, T(S::FavAdd)});
        }
    }
    if (paths.size() == 1 && t.searchMode) {
        extras.push_back({kCmdOpenLocation, T(S::MenuOpenLocation)});
    }
    if (!menu_.dirs.empty()) {
        extras.push_back({kCmdFolderSize, T(S::MenuComputeSize)});
    }
    for (auto& e : ToolExtras(paneIndex)) {
        extras.push_back(std::move(e));
    }
    if (paths.size() > 1 && !SameParent(paths)) {
        // Items from different folders (search results): the Shell menu would only act on part
        // of the selection. Ours always acts on ALL the items.
        ShowSimpleMenu(S::Count);
        return;
    }
    AskForMenu();
}

void ExplorerWindow::OnTreeContextMenu(POINT screenPt) {
    HTREEITEM item = nullptr;
    if (screenPt.x == -1 && screenPt.y == -1) {
        item = TreeView_GetSelection(tree_);
        RECT r{};
        if (item && TreeView_GetItemRect(tree_, item, &r, TRUE)) {
            screenPt = POINT{r.left, r.bottom};
            ClientToScreen(tree_, &screenPt);
        }
    } else {
        TVHITTESTINFO hit{};
        hit.pt = screenPt;
        ScreenToClient(tree_, &hit.pt);
        item = TreeView_HitTest(tree_, &hit);
    }
    const std::wstring path = TreeItemPath(item);
    if (item && ShowFavoriteMenu(item, screenPt)) {
        return;
    }
    if (path.empty() || ParentPath(path).empty()) {
        return;
    }
    menu_ = MenuTarget{};
    menu_.tree = true;
    menu_.pane = activePane_;
    menu_.folder = ParentPath(path);
    menu_.paths = {path};
    menu_.dirs = {path};
    menu_.pt = screenPt;
    if (!IsFavorite(path)) {
        menu_.extras.push_back({kCmdAddFavorite, T(S::FavAdd)});
    }
    AskForMenu();
}

void ExplorerWindow::AskForMenu() {
    MenuRequest request;
    request.pt = menu_.pt;
    request.background = menu_.paths.empty();
    request.extended = menu_.extended = GetKeyState(VK_SHIFT) < 0;
    request.dark = dark_;
    request.app = static_cast<std::uint64_t>(reinterpret_cast<UINT_PTR>(hwnd_));
    request.folder = menu_.folder;
    request.paths = menu_.paths;
    request.extras = menu_.extras;
    if (!menuHost_.Show(hwnd_, std::move(request))) {
        ShowSimpleMenu(S::MenuCrashed);
        return;
    }
    SetTimer(hwnd_, kTimerMenu, menu_.patient ? kMenuLongPatienceMs : kMenuPatienceMs, nullptr);
    SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
}

void ExplorerWindow::OnMenuHost(LPARAM lParam) {
    const MenuHost::Event event = menuHost_.OnMessage(lParam);
    if (menuHost_.Waiting()) {
        SetTimer(hwnd_, kTimerMenu, menu_.patient ? kMenuLongPatienceMs : kMenuPatienceMs, nullptr);
    } else {
        KillTimer(hwnd_, kTimerMenu);
    }
    if (event.failed) {
        ShowSimpleMenu(S::MenuCrashed);
    } else if (event.answered) {
        RunMenuChoice(event.result);
    }
}

// Commands that use the selection of the list must find the one that was right-clicked.
bool ExplorerWindow::MenuSelectionUnchanged() {
    const Pane& p = panes_[menu_.pane];
    const bool same = !menu_.tree && !p.tabList.empty() &&
                      p.tabList[static_cast<size_t>(p.active)]->id == menu_.tabId && SelectedPaths(menu_.pane) == menu_.paths;
    if (!same) {
        MessageBeep(MB_OK);
        FlashStatus(T(S::SelectionChanged));
    }
    return same;
}

void ExplorerWindow::RunMenuChoice(const ContextMenuResult& choice) {
    const MenuTarget target = menu_;  // a command can open another menu
    const auto& paths = target.paths;
    const UINT extra = choice.extraCommand;
    if (choice.verb == L"rename") {
        if (MenuSelectionUnchanged()) {
            SetFocus(panes_[target.pane].list);  // the window is being activated: it must not take the focus back
            RenameSelection();
        }
    } else if (choice.verb == L"copy" || choice.verb == L"cut") {
        CopyPathsToClipboard(hwnd_, paths, choice.verb == L"cut");
    } else if (choice.verb == L"paste") {
        // "Paste" on a folder pastes into it; on the list background, into the current folder.
        PasteInto(paths.size() == 1 && target.dirs.size() == 1 ? paths[0] : target.folder);
    } else if (choice.verb == L"delete") {
        StartDelete(paths, choice.shift);
    } else if (extra >= kFirstToolCommand && extra <= kLastToolCommand) {
        if (MenuSelectionUnchanged()) {
            RunToolCommand(target.pane, extra);
        }
    } else if (extra == kCmdFolderSize) {
        int pi = 0;
        Tab* tab = nullptr;
        if (FindTab(target.tabId, &pi, &tab)) {
            StartDirSizes(pi, *tab, target.dirs);
        }
    } else if (extra == kCmdNewTab && !paths.empty()) {
        NewTab(target.pane, paths[0], true);
    } else if (extra == kCmdAddFavorite && !paths.empty()) {
        AddFavorite(paths[0]);
    } else if (extra == kCmdOtherPane && !paths.empty() && dual_) {
        Navigate(target.pane == 0 ? 1 : 0, paths[0], true);
    } else if (extra == kCmdOpenLocation && !paths.empty()) {
        Navigate(target.pane, ParentPath(paths[0]), true, paths[0]);
    } else if (choice.invoked && !autoRefreshPending_) {
        autoRefreshPending_ = true;
        SetTimer(hwnd_, kTimerAutoRefresh, 500, nullptr);
    }
}

void ExplorerWindow::ShowSimpleMenu(S reason) {
    const auto paths = menu_.paths;
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    if (reason != S::Count) {
        FlashStatus(T(reason));
    }
    if (!paths.empty() && !menu_.tree) {
        AppendMenuW(menu, MF_STRING, kOwnOpen, T(S::MenuOpen));
    }
    if (!menu_.extras.empty()) {
        InsertMenuExtras(menu, menu_.extras, static_cast<UINT>(GetMenuItemCount(menu)));
    }
    if (GetMenuItemCount(menu) > 0) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    if (!paths.empty()) {
        AppendMenuW(menu, MF_STRING, kOwnCut, T(S::MenuCut));
        AppendMenuW(menu, MF_STRING, kOwnCopy, T(S::MenuCopy));
    }
    if (paths.empty() || (paths.size() == 1 && menu_.dirs.size() == 1)) {
        AppendMenuW(menu, MF_STRING, kOwnPaste, T(S::MenuPaste));
    }
    if (!paths.empty()) {
        AppendMenuW(menu, MF_STRING, kOwnDelete,
                    paths.size() > 1 ? Fmt(S::MenuDeleteFmt, paths.size()).c_str() : T(S::MenuDelete));
        if (!menu_.tree) {
            AppendMenuW(menu, MF_STRING, kOwnRename, T(S::MenuRename));
        }
    } else {
        AppendMenuW(menu, MF_STRING, kOwnNewFolder, T(S::MenuNewFolder));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kOwnCopyPath, T(S::MenuCopyPath));
    if (reason == S::MenuSlow) {
        AppendMenuW(menu, MF_STRING, kOwnWait, T(S::MenuWaitWindows));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kOwnProperties, T(S::MenuProperties));
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, menu_.pt.x, menu_.pt.y, hwnd_, nullptr));
    ContextMenuResult choice;
    choice.shift = GetKeyState(VK_SHIFT) < 0;
    DestroyMenu(menu);
    switch (cmd) {
    case 0:
        return;
    case kOwnOpen:
        if (MenuSelectionUnchanged()) {
            OpenSelection();
        }
        return;
    case kOwnCut:
        choice.verb = L"cut";
        break;
    case kOwnCopy:
        choice.verb = L"copy";
        break;
    case kOwnPaste:
        choice.verb = L"paste";
        break;
    case kOwnDelete:
        choice.verb = L"delete";
        break;
    case kOwnRename:
        choice.verb = L"rename";
        break;
    case kOwnNewFolder:
        if (ActiveTab().id == menu_.tabId) {
            NewFolder();
        }
        return;
    case kOwnCopyPath: {
        std::wstring text = paths.empty() ? menu_.folder : std::wstring();
        for (const auto& p : paths) {
            text += (text.empty() ? L"" : L"\r\n") + p;
        }
        CopyTextToClipboard(hwnd_, text);
        return;
    }
    case kOwnProperties:
        ShowPropertiesOf(paths.empty() ? std::vector<std::wstring>{menu_.folder} : paths);
        return;
    case kOwnWait:
        menu_.patient = true;
        AskForMenu();
        return;
    default:
        choice.extraCommand = cmd;
        break;
    }
    RunMenuChoice(choice);
}

void ExplorerWindow::ShowPropertiesOf(const std::vector<std::wstring>& paths) {
    if (paths.size() == 1) {
        ShowProperties(hwnd_, paths[0]);
    } else if (!paths.empty()) {
        ComPtr<IDataObject> data;
        if (SUCCEEDED(CreateDataObjectForPaths(hwnd_, paths, data.Put())) && data) {
            SHMultiFileProperties(data.Get(), 0);
        }
    }
}
