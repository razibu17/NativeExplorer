#pragma once

#include "ArchiveJobs.h"
#include "Common.h"
#include "DragDrop.h"
#include "Breadcrumb.h"
#include "PhotoView.h"
#include "QuickView.h"
#include "FileOps.h"
#include "FolderViews.h"
#include "MenuHost.h"
#include "MediaInfo.h"
#include "Preview.h"
#include "ShellOps.h"
#include "TabStrip.h"
#include "Theme.h"
#include "Thumbnails.h"
#include "IconLoader.h"

#include <deque>
#include <unordered_map>

// Asks before opening more files than this at once.
constexpr size_t kMaxOpenAtOnce = 20;

// Context menu command ids handled by RunToolCommand (ExplorerTools.cpp).
constexpr UINT kFirstToolCommand = 0x8200;
constexpr UINT kLastToolCommand = 0x82FF;

// Remembered selection (by path), restored after a refresh / tab switch.
struct SelState {
    std::vector<std::wstring> selected;
    std::wstring focused;
    int top = -1;
    bool editFocused = false;  // start renaming the targeted item (new folder)
};

enum TreeKind { kTreeFavorites = 1, kTreeThisPC = 2, kTreeFolder = 3, kTreeLoading = 4 };

// What Ctrl+Shift+T brings back.
struct ClosedTab {
    int pane = 0;
    std::wstring path;
    std::vector<std::wstring> history;
    size_t historyIndex = 0;
    FolderLook look;
};

struct Tab {
    std::uint64_t id = 0;
    std::wstring path;
    std::wstring archive;  // the archive file, if path is a location inside an archive (read-only)
    std::vector<std::wstring> history;
    size_t historyIndex = 0;
    std::vector<FileItem> allItems;
    std::vector<FileItem> viewItems;
    std::wstring filter;
    FolderLook look;

    std::uint64_t gen = 0;  // generation of the pending request: stale results are ignored
    bool loading = false;
    bool stale = false;     // the folder changed while the tab was not displayed
    DWORD error = 0;

    // Archive being listed (cancelled by a newer request), and what to say about its content.
    std::shared_ptr<ArcProgress> listing;
    std::wstring archiveNote;
    bool passwordRefused = false;  // the prompt was cancelled: automatic refreshes do not ask again
    bool codeWarned = false;       // warning about a hostile archive already shown, same reason

    bool searchMode = false;
    bool searching = false;
    bool searchRegex = false;
    std::wstring searchQuery;
    std::wstring filterError;  // invalid regular expression
    std::shared_ptr<std::atomic<bool>> cancel;
    std::uint64_t searchFound = 0;
    std::uint64_t searchDirs = 0;
    bool searchTruncated = false;

    int dirCount = 0;
    int fileCount = 0;
    std::uint64_t totalBytes = 0;

    // Free space of the volume (computed during enumeration, in the background).
    bool hasSpace = false;
    std::uint64_t freeBytes = 0;
    std::uint64_t diskBytes = 0;

    // Folder sizes computed on demand (key: lowercase path).
    struct DirSize {
        std::uint64_t bytes = 0;
        int state = 0;  // see FileItem::dirSizeState
    };
    std::unordered_map<std::wstring, DirSize> dirSizes;
    std::uint64_t sizeGen = 0;
    std::shared_ptr<std::atomic<bool>> sizeCancel;

    // Dimensions and duration, read in the background (key: MediaKey).
    std::unordered_map<std::wstring, MediaInfo> media;
    bool hasMedia = false;  // the folder contains pictures or videos
    bool hasAudio = false;  // ... or music (Length column)
    std::uint64_t mediaGen = 0;
    std::shared_ptr<std::atomic<bool>> mediaCancel;

    SelState saved;
    bool hasSaved = false;

    // Navigation being checked (resolver thread): nothing changes before the
    // answer; stale answers (different navGen) are ignored.
    std::uint64_t navGen = 0;
    bool navPending = false;
    std::wstring navTarget;        // requested path (shown while it is being checked)
    bool navHistory = false;       // the pending request is a Back / Forward
    size_t navHistoryFirst = 0;    // first history index tried by this request
    bool navBack = false;
    bool navAddHistory = false;
    std::wstring navSelect;
    std::wstring navGone;          // the folder has disappeared: looking for the nearest parent
    std::vector<size_t> navHistoryIndices;  // history index of each candidate sent to the thread
};

// What to do when the requested path is a file (and not a shortcut to a folder).
enum class NavFileMode { Open, Select };

struct NavRoute;  // ExplorerWindow.cpp

// A folder of the start, checked and listed while the window is being made (StartAheadNavs).
struct AheadNav {
    std::wstring path;
    NavFileMode mode = NavFileMode::Open;
    std::shared_ptr<NavRoute> route;
};

struct Pane {
    HWND list = nullptr;
    HWND drives = nullptr;  // drive dropdown
    TabStrip tabs;
    PhotoView photos;  // over the list in the Photos view
    std::vector<std::unique_ptr<Tab>> tabList;
    int active = 0;
    IDropTarget* dropTarget = nullptr;
    int dropHighlight = -1;
    std::vector<int> columns;             // kCol… shown, in list index order
    std::unordered_map<int, int> widths;  // width of the columns that are hidden again
    int appliedView = -1;
    RECT rcTabs{};
    RECT rcList{};
    // Thumbnails (icon views): per-pane image list, system icons copied
    // at the right size + thumbnails generated in the background.
    HIMAGELIST thumbList = nullptr;
    int thumbSize = 0;
    std::uint32_t thumbEpoch = 0;
    std::unordered_map<int, int> iconMap;            // system icon index -> local index
    std::unordered_map<std::wstring, int> thumbMap;  // file key -> local index, -1 none, -2 pending
    Tab& Cur() { return *tabList[static_cast<size_t>(active)]; }
};

// What was right-clicked: the menu answers later, and the command acts on these items,
// whatever the selection has become.
struct MenuTarget {
    bool tree = false;
    int pane = 0;
    std::uint64_t tabId = 0;
    std::wstring folder;
    std::vector<std::wstring> paths;  // empty: the folder itself
    std::vector<std::wstring> dirs;   // the folders among them
    std::vector<ContextMenuExtra> extras;
    POINT pt{};
    bool extended = false;
    bool patient = false;             // the user asked to wait for a slow menu
};

inline constexpr UINT_PTR kTimerAutoRefresh = 3;
inline constexpr UINT_PTR kTimerMenu = 9;
inline constexpr int kTreeDropPane = 2;  // "pane" number of the tree's drop target

inline constexpr wchar_t kRegKey[] = L"Software\\NativeExplorer";

// Lists of strings in the registry (tabs, favorites).
std::vector<std::wstring> RegReadMulti(HKEY key, const wchar_t* name, size_t maxCount);
std::wstring MediaKey(const FileItem& item);  // of a file or folder in the caches
UINT ViewCommand(const FolderLook& look);  // its menu command
void RegWriteMulti(HKEY key, const wchar_t* name, const std::vector<std::wstring>& values);

// Weekly check of the 7-Zip and WinRAR versions: user's choice (0 = not asked yet)...
inline constexpr DWORD kCheckOn = 1;
inline constexpr DWORD kCheckOff = 2;
// ...and wParam of WM_ARCHIVER_CHECK.
inline constexpr WPARAM kArchiveUsed = 0;
inline constexpr WPARAM kCheckAutomatic = 1;  // result, lParam: PackResult
inline constexpr WPARAM kCheckManual = 2;     // same, the user asked for it

DWORD ArchiverCheckChoice();

class ExplorerWindow : public IFileDropHost, private PhotoOwner {
public:
    static bool RegisterClassOnce(HINSTANCE instance);
    bool Create(HINSTANCE instance, int show, const std::wstring& startPath);
    HWND Hwnd() const { return hwnd_; }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // IFileDropHost
    HWND Window() const override { return hwnd_; }
    std::wstring DropDirectory(int pane, POINT screenPt) override;
    std::wstring TreeDropDirectory(POINT screenPt);
    void DropLeave(int pane) override;
    void DropCompleted(int pane) override;

private:
    enum class Splitter { None, Tree, Panes, Preview };

    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ListSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref);
    static LRESULT CALLBACK EditSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref);
    void OnCommand(int id, int code, HWND ctrl);
    LRESULT OnNotify(NMHDR* hdr);
    LRESULT OnListNotify(int paneIndex, NMHDR* hdr);
    LRESULT OnTreeNotify(NMHDR* hdr);
    LRESULT OnButtonCustomDraw(NMCUSTOMDRAW* cd);

    // Context menus (ExplorerMenu.cpp)
    void OnContextMenu(HWND from, POINT screenPt);
    void OnTreeContextMenu(POINT screenPt);
    void AskForMenu();                  // shows the Windows menu for menu_
    void OnMenuHost(LPARAM lParam);
    void ShowSimpleMenu(S reason);      // our own menu for menu_. S::Count: nothing to explain
    void RunMenuChoice(const ContextMenuResult& choice);
    bool MenuSelectionUnchanged();
    void ShowPropertiesOf(const std::vector<std::wstring>& paths);

    void OnTimer(UINT_PTR id);
    void OnPaint();

    // Construction / layout / theme
    void CreateChildren();
    void CreatePane(int index);
    void Layout();
    void ApplyFonts();
    void ReapplyFonts();              // fonts, views and layout (DPI or text size changed)
    void UpdateIcons();
    std::wstring MenuBarText(UINT command) const;
    void SetTextSize(int percent);    // one of kTextSizes
    int TextScale(int v) const { return MulDiv(Scale(v), textSize_, 100); }
    int TextWidth(const wchar_t* text) const;
    void ApplyTheme();
    void UpdateMenuChecks();
    // GUI language: loads the matching menu and refreshes every visible text.
    void ApplyLanguage();
    std::vector<std::pair<HWND, S>> ToolTips() const;
    void UpdateSearchCue();
    std::wstring UndoText(const UndoRecord& record) const;
    int Scale(int v) const { return DpiScale(hwnd_, v); }
    Splitter SplitterAt(POINT pt) const;

    // Settings
    void LoadSettings();
    void SaveSettings();

    // Panes and tabs
    Pane& ActivePane() { return panes_[activePane_]; }
    Tab& ActiveTab() { return ActivePane().Cur(); }
    int OtherPaneIndex() const { return activePane_ == 0 ? 1 : 0; }
    void SetActivePane(int index, bool focusList);
    Tab* NewTab(int paneIndex, const std::wstring& path, bool activate);
    void CloseTab(int paneIndex, int tabIndex);
    void ReopenTab();
    void SelectTab(int paneIndex, int tabIndex);
    void ShowTab(int paneIndex);
    void UpdateTabStrip(int paneIndex);
    std::wstring TabTitle(const Tab& tab) const;
    bool FindTab(std::uint64_t id, int* paneIndex, Tab** tab);
    bool IsDisplayed(int paneIndex, const Tab& tab) const;
    void SetDualPane(bool dual);
    void SetPreviewVisible(bool visible);

    // Navigation
    void Navigate(int paneIndex, const std::wstring& path, bool addHistory, const std::wstring& selectPath = {});
    void NavigateTab(Tab& tab, const std::wstring& path, bool addHistory, const std::wstring& selectPath = {},
                     NavFileMode fileMode = NavFileMode::Open);
    void StartNavJob(Tab& tab, std::vector<std::wstring> candidates, bool history, bool addHistory,
                     const std::wstring& selectPath, NavFileMode fileMode, const std::wstring& gone = {});
    std::vector<std::wstring> StartupPaths(int paneIndex, int* active) const;
    void StartAheadNavs();
    std::shared_ptr<NavRoute> TakeAheadNav(const std::wstring& path, NavFileMode mode);
    void DropAheadNavs();
    void LeaveMissingFolder(Tab& tab);
    void OnNavResolved(LPARAM lParam);
    void CommitNavigation(int paneIndex, Tab& tab, const std::wstring& full, const std::wstring& archive, bool addHistory,
                          const std::wstring& selectPath, std::uint64_t listingGen = 0);
    void NavigationFailed(int paneIndex, Tab& tab, const std::wstring& path, DWORD error);
    void GoBack();
    void GoForward();
    void GoUp();
    void Refresh(int paneIndex, Tab& tab);
    void RefreshAll();
    void BeginEnum(int paneIndex, Tab& tab, const std::wstring& password = {});
    void AwaitListing(int paneIndex, Tab& tab, std::uint64_t gen);
    void OnEnumDone(LPARAM lParam);
    void UpdateChrome();
    void UpdateAddress();
    void ShowAddressBox(bool show);  // text box instead of the buttons
    void OnAddressNotify(const NMBREADCRUMB& nm);
    void OnAddressFolders(std::uint64_t id, const std::vector<std::pair<std::wstring, std::wstring>>& dirs);
    int PickPath(const std::vector<PathPart>& choices, const RECT& below, const std::wstring& current, const wchar_t* last);
    bool ReadSubfolders(const std::wstring& path, UINT message, std::uint64_t id);
    void AddRecentFolder(const std::wstring& path);
    void LoadRecentFolders();
    void SaveRecentFolders() const;
    void UpdateNavButtons();
    void UpdateWatches();
    bool ConcernsTabs(LONG event, const std::wstring& path) const;

    // List
    void InitList(HWND list);
    void ApplyView(int paneIndex);
    void EnsureColumns(int paneIndex);
    bool ShowsColumn(const Tab& tab, int column) const;
    void ShowColumnMenu(POINT screenPt);
    void SetColumnShow(int id);
    void ToggleColumn(int id);
    void StartMediaInfo(int paneIndex, Tab& tab);
    void OnMediaInfo(LPARAM lParam);
    void UpdateSortHeader(int paneIndex);
    void ApplyFilterAndSort(int paneIndex, Tab& tab, const SelState* restore);
    void ComputeCounts(Tab& tab);
    SelState CaptureSelection(int paneIndex);
    void RestoreSelection(int paneIndex, const SelState& state);
    void ReloadListView(int paneIndex, const SelState* restore);
    std::vector<int> SelectedIndices(int paneIndex) const;
    std::vector<std::wstring> SelectedPaths(int paneIndex) const;
    int FindItem(int paneIndex, int start, const std::wstring& prefix, bool partial) const;
    void SetDropHighlight(int paneIndex, int index);
    void UpdateStatus();
    void UpdatePreview();
    void ToggleQuickView();
    void UpdateQuickView();

    // Photos view (PhotoOwner)
    PhotoItem PhotoAt(int pane, int index) override;
    std::wstring PhotoPath(int pane, int index) override;
    std::wstring PhotoArchive(int pane) override;
    int PhotoIcon(int pane, int index) override;
    void PhotoClicked(int pane) override { SetActivePane(pane, false); }
    void PhotoOpen(int pane) override;
    void PhotoOpenTab(int pane, int index) override;
    void PhotoDrag(int pane) override { BeginDrag(pane, false); }
    void PhotoZoom(int pane, int delta) override { CycleView(pane, delta > 0 ? -1 : 1); }
    void PhotoHover(int pane, int index) override;
    void PhotoRenamed(int pane, int index, const std::wstring& name) override;
    void UpdatePhotos(int paneIndex);  // shows or hides the view, and gives it the items of the list
    void RedrawList(int paneIndex);
    int HitItem(int paneIndex, POINT client) const;  // client area of the list
    void EditItemName(int paneIndex, int index);
    bool RenameInPlace(int paneIndex, int index, const std::wstring& text);
    void CycleView(int paneIndex, int delta);
    void SetView(ViewMode mode, int size = 0);
    void LookChanged(const Tab& tab);   // the user changed the look of this tab: remembers it
    void UseFolderLook(Tab& tab) const;
    void ApplyLook(int paneIndex);      // after a change of the look of the displayed tab
    void SetRememberViews(bool remember);
    void UseViewForAll();
    void ForgetViews();
    void SetTreeVisible(bool visible);

    // Thumbnails
    bool UsesThumbnails(int paneIndex) const;
    void EnsureThumbList(int paneIndex, int size, int listKind);
    void ResetThumbs(int paneIndex);
    void CancelPendingThumbs(int paneIndex);
    bool OnFixedDrive(const std::wstring& path) const;
    int ImageFor(int paneIndex, const FileItem& item);
    int IconFor(int paneIndex, int systemIndex);
    int SystemIcon(const FileItem& item);  // its own icon once it is loaded, the one of its type before
    void OnIconDone(LPARAM lParam);
    void RequestTreeIcon(HTREEITEM item, const std::wstring& path);
    void RedrawImagesSoon();
    void OnThumbDone(LPARAM lParam);

    // Search
    void OnSearchTextChanged();
    void StartSearch(int paneIndex, Tab& tab, const std::wstring& query);
    void CancelSearch(Tab& tab);
    void ExitSearch(int paneIndex, Tab& tab);
    void OnSearchChunk(LPARAM lParam);
    void OnSearchDone(LPARAM lParam);
    void SetRecursive(bool on);
    void SetRegex(bool on);
    void SetSearchBoxText(const std::wstring& text);

    // Tree
    void InitTree();
    HTREEITEM AddTreeItem(HTREEITEM parent, const std::wstring& title, const std::wstring& path, bool hasChildren,
                          int kind, int icon, HTREEITEM insertAfter = TVI_LAST);
    void PopulateTreeChildren(HTREEITEM item);
    void OnTreeChildren(LPARAM lParam);
    void MergeTreeChildren(HTREEITEM item, const std::vector<std::pair<std::wstring, std::wstring>>& dirs);
    void RefreshTreeNode(HTREEITEM item);
    void NoteTreeChange(LONG event, const std::wstring& path);
    void RefreshTreeFolders();
    bool TreeShows(const std::wstring& path) const;
    std::vector<std::wstring> TreeWatchDirs() const;
    void SyncTreeToPath(const std::wstring& path);
    HTREEITEM FindChildByPath(HTREEITEM parent, const std::wstring& path);
    std::wstring TreeItemPath(HTREEITEM item) const;

    // Pinned favorites (ExplorerFavorites.cpp)
    void ReloadFavorites();
    bool IsFavorite(const std::wstring& path);
    void AddFavorite(const std::wstring& path);
    bool ShowFavoriteMenu(HTREEITEM item, POINT screenPt);

    // Actions
    bool ListHasFocus() const;
    void OpenSelection();
    void RenameSelection();
    void DeleteSelection(bool permanent);
    void CopySelection(bool cut);
    void Paste();
    void NewFolder();
    void TransferToOtherPane(bool move);
    void PasteInto(const std::wstring& dir);
    void StartDelete(const std::vector<std::wstring>& paths, bool permanent);
    bool StartFileOp(FileOpRequest request);
    void OnFileOpDone(LPARAM lParam);
    void UpdateOpsState();
    void PushUndo(UndoRecord record);
    void UndoLast();

    // Commands on both panes (ExplorerPanes.cpp)
    bool TwoFolders();  // tells the user why not
    void SwapPanes();
    void SameFolderInOtherPane();
    void ComparePanes();
    void SyncPanes();

    // Other programs and secondary windows (ExplorerTools.cpp)
    std::vector<std::wstring> SelectedFiles(int paneIndex) const;
    std::vector<ContextMenuExtra> ToolExtras(int paneIndex) const;
    void RunToolCommand(int paneIndex, UINT command);
    void EditFiles(const std::vector<std::wstring>& files, bool preferPlus);
    void HashFiles(std::vector<std::wstring> files);

    // Archives (ExplorerTools.cpp)
    bool BlockedInArchive(const Tab& tab);  // tells the user that the command does not work there
    ContextMenuExtra ArchiveMenu(int paneIndex) const;
    void ShowInsideArchiveMenu(int paneIndex, POINT screenPt);
    void ExtractSelected(int paneIndex, ArcTool tool, bool ownFolder, const std::wstring& destDir);
    void ExtractFromView(int paneIndex, const std::wstring& destDir);
    void CompressSelected(int paneIndex, ArcTool tool, const wchar_t* extension, bool dialog);
    void OpenFromArchive(const Tab& tab, const std::wstring& path);
    bool StartArchive(ArcJobRequest request);
    void OnArchiveDone(LPARAM lParam);
    void OnArchiveUsed();                          // asks for permission, or starts the weekly check if it is due
    void ToggleArchiverCheck();
    void StartArchiverCheck(bool manual);
    void OnArchiverCheck(bool manual, LPARAM result);
    std::wstring PickFolder(const std::wstring& start);
    int RunningOps() const { return fileOps_.Running() + archiveJobs_; }

    // Drives
    void RefreshDrives();
    void OnDrivesDone(LPARAM lParam);
    void RebuildDriveCombos();
    void UpdateDriveCombo(int paneIndex);
    void NavigateToDrive(int paneIndex, int comboIndex);
    void OpenDriveList(int paneIndex);
    void UpdateTreeDrives();
    bool OnDriveMeasureItem(MEASUREITEMSTRUCT* mis);
    bool OnDriveDrawItem(const DRAWITEMSTRUCT* dis);
    void FlashStatus(const std::wstring& text);

    // Folder sizes
    void StartDirSizes(int paneIndex, Tab& tab, const std::vector<std::wstring>& dirs);
    void CancelDirSizes(Tab& tab);
    void OnDirSizeDone(LPARAM lParam);
    void ApplyDirSizes(Tab& tab);

    // Help
    void ShowHelp(int id);
    void BeginDrag(int paneIndex, bool rightButton);

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HWND btnBack_ = nullptr;
    HWND btnFwd_ = nullptr;
    HWND btnUp_ = nullptr;
    HWND btnRefresh_ = nullptr;
    HWND address_ = nullptr;
    Breadcrumb crumbs_;
    QuickView quickView_;
    ULONGLONG lastTyped_ = 0;     // last letter typed in a list to find a name
    bool swallowSpace_ = false;
    std::wstring photoHover_;     // name of the picture under the mouse
    std::wstring crumbPath_;      // subfolders asked for, see BCN_LIST
    RECT crumbRect_{};
    ULONGLONG crumbAsked_ = 0;
    std::uint64_t crumbTab_ = 0;
    std::uint64_t crumbId_ = 0;
    std::vector<std::wstring> recentFolders_;
    HWND search_ = nullptr;
    HWND chkRecursive_ = nullptr;
    HWND chkRegex_ = nullptr;
    HWND btnView_ = nullptr;
    HWND btnDual_ = nullptr;
    HWND btnPreview_ = nullptr;
    HWND btnTree_ = nullptr;
    HWND btnText_ = nullptr;
    HICON bigIcon_ = nullptr;  // see UpdateIcons
    HICON smallIcon_ = nullptr;
    ThumbnailLoader thumbs_;
    MenuHost menuHost_;
    MenuTarget menu_;
    IconLoader icons_;
    std::unordered_map<std::wstring, int> fileIcons_;  // file key -> system icon index, -1 none, -2 pending
    std::vector<std::wstring> pinned_;                 // favorites added by the user, as shown in the tree
    std::deque<ClosedTab> closedTabs_;
    bool thumbRedrawPending_ = false;
    bool treeVisible_ = true;
    HWND tree_ = nullptr;
    IDropTarget* treeDropTarget_ = nullptr;
    HTREEITEM treeDropItem_ = nullptr;      // folder under the pointer during a drag
    ULONGLONG treeDropSince_ = 0;           // since when: opened after a moment
    ULONGLONG treeDropScrolled_ = 0;        // last automatic scroll
    HWND tooltip_ = nullptr;
    PreviewHost preview_;
    Pane panes_[2];
    int activePane_ = 0;

    HFONT font_ = nullptr;
    int textSize_ = 100;  // percentage of the Windows text size
    int textH_ = 0;       // line height of font_
    HFONT iconFont_ = nullptr;
    bool iconFontOk_ = false;
    HIMAGELIST smallImages_ = nullptr;

    // Settings
    ThemeMode themeMode_ = ThemeMode::System;
    LangSetting langSetting_ = LangSetting::Auto;
    bool dark_ = false;
    const Palette* pal_ = nullptr;
    bool dual_ = false;
    bool previewVisible_ = false;
    bool showHidden_ = false;
    bool recursive_ = false;
    bool regex_ = false;
    FolderLook defaultLook_;         // of the folders that have none of their own
    FolderViews folderViews_;
    bool rememberViews_ = true;
    int treeWidth_ = 240;     // in logical pixels (96 dpi)
    int previewWidth_ = 320;  // same
    int paneRatio_ = 500;     // left pane share, in thousandths
    std::vector<std::wstring> savedTabs_[2];
    int savedActive_[2] = {0, 0};
    std::wstring startPath_;
    std::vector<AheadNav> ahead_;  // see StartAheadNavs
    bool addressCompletes_ = false;  // SHAutoComplete set up on the address box (ShowAddressBox)

    // State
    std::uint64_t nextTabId_ = 1;
    std::uint64_t nextGen_ = 1;
    bool suppressSearchChange_ = false;
    bool autoRefreshPending_ = false;
    bool ignoreTreeSel_ = false;
    Splitter dragSplitter_ = Splitter::None;
    RECT rcToolbar_{};
    RECT rcTree_{};
    RECT rcPreview_{};
    RECT rcStatus_{};
    RECT rcSplitTree_{};
    RECT rcSplitPanes_{};
    RECT rcSplitPreview_{};
    std::wstring statusText_;
    std::wstring statusRight_;
    int dragSourcePane_ = -1;
    std::wstring dragSourceDir_;
    std::vector<std::wstring> dragPaths_;
    ULONG notifyId_ = 0;
    std::vector<std::wstring> watched_;    // folders of the tabs
    std::vector<std::wstring> ancestors_;  // their parents: only to know when one of them disappears
    std::vector<std::wstring> treeWatched_;      // expanded folders of the tree (local drives)
    std::vector<std::wstring> treeRefreshDirs_;  // tree folders whose subfolders changed (kTimerTreeRefresh)
    HTREEITEM pendingTreeNav_ = nullptr;
    HWND lastFocus_ = nullptr;  // control to refocus when the window is reactivated
    bool closePrompt_ = false;  // "close when the operations finish?" prompt is open
    std::uint64_t nextNavGen_ = 1;
    std::uint64_t nextTreeNodeId_ = 1;
    std::unordered_map<std::uint64_t, HTREEITEM> treeItems_;  // node id -> item (asynchronous answers)
    std::unordered_map<std::wstring, std::uint64_t> treeIcons_;  // icon request key -> tree node id
    std::wstring treeSyncTarget_;  // folder to select in the tree as soon as its parents are loaded

    // Background file operations
    FileOpManager fileOps_;
    int archiveJobs_ = 0;
    bool archiversChecked_ = false;  // question asked or check considered in this session
    bool passwordPrompt_ = false;  // a password prompt for a list is open
    bool closeWhenIdle_ = false;
    std::deque<UndoRecord> undo_;

    // Drives
    std::vector<DriveInfo> drives_;
    std::uint64_t drivesGen_ = 0;
    bool drivesDirty_ = false;  // list received while a dropdown was open
    int pendingDrivePane_ = -1;
    std::wstring flash_;        // temporary status bar message
};
