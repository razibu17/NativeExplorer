// ExplorerWindow commands that involve other programs or secondary windows: edit, hashes, archives.
#include "ExplorerWindow.h"

#include "Hash.h"
#include "Tools.h"
#include "UpdateCheck.h"

#include <process.h>

namespace {

// Context menu commands (see kFirstToolCommand / kLastToolCommand).
constexpr UINT kToolEditPlus = 0x8201;
constexpr UINT kToolEditNotepad = 0x8202;
constexpr UINT kToolHash = 0x8203;
// Archives: the same commands for each tool, kArcFirst + tool * kArcStride + command.
constexpr UINT kArcFirst = 0x8210;
constexpr UINT kArcStride = 0x10;
enum ArcCommand : UINT { kHere, kOwnFolder, kOtherPane, kChoose, kZip, kSecond /* .7z or .rar */, kDialog };
constexpr UINT ArcId(ArcTool tool, ArcCommand command) {
    return kArcFirst + static_cast<UINT>(tool) * kArcStride + command;
}
// Inside an archive.
constexpr UINT kInsideOpen = 0x8250;
constexpr UINT kInsideExtract = 0x8251;
constexpr UINT kInsidePane = 0x8252;
constexpr UINT kInsideChoose = 0x8253;
constexpr UINT kInsideCopyPath = 0x8254;

std::wstring MenuText(std::wstring s) {
    if (s.size() > 44) {
        s = s.substr(0, 30) + L"…" + s.substr(s.size() - 13);
    }
    for (size_t i = 0; (i = s.find(L'&', i)) != std::wstring::npos; i += 2) {
        s.insert(i, 1, L'&');
    }
    return s;
}

bool SameFolder(const std::vector<std::wstring>& paths) {
    return std::all_of(paths.begin(), paths.end(),
                       [&](const std::wstring& p) { return EqualsPath(ParentPath(p), ParentPath(paths[0])); });
}

// Neither 7-Zip nor WinRAR takes part in the job.
bool WithoutPrograms(const ArcJobRequest& r) {
    return r.tool == ArcTool::BuiltIn && (r.kind == ArcJobKind::Extract || r.kind == ArcJobKind::Open) &&
           std::none_of(r.archives.begin(), r.archives.end(), NeedsSevenZip);
}

// Name of a new archive: the only item, or the folder that holds the items.
std::wstring NewArchiveName(const std::vector<std::wstring>& paths, bool onlyIsDir, const std::wstring& folder) {
    std::wstring name = paths.size() != 1 ? FileNameOf(folder) : onlyIsDir ? FileNameOf(paths[0]) : ArchiveStem(FileNameOf(paths[0]));
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) {
        name.pop_back();
    }
    return IsValidFileName(name) ? name : std::wstring(T(S::ArcDefaultName));  // "C:\\" has no usable name
}

}  // namespace

// Files (not folders) of the active pane's selection.
std::vector<std::wstring> ExplorerWindow::SelectedFiles(int paneIndex) const {
    std::vector<std::wstring> files;
    const Tab& t = *panes_[paneIndex].tabList[static_cast<size_t>(panes_[paneIndex].active)];
    for (int i : SelectedIndices(paneIndex)) {
        const FileItem& it = t.viewItems[static_cast<size_t>(i)];
        if (!it.isDir) {
            files.push_back(it.path);
        }
    }
    return files;
}

std::vector<ContextMenuExtra> ExplorerWindow::ToolExtras(int paneIndex) const {
    std::vector<ContextMenuExtra> extras;
    const ExternalTools tools = DetectTools();
    ContextMenuExtra archive = ArchiveMenu(paneIndex);
    if (!archive.children.empty()) {
        extras.push_back(std::move(archive));
    }
    if (!SelectedFiles(paneIndex).empty()) {
        if (!tools.notepadPlus.empty()) {
            extras.push_back({kToolEditPlus, T(S::MenuEditPlus)});
        }
        if (!tools.notepad.empty()) {
            extras.push_back({kToolEditNotepad, T(S::MenuEditNotepad)});
        }
        extras.push_back({kToolHash, T(S::MenuHash)});
    }
    return extras;
}

void ExplorerWindow::RunToolCommand(int paneIndex, UINT command) {
    const Tab& t = panes_[paneIndex].Cur();
    const bool inside = command >= kInsideOpen;
    if (command >= kArcFirst && inside == t.archive.empty()) {
        return;  // not a command of this kind of location
    }
    if (inside) {
        const std::wstring other = dual_ ? panes_[OtherPaneIndex()].Cur().path : std::wstring();
        switch (command) {
        case kInsideOpen:
            OpenSelection();
            break;
        case kInsideExtract:
            ExtractFromView(paneIndex, ParentPath(t.archive));
            break;
        case kInsidePane:
            if (!other.empty() && !BlockedInArchive(panes_[OtherPaneIndex()].Cur())) {
                ExtractFromView(paneIndex, other);
            }
            break;
        case kInsideChoose:
            if (const std::wstring dir = PickFolder(ParentPath(t.archive)); !dir.empty()) {
                ExtractFromView(paneIndex, dir);
            }
            break;
        case kInsideCopyPath:
            OnCommand(IDM_COPY_PATH, 0, nullptr);
            break;
        default:
            break;
        }
        return;
    }
    if (command >= kArcFirst) {
        const auto tool = static_cast<ArcTool>((command - kArcFirst) / kArcStride);
        switch ((command - kArcFirst) % kArcStride) {
        case kHere:
            ExtractSelected(paneIndex, tool, false, {});
            break;
        case kOwnFolder:
            ExtractSelected(paneIndex, tool, true, {});
            break;
        case kOtherPane:
            if (dual_ && !BlockedInArchive(panes_[OtherPaneIndex()].Cur())) {
                ExtractSelected(paneIndex, tool, false, panes_[OtherPaneIndex()].Cur().path);
            }
            break;
        case kChoose:
            if (const std::wstring dir = PickFolder(t.path); !dir.empty()) {
                ExtractSelected(paneIndex, tool, false, dir);
            }
            break;
        case kZip:
            CompressSelected(paneIndex, tool, L".zip", false);
            break;
        case kSecond:
            CompressSelected(paneIndex, tool, tool == ArcTool::WinRar ? L".rar" : L".7z", false);
            break;
        case kDialog:
            CompressSelected(paneIndex, tool, L"", true);
            break;
        default:
            break;
        }
        return;
    }
    switch (command) {
    case kToolEditPlus:
        EditFiles(SelectedFiles(paneIndex), true);
        break;
    case kToolEditNotepad:
        EditFiles(SelectedFiles(paneIndex), false);
        break;
    case kToolHash:
        HashFiles(SelectedFiles(paneIndex));
        break;
    default:
        break;
    }
}

// Notepad++ when wanted and installed, otherwise Notepad.
void ExplorerWindow::EditFiles(const std::vector<std::wstring>& files, bool preferPlus) {
    if (files.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    if (files.size() > kMaxOpenAtOnce &&
        MessageBoxW(hwnd_, Fmt(S::OpenManyFmt, files.size()).c_str(), L"Native Explorer", MB_ICONQUESTION | MB_YESNO) !=
            IDYES) {
        return;
    }
    const ExternalTools tools = DetectTools();
    const bool plus = preferPlus && !tools.notepadPlus.empty();
    if (!OpenInEditor(plus ? tools.notepadPlus : tools.notepad, files, !plus)) {
        MessageBeep(MB_ICONWARNING);
        FlashStatus(T(S::EditorFailed));
    }
}

void ExplorerWindow::HashFiles(std::vector<std::wstring> files) {
    if (files.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    ShowHashWindow(hwnd_, instance_, std::move(files), font_, *pal_);
}

// =================================================================================================
// Archives
// =================================================================================================

bool ExplorerWindow::BlockedInArchive(const Tab& tab) {
    if (tab.archive.empty()) {
        return false;
    }
    MessageBeep(MB_OK);
    FlashStatus(T(S::ArcReadOnly));
    return true;
}

// Built-in commands first, then a group for each program.
ContextMenuExtra ExplorerWindow::ArchiveMenu(int paneIndex) const {
    ContextMenuExtra menu{0, T(S::ArcMenu)};
    const Pane& p = panes_[paneIndex];
    const Tab& t = *p.tabList[static_cast<size_t>(p.active)];
    const auto paths = SelectedPaths(paneIndex);
    if (paths.empty() || !t.archive.empty()) {
        return menu;
    }
    const ExternalTools tools = DetectTools();
    const auto files = SelectedFiles(paneIndex);
    const bool archives =
        files.size() == paths.size() && std::all_of(files.begin(), files.end(), [](const auto& f) { return IsArchiveName(f); });
    const bool sevenZip = !tools.sevenZipDll.empty();
    const bool readable = archives && (sevenZip || std::none_of(files.begin(), files.end(), NeedsSevenZip));
    const bool forPrograms = archives && std::all_of(files.begin(), files.end(), NeedsSevenZip);
    const std::wstring extractTo = paths.size() > 1 ? std::wstring(T(S::ArcExtractEach))
                                                    : Fmt(S::ArcExtractToFmt, MenuText(ArchiveStem(FileNameOf(paths[0]))).c_str());
    const std::wstring name = NewArchiveName(paths, files.empty(), t.path);
    const bool unique = SameFolder(paths);  // the programs refuse two items with the same name
    auto& out = menu.children;
    auto compress = [&](ArcTool tool, ArcCommand command, const wchar_t* ext) {
        out.push_back({ArcId(tool, command), Fmt(S::ArcCompressFmt, MenuText(name + ext).c_str())});
    };
    auto group = [&](const wchar_t* title) {
        if (!out.empty()) {
            out.push_back({0, L""});
        }
        out.push_back({0, title, {}, true});
    };
    if (readable) {
        out.push_back({ArcId(ArcTool::BuiltIn, kHere), T(S::ArcExtractHere)});
        out.push_back({ArcId(ArcTool::BuiltIn, kOwnFolder), extractTo});
        if (dual_) {
            out.push_back({ArcId(ArcTool::BuiltIn, kOtherPane), T(S::ArcExtractPane)});
        }
        out.push_back({ArcId(ArcTool::BuiltIn, kChoose), T(S::ArcExtractChoose)});
    }
    if (sevenZip) {
        if (readable) {
            out.push_back({0, L""});
        }
        compress(ArcTool::BuiltIn, kZip, L".zip");
        compress(ArcTool::BuiltIn, kSecond, L".7z");
    }
    if (!tools.sevenZipGui.empty() && (forPrograms || unique)) {
        group(L"7-Zip");
        if (forPrograms) {
            out.push_back({ArcId(ArcTool::SevenZip, kHere), T(S::ArcExtractHere)});
            out.push_back({ArcId(ArcTool::SevenZip, kOwnFolder), extractTo});
        }
        if (unique) {
            out.push_back({ArcId(ArcTool::SevenZip, kDialog), T(S::ArcDialog7Zip)});
        }
    }
    if (!tools.winRar.empty() && (forPrograms || unique)) {
        group(L"WinRAR");
        if (forPrograms) {
            out.push_back({ArcId(ArcTool::WinRar, kHere), T(S::ArcExtractHere)});
            out.push_back({ArcId(ArcTool::WinRar, kOwnFolder), extractTo});
        }
        if (unique) {
            compress(ArcTool::WinRar, kSecond, L".rar");
            compress(ArcTool::WinRar, kZip, L".zip");
            out.push_back({ArcId(ArcTool::WinRar, kDialog), T(S::ArcDialogWinRar)});
        }
    }
    return menu;
}

void ExplorerWindow::ShowInsideArchiveMenu(int paneIndex, POINT screenPt) {
    const Tab& t = panes_[paneIndex].Cur();
    std::vector<ContextMenuExtra> items;
    if (!SelectedPaths(paneIndex).empty()) {
        items.push_back({kInsideOpen, T(S::MenuOpen)});
        items.push_back({0, L""});
    }
    const std::wstring folder = FileNameOf(ParentPath(t.archive));
    items.push_back({kInsideExtract, Fmt(S::ArcExtractToFmt, MenuText(folder).c_str())});
    if (dual_) {
        items.push_back({kInsidePane, T(S::ArcExtractPane)});
    }
    items.push_back({kInsideChoose, T(S::ArcExtractChoose)});
    items.push_back({0, L""});
    items.push_back({kInsideCopyPath, T(S::MenuCopyPath)});
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    InsertMenuExtras(menu, items);
    const UINT command = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (command) {
        RunToolCommand(paneIndex, command);
    }
}

std::wstring ExplorerWindow::PickFolder(const std::wstring& start) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.Put())))) {
        return {};
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(folder.Put())))) {
        dialog->SetFolder(folder.Get());
    }
    ComPtr<IShellItem> chosen;
    PWSTR path = nullptr;
    if (FAILED(dialog->Show(hwnd_)) || FAILED(dialog->GetResult(chosen.Put())) ||
        FAILED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        return {};
    }
    const std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

// destDir empty: each archive next to itself.
void ExplorerWindow::ExtractSelected(int paneIndex, ArcTool tool, bool ownFolder, const std::wstring& destDir) {
    std::vector<std::wstring> archives = SelectedFiles(paneIndex);
    std::erase_if(archives, [](const std::wstring& f) { return !IsArchiveName(f); });
    if (archives.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    while (!archives.empty()) {
        ArcJobRequest req;
        req.kind = ArcJobKind::Extract;
        req.tool = tool;
        req.ownFolder = ownFolder;
        req.destDir = destDir.empty() ? ParentPath(archives[0]) : destDir;
        // Search results may come from several folders: one job for each.
        const auto rest = std::stable_partition(archives.begin(), archives.end(), [&](const std::wstring& a) {
            return !destDir.empty() || EqualsPath(ParentPath(a), req.destDir);
        });
        req.archives.assign(archives.begin(), rest);
        archives.erase(archives.begin(), rest);
        if (!StartArchive(std::move(req))) {
            return;
        }
    }
}

// Selected items of the archive shown in the pane; everything in the current folder if none is selected.
void ExplorerWindow::ExtractFromView(int paneIndex, const std::wstring& destDir) {
    const Tab& t = panes_[paneIndex].Cur();
    ArcJobRequest req;
    req.kind = ArcJobKind::Extract;
    req.archives = {t.archive};
    req.destDir = destDir;
    const size_t root = t.archive.size() + 1;
    req.base = t.path.size() > root ? t.path.substr(root) : std::wstring();
    for (const auto& p : SelectedPaths(paneIndex)) {
        req.items.push_back(p.substr(root));
    }
    StartArchive(std::move(req));
}

void ExplorerWindow::OpenFromArchive(const Tab& t, const std::wstring& path) {
    ArcJobRequest req;
    req.kind = ArcJobKind::Open;
    req.archives = {t.archive};
    const size_t root = t.archive.size() + 1;
    req.base = t.path.size() > root ? t.path.substr(root) : std::wstring();
    req.items = {path.substr(root)};
    StartArchive(std::move(req));
}

void ExplorerWindow::CompressSelected(int paneIndex, ArcTool tool, const wchar_t* extension, bool dialog) {
    const Tab& t = panes_[paneIndex].Cur();
    ArcJobRequest req;
    req.kind = dialog ? ArcJobKind::CreateDialog : ArcJobKind::Create;
    req.tool = tool;
    req.sources = SelectedPaths(paneIndex);
    if (req.sources.empty()) {
        MessageBeep(MB_OK);
        return;
    }
    req.destDir = SameFolder(req.sources) ? ParentPath(req.sources[0]) : t.path;
    req.baseName = NewArchiveName(req.sources, SelectedFiles(paneIndex).empty(), req.destDir);
    req.extension = extension;
    StartArchive(std::move(req));
}

bool ExplorerWindow::StartArchive(ArcJobRequest request) {
    request.programs = DetectTools();
    const std::wstring& program = request.tool == ArcTool::BuiltIn    ? request.programs.sevenZipDll
                                  : request.tool == ArcTool::SevenZip ? request.programs.sevenZipGui
                                                                      : request.programs.winRar;
    if (program.empty() && !WithoutPrograms(request)) {
        MessageBeep(MB_OK);
        FlashStatus(T(S::ArcNeeds7Zip));
        return false;
    }
    if (!StartArchiveJob(hwnd_, instance_, std::move(request), *pal_)) {
        MessageBoxW(hwnd_, T(S::OpStartFailed), L"Native Explorer", MB_ICONERROR | MB_OK);
        return false;
    }
    ++archiveJobs_;
    UpdateOpsState();
    return true;
}

void ExplorerWindow::OnArchiveDone(LPARAM lParam) {
    std::unique_ptr<ArcJobResult> r(reinterpret_cast<ArcJobResult*>(lParam));
    if (!r->stagingDir.empty()) {
        // The move starts before the job is counted as finished: the window cannot close in between.
        FileOpRequest move;
        move.kind = FileOpKind::Move;
        move.sources = r->extracted;
        move.destDir = r->request.destDir;
        move.stagingDir = r->stagingDir;
        if (!StartFileOp(std::move(move))) {
            RemoveTree(r->stagingDir);
        }
    }
    if (archiveJobs_ > 0) {
        --archiveJobs_;
    }
    if (r->request.kind == ArcJobKind::Create && !r->created.empty()) {
        UndoRecord undo;
        undo.type = UndoType::RecycleCreated;
        undo.label = UndoLabel::Compress;
        undo.labelName = FileNameOf(r->created);
        undo.items.push_back(FileOpItem{r->created, {}, {}, {}});
        PushUndo(std::move(undo));
        FlashStatus(FileNameOf(r->created));
    }
    if (r->cancelled) {
        FlashStatus(T(S::OpInterrupted));
    }
    UpdateOpsState();
    if (!closeWhenIdle_) {
        if (r->request.kind == ArcJobKind::Open && !r->created.empty()) {
            if (IsArchiveName(r->created)) {
                Navigate(activePane_, r->created, true);
            } else if (IsHarmlessToOpen(r->created) ||
                       MessageBoxW(hwnd_, Fmt(S::ArcOpenRiskFmt, FileNameOf(r->created).c_str()).c_str(), L"Native Explorer",
                                   MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES) {
                OpenPath(r->created, false);
            }
        }
    }
    if (!r->message.empty()) {
        MessageBoxW(hwnd_, r->message.c_str(), L"Native Explorer", MB_ICONWARNING | MB_OK);
    }
    if (!r->cancelled && r->message.empty() && !WithoutPrograms(r->request)) {
        PostMessageW(hwnd_, WM_ARCHIVER_CHECK, kArchiveUsed, 0);
    }
    if (closeWhenIdle_ && RunningOps() == 0) {
        DestroyWindow(hwnd_);
    }
}

// --- Weekly check of the 7-Zip and WinRAR versions ----------------------------------------------

static DWORD ReadSetting(const wchar_t* name) {
    DWORD v = 0;
    DWORD size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v;
}

// Written at once, not when the window closes: another window must see it.
static void WriteSetting(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_DWORD, &v, sizeof(v));
}

static DWORD Now() {
    return static_cast<DWORD>(_time64(nullptr));
}

// Version 0.4 only asked about 7-Zip (SevenZipCheck): a refusal still counts, an agreement does not cover WinRAR.
DWORD ArchiverCheckChoice() {
    const DWORD choice = ReadSetting(L"ArchiverCheck");
    return choice == 0 && ReadSetting(L"SevenZipCheck") == kCheckOff ? kCheckOff : choice;
}

static bool HasArchiver(const ExternalTools& tools) {
    return !tools.sevenZipDll.empty() || !tools.winRar.empty();
}

void ExplorerWindow::OnArchiveUsed() {
    // Not over another dialog, nor while the window is closing: the next archive will do.
    if (archiversChecked_ || closeWhenIdle_ || !IsWindowEnabled(hwnd_) || !HasArchiver(DetectTools())) {
        return;
    }
    archiversChecked_ = true;
    const DWORD choice = ArchiverCheckChoice();
    if (choice == kCheckOn) {
        if (IsCheckDue(Now(), ReadSetting(L"ArchiverLastCheck"), ReadSetting(L"ArchiverLastAttempt"))) {
            StartArchiverCheck(false);
        }
    } else if (choice != kCheckOff) {
        const bool yes = MessageBoxW(hwnd_, T(S::VerCheckAsk), L"Native Explorer", MB_ICONQUESTION | MB_YESNO) == IDYES;
        WriteSetting(L"ArchiverCheck", yes ? kCheckOn : kCheckOff);
        UpdateMenuChecks();
        if (yes) {
            StartArchiverCheck(true);
        }
    }
}

void ExplorerWindow::ToggleArchiverCheck() {
    const bool on = ArchiverCheckChoice() != kCheckOn;
    WriteSetting(L"ArchiverCheck", on ? kCheckOn : kCheckOff);
    archiversChecked_ = true;
    UpdateMenuChecks();
    if (on) {
        StartArchiverCheck(true);
    }
}

namespace {

struct ArchiverCheckJob {
    HWND hwnd;
    bool manual;
    bool sevenZip;
    bool winRar;
};

// Latest versions (0 = unknown) in one message parameter: nothing to free if the window is gone.
static_assert(sizeof(LPARAM) == 8);
LPARAM PackResult(DWORD sevenZip, DWORD winRar) {
    return static_cast<LPARAM>(static_cast<std::uint64_t>(winRar) << 32 | sevenZip);
}

unsigned __stdcall ArchiverCheckThread(void* arg) {
    const std::unique_ptr<ArchiverCheckJob> job(static_cast<ArchiverCheckJob*>(arg));
    const DWORD sevenZip = job->sevenZip ? LatestSevenZip() : 0;
    const DWORD winRar = job->winRar ? LatestWinRar() : 0;
    PostMessageW(job->hwnd, WM_ARCHIVER_CHECK, job->manual ? kCheckManual : kCheckAutomatic, PackResult(sevenZip, winRar));
    return 0;
}

}  // namespace

void ExplorerWindow::StartArchiverCheck(bool manual) {
    const ExternalTools tools = DetectTools();
    if (!HasArchiver(tools)) {
        FlashStatus(T(S::VerCheckNone));
        return;
    }
    WriteSetting(L"ArchiverLastAttempt", Now());
    auto job = std::make_unique<ArchiverCheckJob>(hwnd_, manual, !tools.sevenZipDll.empty(), !tools.winRar.empty());
    const uintptr_t th = _beginthreadex(nullptr, 0, ArchiverCheckThread, job.get(), 0, nullptr);
    if (!th) {
        return;
    }
    job.release();
    CloseHandle(reinterpret_cast<HANDLE>(th));  // never waited for: closing the application is not delayed
    if (manual) {
        FlashStatus(T(S::VerCheckRunning));
    }
}

void ExplorerWindow::OnArchiverCheck(bool manual, LPARAM result) {
    const ExternalTools tools = DetectTools();
    const struct {
        const wchar_t* name;
        const std::wstring& file;
        const wchar_t* testName;
        DWORD latest;
        const wchar_t* announced;  // setting: last version shown in a message
        int button;
        S openText;
    } programs[] = {
        {L"7-Zip", tools.sevenZipDll, L"NE_TEST_7ZIP_VERSION", static_cast<DWORD>(result), L"SevenZipAnnounced", 100, S::VerCheckOpen7Zip},
        {L"WinRAR", tools.winRar, L"NE_TEST_WINRAR_VERSION", static_cast<DWORD>(static_cast<std::uint64_t>(result) >> 32),
         L"WinRarAnnounced", 101, S::VerCheckOpenWinRar},
    };
    bool failed = false;
    bool show = false;
    std::wstring current;
    std::wstring outdated;
    std::vector<TASKDIALOG_BUTTON> buttons;
    for (const auto& p : programs) {
        if (p.file.empty()) {
            continue;
        }
        const DWORD installed = InstalledVersion(p.file, p.testName);
        if (!installed || !p.latest) {
            failed = true;
        } else if (installed >= p.latest) {
            current += (current.empty() ? L"" : L", ") + std::wstring(p.name) + L" " + VersionText(installed);
        } else {
            outdated += (outdated.empty() ? L"" : L"\n") +
                        Fmt(S::VerCheckOldFmt, p.name, VersionText(p.latest).c_str(), VersionText(installed).c_str());
            buttons.push_back({p.button, T(p.openText)});
            show = show || ReadSetting(p.announced) != p.latest;
        }
    }
    if (!failed) {
        WriteSetting(L"ArchiverLastCheck", Now());
    }
    if (outdated.empty()) {
        if (manual) {
            FlashStatus(failed ? std::wstring(T(S::VerCheckFailed)) : Fmt(S::VerCheckOkFmt, current.c_str()));
        }
        return;
    }
    std::wstring line = outdated;
    std::replace(line.begin(), line.end(), L'\n', L' ');
    FlashStatus(line);
    // One message per version, unless the user has just asked. Never over another dialog.
    if (closeWhenIdle_ || !IsWindowEnabled(hwnd_) || (!manual && !show)) {
        return;
    }
    for (const auto& p : programs) {
        if (std::any_of(buttons.begin(), buttons.end(), [&](const auto& b) { return b.nButtonID == p.button; })) {
            WriteSetting(p.announced, p.latest);
        }
    }
    std::wstring detail = T(S::VerCheckOldDetail);
    if (buttons.back().nButtonID == programs[1].button) {
        detail += std::wstring(L"\n\n") + T(S::VerCheckWinRarNote);
    }
    buttons.push_back({IDCANCEL, T(S::VerCheckLater)});
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = hwnd_;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.pszWindowTitle = L"Native Explorer";
    dialog.pszMainIcon = TD_INFORMATION_ICON;
    dialog.pszMainInstruction = outdated.c_str();
    dialog.pszContent = detail.c_str();
    dialog.cButtons = static_cast<UINT>(buttons.size());
    dialog.pButtons = buttons.data();
    dialog.nDefaultButton = buttons.front().nButtonID;
    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&dialog, &pressed, nullptr, nullptr))) {
        return;
    }
    if (pressed == programs[0].button) {
        ShellExecuteW(hwnd_, L"open", L"https://www.7-zip.org/download.html", nullptr, nullptr, SW_SHOWNORMAL);
    } else if (pressed == programs[1].button) {
        ShellExecuteW(hwnd_, L"open", L"https://www.rarlab.com/download.htm", nullptr, nullptr, SW_SHOWNORMAL);
    }
}
