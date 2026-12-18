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
    if (!tools.sevenZipDll.empty()) {
        if (archives) {
            out.push_back({ArcId(ArcTool::BuiltIn, kHere), T(S::ArcExtractHere)});
            out.push_back({ArcId(ArcTool::BuiltIn, kOwnFolder), extractTo});
            if (dual_) {
                out.push_back({ArcId(ArcTool::BuiltIn, kOtherPane), T(S::ArcExtractPane)});
            }
            out.push_back({ArcId(ArcTool::BuiltIn, kChoose), T(S::ArcExtractChoose)});
            out.push_back({0, L""});
        }
        compress(ArcTool::BuiltIn, kZip, L".zip");
        compress(ArcTool::BuiltIn, kSecond, L".7z");
    }
    if (!tools.sevenZipGui.empty() && (archives || unique)) {
        group(L"7-Zip");
        if (archives) {
            out.push_back({ArcId(ArcTool::SevenZip, kHere), T(S::ArcExtractHere)});
            out.push_back({ArcId(ArcTool::SevenZip, kOwnFolder), extractTo});
        }
        if (unique) {
            out.push_back({ArcId(ArcTool::SevenZip, kDialog), T(S::ArcDialog7Zip)});
        }
    }
    if (!tools.winRar.empty() && (archives || unique)) {
        group(L"WinRAR");
        if (archives) {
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
    if (program.empty()) {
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
            } else {
                OpenPath(r->created, false);
            }
        }
    }
    if (!r->message.empty()) {
        MessageBoxW(hwnd_, r->message.c_str(), L"Native Explorer", MB_ICONWARNING | MB_OK);
    }
    if (r->request.tool == ArcTool::BuiltIn && !r->cancelled && r->message.empty()) {
        PostMessageW(hwnd_, WM_7ZIP_CHECK, kArchiveUsed, 0);
    }
    if (closeWhenIdle_ && RunningOps() == 0) {
        DestroyWindow(hwnd_);
    }
}

// --- Weekly check of the 7-Zip version ---------------------------------------------------------

DWORD ReadSetting(const wchar_t* name) {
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

void ExplorerWindow::OnArchiveUsed() {
    // Not over another dialog, nor while the window is closing: the next archive will do.
    if (sevenZipChecked_ || closeWhenIdle_ || !IsWindowEnabled(hwnd_) || DetectTools().sevenZipDll.empty()) {
        return;
    }
    sevenZipChecked_ = true;
    const DWORD choice = ReadSetting(L"SevenZipCheck");
    if (choice == kCheckOn) {
        if (IsCheckDue(Now(), ReadSetting(L"SevenZipLastCheck"), ReadSetting(L"SevenZipLastAttempt"))) {
            StartSevenZipCheck(false);
        }
    } else if (choice != kCheckOff) {
        const bool yes = MessageBoxW(hwnd_, T(S::ZipCheckAsk), L"Native Explorer", MB_ICONQUESTION | MB_YESNO) == IDYES;
        WriteSetting(L"SevenZipCheck", yes ? kCheckOn : kCheckOff);
        UpdateMenuChecks();
        if (yes) {
            StartSevenZipCheck(true);
        }
    }
}

void ExplorerWindow::ToggleSevenZipCheck() {
    const bool on = ReadSetting(L"SevenZipCheck") != kCheckOn;
    WriteSetting(L"SevenZipCheck", on ? kCheckOn : kCheckOff);
    sevenZipChecked_ = true;
    UpdateMenuChecks();
    if (on) {
        StartSevenZipCheck(true);
    }
}

namespace {

struct SevenZipCheckJob {
    HWND hwnd;
    bool manual;
};

unsigned __stdcall SevenZipCheckThread(void* arg) {
    const std::unique_ptr<SevenZipCheckJob> job(static_cast<SevenZipCheckJob*>(arg));
    const DWORD latest = LatestSevenZip();
    PostMessageW(job->hwnd, WM_7ZIP_CHECK, job->manual ? kCheckManual : kCheckAutomatic, static_cast<LPARAM>(latest));
    return 0;
}

}  // namespace

void ExplorerWindow::StartSevenZipCheck(bool manual) {
    if (DetectTools().sevenZipDll.empty()) {
        FlashStatus(T(S::ArcNeeds7Zip));
        return;
    }
    WriteSetting(L"SevenZipLastAttempt", Now());
    auto job = std::make_unique<SevenZipCheckJob>(hwnd_, manual);
    const uintptr_t th = _beginthreadex(nullptr, 0, SevenZipCheckThread, job.get(), 0, nullptr);
    if (!th) {
        return;
    }
    job.release();
    CloseHandle(reinterpret_cast<HANDLE>(th));  // never waited for: closing the application is not delayed
    if (manual) {
        FlashStatus(T(S::ZipCheckRunning));
    }
}

void ExplorerWindow::OnSevenZipCheck(bool manual, DWORD latest) {
    const DWORD installed = InstalledVersion(DetectTools().sevenZipDll);
    if (!latest || !installed) {
        if (manual) {
            FlashStatus(T(S::ZipCheckFailed));
        }
        return;
    }
    WriteSetting(L"SevenZipLastCheck", Now());
    if (installed >= latest) {
        if (manual) {
            FlashStatus(Fmt(S::ZipCheckOkFmt, VersionText(installed).c_str()));
        }
        return;
    }
    const std::wstring text = Fmt(S::ZipCheckOldFmt, VersionText(latest).c_str(), VersionText(installed).c_str());
    FlashStatus(text);
    // One message per version, unless the user has just asked. Never over another dialog.
    if (closeWhenIdle_ || !IsWindowEnabled(hwnd_) || (!manual && ReadSetting(L"SevenZipAnnounced") == latest)) {
        return;
    }
    WriteSetting(L"SevenZipAnnounced", latest);
    const TASKDIALOG_BUTTON buttons[] = {{IDYES, T(S::ZipCheckOpen)}, {IDCANCEL, T(S::ZipCheckLater)}};
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = hwnd_;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.pszWindowTitle = L"Native Explorer";
    dialog.pszMainIcon = TD_INFORMATION_ICON;
    dialog.pszMainInstruction = text.c_str();
    dialog.pszContent = T(S::ZipCheckOldDetail);
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDYES;
    int pressed = 0;
    if (SUCCEEDED(TaskDialogIndirect(&dialog, &pressed, nullptr, nullptr)) && pressed == IDYES) {
        ShellExecuteW(hwnd_, L"open", L"https://www.7-zip.org/download.html", nullptr, nullptr, SW_SHOWNORMAL);
    }
}
