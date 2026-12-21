#include "RenameWindow.h"

#include "Dialogs.h"
#include "FileOps.h"

#include <process.h>

namespace {

constexpr wchar_t kRenameClass[] = L"NativeExplorerRename";
constexpr UINT WM_NAMES_READ = WM_APP + 200;  // lParam: FolderNames*
enum : int {
    kIdList = 100, kIdStatus, kIdHint, kIdFind, kIdReplace, kIdPattern, kIdStart, kIdCase, kIdRun,
    kIdRegex, kIdMatchCase, kIdExtension,  // check boxes
    kIdLabelFirst = 200,
};
enum : int { kOld, kNew, kProblem, kFolder };

struct ReadJob {
    HWND hwnd = nullptr;
    std::vector<std::wstring> folders;
};

// The names already in the folders, hidden ones included. In the background: the folder can be on a slow network.
unsigned __stdcall ReadThread(void* p) {
    const std::unique_ptr<ReadJob> job(static_cast<ReadJob*>(p));
    auto names = std::make_unique<FolderNames>();
    for (const auto& folder : job->folders) {
        auto& set = (*names)[RenameKey(StripTrailingSlash(folder))];
        WIN32_FIND_DATAW fd{};
        const HANDLE h = FindFirstFileExW(JoinPath(folder, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                          nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            set.insert(RenameKey(fd.cFileName));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (PostMessageW(job->hwnd, WM_NAMES_READ, 0, reinterpret_cast<LPARAM>(names.get()))) {
        names.release();
    }
    return 0;
}

class RenameWindow {
public:
    static void Open(HWND owner, HINSTANCE instance, std::vector<RenameEntry> entries, HFONT font, const Palette& pal) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = WndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = LoadAppIcon(instance, false);
            wc.hIconSm = LoadAppIcon(instance, true);
            wc.lpszClassName = kRenameClass;
            registered = RegisterClassExW(&wc) != 0;
        }
        auto self = std::make_unique<RenameWindow>();
        self->owner_ = owner;
        self->pal_ = pal;
        self->entries_ = std::move(entries);
        LOGFONTW lf{};
        GetObjectW(font, sizeof(lf), &lf);
        self->font_ = CreateFontIndirectW(&lf);  // own copy: the main window may replace its font
        RenameWindow* w = self.release();        // owned by the window from here on (deleted in WM_NCDESTROY)
        HWND hwnd = CreateWindowExW(0, kRenameClass, Fmt(S::BatchTitleFmt, w->entries_.size()).c_str(),
                                    WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 0, 0, owner, nullptr, instance, w);
        if (!hwnd) {
            return;
        }
        const int unit = FontLineHeight(hwnd, w->font_);
        CenterOnOwner(hwnd, owner, unit * 56, unit * 36);
        ShowWindow(hwnd, SW_SHOW);
        SetFocus(GetDlgItem(hwnd, kIdFind));
        w->ReadNames();
        w->Update();
    }

    ~RenameWindow() { DeleteObject(font_); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* self = static_cast<RenameWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<RenameWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        if (msg == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            delete self;
            return 0;
        }
        return self->Handle(msg, wParam, lParam);
    }

    HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        const bool edit = wcscmp(cls, L"EDIT") == 0;
        HWND h = CreateWindowExW(edit ? WS_EX_CLIENTEDGE : 0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd_, GWLP_HINSTANCE)), nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        return h;
    }

    void Label(int forId, S text) { Child(L"STATIC", T(text), SS_NOPREFIX | SS_ENDELLIPSIS, kIdLabelFirst + forId); }

    void CreateControls() {
        MarkAsDialog(hwnd_);
        creating_ = true;
        Label(kIdFind, S::BatchFind);
        Child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kIdFind);
        Label(kIdReplace, S::BatchReplace);
        Child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kIdReplace);
        Child(L"BUTTON", T(S::BatchRegex), WS_TABSTOP | BS_AUTOCHECKBOX, kIdRegex);
        Child(L"BUTTON", T(S::BatchMatchCase), WS_TABSTOP | BS_AUTOCHECKBOX, kIdMatchCase);
        Label(kIdPattern, S::BatchPattern);
        Child(L"EDIT", L"<name>", WS_TABSTOP | ES_AUTOHSCROLL, kIdPattern);
        Label(kIdStart, S::BatchStart);
        Child(L"EDIT", L"1", WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, kIdStart);
        SendDlgItemMessageW(hwnd_, kIdStart, EM_LIMITTEXT, 9, 0);
        Label(kIdCase, S::BatchCase);
        HWND combo = Child(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kIdCase);
        for (S text : {S::BatchCaseKeep, S::BatchCaseLower, S::BatchCaseUpper, S::BatchCaseTitle}) {
            ComboBox_AddString(combo, T(text));
        }
        ComboBox_SetCurSel(combo, 0);
        Child(L"BUTTON", T(S::BatchExtension), WS_TABSTOP | BS_AUTOCHECKBOX, kIdExtension);
        Child(L"STATIC", T(S::BatchHint), SS_NOPREFIX | SS_ENDELLIPSIS, kIdHint);

        list_ = Child(WC_LISTVIEWW, L"", WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS, kIdList);
        ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
        const int unit = FontLineHeight(hwnd_, font_);
        const std::wstring folder = ParentPath(entries_[0].path);
        const bool several = std::any_of(entries_.begin(), entries_.end(),
                                         [&](const RenameEntry& e) { return !EqualsPath(ParentPath(e.path), folder); });
        const std::pair<S, int> columns[] = {{S::ColName, 20}, {S::BatchNewName, 20}, {S::BatchProblem, 9}, {S::ColFolder, 24}};
        for (int i = 0; i < (several ? 4 : 3); ++i) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.cx = columns[i].second * unit;
            col.pszText = const_cast<LPWSTR>(T(columns[i].first));
            ListView_InsertColumn(list_, i, &col);
        }
        Child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, kIdStatus);
        Child(L"BUTTON", T(S::BatchRun), WS_TABSTOP | BS_DEFPUSHBUTTON | WS_DISABLED, kIdRun);
        Child(L"BUTTON", T(S::BtnClose), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
        ThemeDialog(hwnd_, pal_);
        theme::ApplyControl(combo, pal_.dark, L"Explorer", L"DarkMode_CFD");
        ThemeDialogList(list_, pal_);
        creating_ = false;
    }

    int TextWidth(int id) const {
        wchar_t text[200]{};
        GetDlgItemTextW(hwnd_, id, text, 200);
        HDC hdc = GetDC(hwnd_);
        HGDIOBJ old = SelectObject(hdc, font_);
        SIZE size{};
        GetTextExtentPoint32W(hdc, text, static_cast<int>(wcslen(text)), &size);
        SelectObject(hdc, old);
        ReleaseDC(hwnd_, hdc);
        return size.cx;
    }

    void Layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int unit = FontLineHeight(hwnd_, font_);
        const int pad = unit / 2;
        const int rowH = unit + unit / 2;
        const int btnH = unit + unit * 3 / 4;
        auto place = [&](int id, int x, int y, int w, int h) { MoveWindow(GetDlgItem(hwnd_, id), x, y, std::max(0, w), h, TRUE); };
        const int label = std::max({TextWidth(kIdLabelFirst + kIdFind), TextWidth(kIdLabelFirst + kIdReplace),
                                    TextWidth(kIdLabelFirst + kIdPattern)}) + pad;
        const int checks = std::max({TextWidth(kIdRegex), TextWidth(kIdMatchCase), TextWidth(kIdExtension)}) + unit * 2;
        const int editX = pad + label;
        const int checkX = rc.right - pad - checks;
        const int textY = (rowH - unit) / 2;
        int y = pad;
        for (const auto& [edit, check] : {std::pair<int, int>{kIdFind, kIdRegex}, {kIdReplace, kIdMatchCase}, {kIdPattern, kIdExtension}}) {
            place(kIdLabelFirst + edit, pad, y + textY, label, unit + 2);
            place(edit, editX, y, checkX - pad - editX, rowH);
            place(check, checkX, y + textY, checks, unit + 4);
            y += rowH + pad / 2;
        }
        place(kIdHint, editX, y, rc.right - pad - editX, unit + 2);
        y += unit + pad;
        int x = editX;
        const int startLabel = TextWidth(kIdLabelFirst + kIdStart) + pad;
        place(kIdLabelFirst + kIdStart, x, y + textY, startLabel, unit + 2);
        x += startLabel;
        place(kIdStart, x, y, unit * 4, rowH);
        x += unit * 4 + pad * 2;
        const int caseLabel = TextWidth(kIdLabelFirst + kIdCase) + pad;
        place(kIdLabelFirst + kIdCase, x, y + textY, caseLabel, unit + 2);
        x += caseLabel;
        place(kIdCase, x, y, unit * 9, unit * 10);
        y += rowH + pad;

        const int top = rc.bottom - pad - btnH;
        int right = rc.right - pad;
        for (int id : {IDCANCEL + 0, +kIdRun}) {
            const int w = std::max(unit * 6, TextWidth(id) + unit * 2);
            place(id, right - w, top, w, btnH);
            right -= w + pad;
        }
        place(kIdStatus, pad, top + (btnH - unit) / 2, right - pad, unit + 2);
        MoveWindow(list_, pad, y, rc.right - pad * 2, std::max(0, top - pad - y), TRUE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void ReadNames() {
        auto job = std::make_unique<ReadJob>();
        job->hwnd = hwnd_;
        std::unordered_set<std::wstring> seen;
        for (const auto& e : entries_) {
            const std::wstring folder = ParentPath(e.path);
            if (seen.insert(RenameKey(folder)).second) {
                job->folders.push_back(folder);
            }
        }
        const uintptr_t th = _beginthreadex(nullptr, 0, ReadThread, job.get(), 0, nullptr);
        if (th) {
            job.release();
            CloseHandle(reinterpret_cast<HANDLE>(th));
        } else {
            SetDlgItemTextW(hwnd_, kIdStatus, T(S::OpStartFailed));
        }
    }

    std::wstring EditText(int id) const {
        HWND h = GetDlgItem(hwnd_, id);
        std::wstring s(static_cast<size_t>(GetWindowTextLengthW(h)) + 1, L'\0');
        s.resize(static_cast<size_t>(GetWindowTextW(h, s.data(), static_cast<int>(s.size()))));
        return s;
    }

    bool Checked(int id) const { return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED; }

    // Recomputes the preview.
    void Update() {
        RenameRules rules;
        rules.find = EditText(kIdFind);
        rules.replace = EditText(kIdReplace);
        rules.pattern = EditText(kIdPattern);
        rules.start = wcstoull(EditText(kIdStart).c_str(), nullptr, 10);
        rules.regex = Checked(kIdRegex);
        rules.matchCase = Checked(kIdMatchCase);
        rules.extension = Checked(kIdExtension);
        rules.letters = static_cast<RenameCase>(std::max(0, ComboBox_GetCurSel(GetDlgItem(hwnd_, kIdCase))));
        std::wstring error;
        ready_ = 0;
        size_t problems = 0;
        if (BuildNewNames(entries_, rules, &error)) {
            CheckNewNames(entries_, names_);
            for (const auto& e : entries_) {
                ready_ += e.state == RenameState::Ok;
                problems += e.state != RenameState::Ok && e.state != RenameState::Same;
            }
        }
        const std::wstring status = running_           ? T(S::BatchRunning)
                                    : !error.empty()   ? error
                                    : !namesRead_      ? T(S::BatchReading)
                                    : problems > 0     ? Fmt(S::BatchProblemsFmt, ready_, problems)
                                                       : Fmt(S::BatchCountFmt, ready_);
        SetDlgItemTextW(hwnd_, kIdStatus, status.c_str());
        EnableWindow(GetDlgItem(hwnd_, kIdRun), error.empty() && namesRead_ && !running_ && problems == 0 && ready_ > 0);
        ListView_SetItemCountEx(list_, static_cast<int>(entries_.size()), LVSICF_NOSCROLL);
        InvalidateRect(list_, nullptr, FALSE);
    }

    void Run() {
        if (running_ || !IsWindowEnabled(GetDlgItem(hwnd_, kIdRun))) {
            return;
        }
        auto req = std::make_unique<FileOpRequest>();
        req->kind = FileOpKind::Rename;
        req->replyTo = hwnd_;
        for (const auto& e : entries_) {
            if (e.state == RenameState::Ok) {
                req->items.push_back(FileOpItem{e.path, {}, e.newName, {}});
            }
        }
        running_ = true;
        Update();
        if (!SendMessageW(owner_, WM_SYNC_START, 0, reinterpret_cast<LPARAM>(req.release()))) {
            running_ = false;
            Update();
        }
    }

    void OnDone(size_t skipped) {
        const HWND self = hwnd_;
        if (skipped > 0) {
            MessageBoxW(self, Fmt(S::BatchSkippedFmt, skipped).c_str(), T(S::RenameTitle), MB_OK | MB_ICONWARNING);
        }
        if (IsWindow(self)) {
            DestroyWindow(self);
        }
    }

    std::wstring CellText(const RenameEntry& e, int column) const {
        switch (column) {
        case kOld:
            return FileNameOf(e.path);
        case kNew:
            return e.newName;
        case kFolder:
            return ParentPath(e.path);
        default:
            return e.state == RenameState::Invalid     ? T(S::BatchInvalid)
                   : e.state == RenameState::Duplicate ? T(S::BatchDuplicate)
                   : e.state == RenameState::Taken     ? T(S::BatchTaken)
                                                       : L"";
        }
    }

    LRESULT OnNotify(NMHDR* hdr) {
        if (hdr->hwndFrom != list_) {
            return hdr->code == NM_CUSTOMDRAW && hdr->idFrom >= kIdRegex && hdr->idFrom <= kIdExtension
                       ? DrawDialogCheckBox(reinterpret_cast<NMCUSTOMDRAW*>(hdr), pal_, font_)
                       : 0;
        }
        if (hdr->code == LVN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
            const auto row = static_cast<size_t>(di->item.iItem);
            if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0 && row < entries_.size()) {
                wcsncpy_s(di->item.pszText, static_cast<size_t>(di->item.cchTextMax),
                          CellText(entries_[row], di->item.iSubItem).c_str(), _TRUNCATE);
            }
            return 0;
        }
        if (hdr->code == NM_CUSTOMDRAW) {  // unchanged names in gray, problems in red
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && cd->nmcd.dwItemSpec < entries_.size()) {
                const RenameState state = entries_[cd->nmcd.dwItemSpec].state;
                cd->clrText = state == RenameState::Same ? pal_.subtext
                              : state == RenameState::Ok ? pal_.text
                              : pal_.dark                ? RGB(255, 130, 120)
                                                         : RGB(190, 20, 20);
            }
            return CDRF_DODEFAULT;
        }
        return 0;
    }

    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
        if (const LRESULT brush = DialogColors(msg, wParam, pal_)) {
            return brush;
        }
        switch (msg) {
        case WM_CREATE:
            CreateControls();
            return 0;
        case WM_SIZE:
            Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            const int unit = FontLineHeight(hwnd_, font_);
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = POINT{unit * 40, unit * 20};
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, theme::Brush(pal_.chrome));
            return 1;
        }
        case WM_NOTIFY:
            return OnNotify(reinterpret_cast<NMHDR*>(lParam));
        case WM_NAMES_READ: {
            const std::unique_ptr<FolderNames> names(reinterpret_cast<FolderNames*>(lParam));
            names_ = std::move(*names);
            namesRead_ = true;
            Update();
            return 0;
        }
        case WM_SYNC_DONE:
            OnDone(static_cast<size_t>(wParam));
            return 0;
        case DM_GETDEFID:  // Enter renames, from any edit box
            return MAKELRESULT(kIdRun, DC_HASDEFID);
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case kIdFind:
            case kIdReplace:
            case kIdPattern:
            case kIdStart:
                if (HIWORD(wParam) == EN_CHANGE && !creating_) {
                    Update();
                }
                return 0;
            case kIdCase:
                if (HIWORD(wParam) == CBN_SELCHANGE) {
                    Update();
                }
                return 0;
            case kIdRegex:
            case kIdMatchCase:
            case kIdExtension:
                Update();
                return 0;
            case kIdRun:
                Run();
                return 0;
            case IDCANCEL:
                DestroyWindow(hwnd_);
                return 0;
            default:
                break;
            }
            break;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    HWND list_ = nullptr;
    HFONT font_ = nullptr;
    Palette pal_{};
    bool creating_ = false;
    bool running_ = false;
    bool namesRead_ = false;
    size_t ready_ = 0;
    FolderNames names_;
    std::vector<RenameEntry> entries_;
};

}  // namespace

void ShowRenameWindow(HWND owner, HINSTANCE instance, std::vector<RenameEntry> entries, HFONT font, const Palette& pal) {
    if (!entries.empty()) {
        RenameWindow::Open(owner, instance, std::move(entries), font, pal);
    }
}
