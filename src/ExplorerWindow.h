#pragma once

#include "Common.h"
#include "DragDrop.h"
#include "FileOps.h"
#include "Preview.h"
#include "ShellOps.h"
#include "TabStrip.h"
#include "Theme.h"
#include "Thumbnails.h"

#include <deque>
#include <unordered_map>

enum class ViewMode { Large = 0, Medium = 1, Small = 2, List = 3, Details = 4 };

// Sélection mémorisée (par chemin) pour la restaurer après actualisation / changement d'onglet.
struct SelState {
    std::vector<std::wstring> selected;
    std::wstring focused;
    int top = -1;
    bool editFocused = false;  // lancer le renommage de l'élément ciblé (nouveau dossier)
};

struct Tab {
    std::uint64_t id = 0;
    std::wstring path;
    std::vector<std::wstring> history;
    size_t historyIndex = 0;
    std::vector<FileItem> allItems;
    std::vector<FileItem> viewItems;
    std::wstring filter;
    int sortCol = 0;
    bool sortAsc = true;
    ViewMode view = ViewMode::Details;

    std::uint64_t gen = 0;  // génération de la requête en cours : les résultats périmés sont ignorés
    bool loading = false;
    bool stale = false;     // le dossier a changé alors que l'onglet n'était pas affiché
    DWORD error = 0;

    bool searchMode = false;
    bool searching = false;
    bool searchRegex = false;
    std::wstring searchQuery;
    std::wstring filterError;  // expression régulière invalide
    std::shared_ptr<std::atomic<bool>> cancel;
    std::uint64_t searchFound = 0;
    std::uint64_t searchDirs = 0;
    bool searchTruncated = false;

    int dirCount = 0;
    int fileCount = 0;
    std::uint64_t totalBytes = 0;

    // Espace libre du volume (calculé pendant l'énumération, en arrière-plan).
    bool hasSpace = false;
    std::uint64_t freeBytes = 0;
    std::uint64_t diskBytes = 0;

    // Tailles de dossiers calculées à la demande (clé : chemin en minuscules).
    struct DirSize {
        std::uint64_t bytes = 0;
        int state = 0;  // voir FileItem::dirSizeState
    };
    std::unordered_map<std::wstring, DirSize> dirSizes;
    std::uint64_t sizeGen = 0;
    std::shared_ptr<std::atomic<bool>> sizeCancel;

    SelState saved;
    bool hasSaved = false;

    // Navigation en cours de vérification (thread de résolution) : rien n'est modifié avant
    // la réponse, les réponses périmées (navGen différent) sont ignorées.
    std::uint64_t navGen = 0;
    bool navPending = false;
    std::wstring navTarget;        // chemin demandé (affiché pendant la vérification)
    bool navHistory = false;       // la requête en cours est un Précédent / Suivant
    size_t navHistoryFirst = 0;    // premier index d'historique essayé par cette requête
    bool navBack = false;
    bool navAddHistory = false;
    std::wstring navSelect;
    std::vector<size_t> navHistoryIndices;  // index d'historique de chaque candidat envoyé au thread
};

// Que faire si le chemin demandé est un fichier (et non un raccourci vers un dossier).
enum class NavFileMode { Open, Select };

struct Pane {
    HWND list = nullptr;
    HWND drives = nullptr;  // liste déroulante des lecteurs
    TabStrip tabs;
    std::vector<std::unique_ptr<Tab>> tabList;
    int active = 0;
    IDropTarget* dropTarget = nullptr;
    int dropHighlight = -1;
    bool searchColumns = false;
    int appliedView = -1;
    RECT rcTabs{};
    RECT rcList{};
    // Vignettes (modes icônes) : liste d'images propre au volet, icônes système recopiées
    // à la bonne taille + vignettes générées en arrière-plan.
    HIMAGELIST thumbList = nullptr;
    int thumbSize = 0;
    std::uint32_t thumbEpoch = 0;
    std::unordered_map<int, int> iconMap;            // index icône système -> index local
    std::unordered_map<std::wstring, int> thumbMap;  // clé fichier -> index local, -1 aucune, -2 en cours
    Tab& Cur() { return *tabList[static_cast<size_t>(active)]; }
};

class ExplorerWindow : public IFileDropHost {
public:
    static bool RegisterClassOnce(HINSTANCE instance);
    bool Create(HINSTANCE instance, int show, const std::wstring& startPath);
    HWND Hwnd() const { return hwnd_; }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // IFileDropHost
    HWND Window() const override { return hwnd_; }
    std::wstring DropDirectory(int pane, POINT screenPt) override;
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
    void OnContextMenu(HWND from, POINT screenPt);
    bool ShowMultiFolderMenu(int paneIndex, const std::vector<std::wstring>& paths, POINT screenPt);
    void OnTimer(UINT_PTR id);
    void OnPaint();

    // Construction / mise en page / thème
    void CreateChildren();
    void CreatePane(int index);
    void Layout();
    void ApplyFonts();
    void ApplyTheme();
    void UpdateMenuChecks();
    int Scale(int v) const { return DpiScale(hwnd_, v); }
    Splitter SplitterAt(POINT pt) const;

    // Réglages
    void LoadSettings();
    void SaveSettings();

    // Volets et onglets
    Pane& ActivePane() { return panes_[activePane_]; }
    Tab& ActiveTab() { return ActivePane().Cur(); }
    int OtherPaneIndex() const { return activePane_ == 0 ? 1 : 0; }
    void SetActivePane(int index, bool focusList);
    Tab* NewTab(int paneIndex, const std::wstring& path, bool activate);
    void CloseTab(int paneIndex, int tabIndex);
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
                     const std::wstring& selectPath, NavFileMode fileMode);
    void OnNavResolved(LPARAM lParam);
    void CommitNavigation(int paneIndex, Tab& tab, const std::wstring& full, bool addHistory,
                          const std::wstring& selectPath);
    void NavigationFailed(int paneIndex, Tab& tab, const std::wstring& path, DWORD error);
    void GoBack();
    void GoForward();
    void GoUp();
    void Refresh(int paneIndex, Tab& tab);
    void RefreshAll();
    void BeginEnum(int paneIndex, Tab& tab);
    void OnEnumDone(LPARAM lParam);
    void UpdateChrome();
    void UpdateAddress();
    void UpdateNavButtons();
    void UpdateWatches();

    // Liste
    void InitList(HWND list);
    void ApplyView(int paneIndex);
    void EnsureColumns(int paneIndex);
    void UpdateSortHeader(int paneIndex);
    void ApplyFilterAndSort(int paneIndex, Tab& tab, const SelState* restore);
    void SortItems(Tab& tab);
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
    void CycleView(int paneIndex, int delta);
    void SetView(ViewMode mode);
    void SetTreeVisible(bool visible);

    // Vignettes
    bool UsesThumbnails(int paneIndex) const;
    void EnsureThumbList(int paneIndex, int size);
    void ResetThumbs(int paneIndex);
    void CancelPendingThumbs(int paneIndex);
    int ImageFor(int paneIndex, const FileItem& item);
    int IconFor(int paneIndex, int systemIndex);
    void OnThumbDone(LPARAM lParam);

    // Recherche
    void OnSearchTextChanged();
    void StartSearch(int paneIndex, Tab& tab, const std::wstring& query);
    void CancelSearch(Tab& tab);
    void ExitSearch(int paneIndex, Tab& tab);
    void OnSearchChunk(LPARAM lParam);
    void OnSearchDone(LPARAM lParam);
    void SetRecursive(bool on);
    void SetRegex(bool on);
    void SetSearchBoxText(const std::wstring& text);

    // Arborescence
    void InitTree();
    HTREEITEM AddTreeItem(HTREEITEM parent, const std::wstring& title, const std::wstring& path, bool hasChildren,
                          int kind, int icon, HTREEITEM insertAfter = TVI_LAST);
    void PopulateTreeChildren(HTREEITEM item);
    void OnTreeChildren(LPARAM lParam);
    void SyncTreeToPath(const std::wstring& path);
    HTREEITEM FindChildByPath(HTREEITEM parent, const std::wstring& path);
    std::wstring TreeItemPath(HTREEITEM item) const;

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

    // Lecteurs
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

    // Tailles de dossiers
    void StartDirSizes(int paneIndex, Tab& tab, const std::vector<std::wstring>& dirs);
    void CancelDirSizes(Tab& tab);
    void OnDirSizeDone(LPARAM lParam);
    void ApplyDirSizes(Tab& tab);

    // Aide
    void ShowHelp(int id);
    void BeginDrag(int paneIndex, bool rightButton);

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HWND btnBack_ = nullptr;
    HWND btnFwd_ = nullptr;
    HWND btnUp_ = nullptr;
    HWND btnRefresh_ = nullptr;
    HWND address_ = nullptr;
    HWND search_ = nullptr;
    HWND chkRecursive_ = nullptr;
    HWND chkRegex_ = nullptr;
    HWND btnView_ = nullptr;
    HWND btnDual_ = nullptr;
    HWND btnPreview_ = nullptr;
    HWND btnTree_ = nullptr;
    ThumbnailLoader thumbs_;
    bool thumbRedrawPending_ = false;
    bool treeVisible_ = true;
    HWND tree_ = nullptr;
    HWND tooltip_ = nullptr;
    PreviewHost preview_;
    Pane panes_[2];
    int activePane_ = 0;

    HFONT font_ = nullptr;
    HFONT iconFont_ = nullptr;
    bool iconFontOk_ = false;
    HIMAGELIST smallImages_ = nullptr;

    // Réglages
    ThemeMode themeMode_ = ThemeMode::System;
    bool dark_ = false;
    const Palette* pal_ = nullptr;
    bool dual_ = false;
    bool previewVisible_ = false;
    bool showHidden_ = false;
    bool recursive_ = false;
    bool regex_ = false;
    ViewMode defaultView_ = ViewMode::Details;
    int treeWidth_ = 240;     // en pixels logiques (96 dpi)
    int previewWidth_ = 320;  // idem
    int paneRatio_ = 500;     // part du volet gauche, en millièmes
    std::vector<std::wstring> savedTabs_[2];
    int savedActive_[2] = {0, 0};
    std::wstring startPath_;

    // État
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
    std::vector<std::wstring> watched_;
    HTREEITEM pendingTreeNav_ = nullptr;
    HWND lastFocus_ = nullptr;
    bool closePrompt_ = false;  // question « fermer à la fin des opérations ? » affichée  // contrôle à remettre au premier plan quand la fenêtre est réactivée
    std::uint64_t nextNavGen_ = 1;
    std::uint64_t nextTreeNodeId_ = 1;
    std::unordered_map<std::uint64_t, HTREEITEM> treeItems_;  // id de nœud -> élément (réponses asynchrones)
    std::wstring treeSyncTarget_;  // dossier à sélectionner dans l'arbre dès que ses parents sont chargés

    // Opérations de fichiers en arrière-plan
    FileOpManager fileOps_;
    bool closeWhenIdle_ = false;
    std::deque<UndoRecord> undo_;

    // Lecteurs
    std::vector<DriveInfo> drives_;
    std::uint64_t drivesGen_ = 0;
    bool drivesDirty_ = false;  // liste reçue pendant qu'une liste déroulante était ouverte
    int pendingDrivePane_ = -1;
    std::wstring flash_;        // message temporaire de la barre d'état
};
