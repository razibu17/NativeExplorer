// The address bar: buttons for the folders of the path, text box, and recent folders.

#include "ExplorerWindow.h"

namespace {

constexpr wchar_t kRecentValue[] = L"RecentFolders";
constexpr size_t kMaxRecent = 20;
constexpr size_t kMaxMenuFolders = 1000;
constexpr ULONGLONG kMenuPatience = 4000;  // ms: later, the list of subfolders is no longer expected

// "&" in a name is not a keyboard shortcut.
std::wstring MenuText(const std::wstring& name) {
    std::wstring s;
    for (wchar_t c : name) {
        s += c;
        if (c == L'&') {
            s += c;
        }
    }
    return s;
}

}  // namespace

void ExplorerWindow::UpdateAddress() {
    const Tab& t = ActiveTab();
    const std::wstring& path = t.path.empty() ? t.navTarget : t.path;
    SetWindowTextW(address_, path.c_str());
    crumbs_.SetPath(path, t.archive);
}

void ExplorerWindow::ShowAddressBox(bool show) {
    if (show && !addressCompletes_) {
        // Set up the first time the box is used: it costs some 30 ms, better spent after the start.
        SHAutoComplete(address_, SHACF_FILESYS_DIRS | SHACF_AUTOSUGGEST_FORCE_ON | SHACF_AUTOAPPEND_FORCE_OFF);
        addressCompletes_ = true;
    }
    ShowWindow(address_, show ? SW_SHOW : SW_HIDE);
    ShowWindow(crumbs_.Hwnd(), show ? SW_HIDE : SW_SHOW);
    if (show) {
        SetFocus(address_);
        SendMessageW(address_, EM_SETSEL, 0, -1);
    } else {
        UpdateAddress();  // what was typed and not used is forgotten
    }
}

int ExplorerWindow::PickPath(const std::vector<PathPart>& choices, const RECT& below, const std::wstring& current,
                             const wchar_t* last) {
    HMENU menu = CreatePopupMenu();
    UINT id = 0;
    for (const auto& c : choices) {
        AppendMenuW(menu, MF_STRING | (EqualsPath(c.path, current) ? MF_CHECKED : 0), ++id, MenuText(c.name).c_str());
    }
    if (last) {
        if (id > 0) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(menu, MF_STRING | (id > 0 ? 0 : MF_GRAYED), id + 1, last);
    }
    TPMPARAMS keep{sizeof(keep), below};
    const int picked = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL, below.left,
                                        below.bottom, hwnd_, &keep);
    DestroyMenu(menu);
    return picked - 1;
}

void ExplorerWindow::OnAddressNotify(const NMBREADCRUMB& nm) {
    switch (nm.hdr.code) {
    case BCN_OPEN:
        Navigate(activePane_, nm.path, true);
        SetFocus(ActivePane().list);
        break;
    case BCN_OPENTAB:
        NewTab(activePane_, nm.path, true);
        break;
    case BCN_EDIT:
        ShowAddressBox(true);
        break;
    case BCN_LIST: {
        // The folder is read in the background: the menu opens when the answer comes.
        crumbPath_ = nm.path;
        crumbRect_ = nm.rect;
        crumbAsked_ = GetTickCount64();
        crumbTab_ = ActiveTab().id;
        ReadSubfolders(nm.path, WM_ADDRESS_FOLDERS, ++crumbId_);
        break;
    }
    case BCN_HIDDEN: {
        auto parts = crumbs_.HiddenParts();
        std::reverse(parts.begin(), parts.end());
        const int i = PickPath(parts, nm.rect, {}, nullptr);
        if (i >= 0 && i < static_cast<int>(parts.size())) {
            Navigate(activePane_, parts[static_cast<size_t>(i)].path, true);
        }
        break;
    }
    case BCN_RECENT: {
        std::vector<PathPart> recent;
        for (const auto& p : recentFolders_) {
            recent.push_back({p, p});
        }
        const int i = PickPath(recent, nm.rect, ActiveTab().path, T(S::RecentClear));
        if (i == static_cast<int>(recent.size()) && i > 0) {
            recentFolders_.clear();
            SaveRecentFolders();
        } else if (i >= 0 && i < static_cast<int>(recent.size())) {
            Navigate(activePane_, recent[static_cast<size_t>(i)].path, true);
        }
        break;
    }
    default:
        break;
    }
}

void ExplorerWindow::OnAddressFolders(std::uint64_t id, const std::vector<std::pair<std::wstring, std::wstring>>& dirs) {
    if (id != crumbId_ || crumbTab_ != ActiveTab().id || !IsWindowVisible(crumbs_.Hwnd()) ||
        GetTickCount64() - crumbAsked_ > kMenuPatience || GetActiveWindow() != hwnd_) {
        return;
    }
    if (dirs.empty()) {
        FlashStatus(T(S::NoSubfolders));
        return;
    }
    std::vector<PathPart> choices;
    std::wstring current;
    for (const auto& [name, path] : dirs) {
        if (choices.size() < kMaxMenuFolders) {
            choices.push_back({name, path});
        }
        if (IsSameOrInside(path, ActiveTab().path)) {
            current = path;
        }
    }
    const int i = PickPath(choices, crumbRect_, current, nullptr);
    if (i >= 0 && i < static_cast<int>(choices.size())) {
        Navigate(activePane_, choices[static_cast<size_t>(i)].path, true);
        SetFocus(ActivePane().list);
    }
}

void ExplorerWindow::AddRecentFolder(const std::wstring& path) {
    recentFolders_.erase(std::remove_if(recentFolders_.begin(), recentFolders_.end(),
                                        [&](const std::wstring& p) { return EqualsPath(p, path); }),
                         recentFolders_.end());
    recentFolders_.insert(recentFolders_.begin(), path);
    if (recentFolders_.size() > kMaxRecent) {
        recentFolders_.resize(kMaxRecent);
    }
}

void ExplorerWindow::LoadRecentFolders() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        recentFolders_ = RegReadMulti(key, kRecentValue, kMaxRecent);
        RegCloseKey(key);
    }
}

void ExplorerWindow::SaveRecentFolders() const {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        if (recentFolders_.empty()) {
            RegDeleteValueW(key, kRecentValue);
        } else {
            RegWriteMulti(key, kRecentValue, recentFolders_);
        }
        RegCloseKey(key);
    }
}
