// ExplorerWindow commands that involve other programs or secondary windows: edit, hashes.
#include "ExplorerWindow.h"

#include "Hash.h"
#include "Tools.h"

namespace {

// Context menu commands (see kFirstToolCommand / kLastToolCommand).
constexpr UINT kToolEditPlus = 0x8201;
constexpr UINT kToolEditNotepad = 0x8202;
constexpr UINT kToolHash = 0x8203;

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
