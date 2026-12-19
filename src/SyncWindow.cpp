#include "SyncWindow.h"

#include "Dialogs.h"
#include "FolderSync.h"
#include "ShellOps.h"

#include <process.h>
#include <vssym32.h>

namespace {

constexpr wchar_t kSyncClass[] = L"NativeExplorerSync";
constexpr UINT WM_SCAN_DONE = WM_APP + 200;  // wParam: scan number, lParam: SyncResult*
constexpr UINT_PTR kScanTimer = 1;
enum : int { kIdList = 100, kIdRoots, kIdStatus, kIdSubfolders, kIdContent, kIdMirror, kIdShowSame, kIdCompare, kIdRun };
enum : int { kName, kLeftSize, kLeftDate, kAction, kRightSize, kRightDate };

// Shared by the window and its worker thread: whichever ends last frees it.
struct ScanJob {
    std::atomic<bool> cancel{false};
    std::atomic<std::uint64_t> scanned{0};
    std::wstring left;
    std::wstring right;
    SyncOptions options;
    WPARAM number = 0;
    HWND hwnd = nullptr;
};

unsigned __stdcall ScanThread(void* p) {
    std::unique_ptr<std::shared_ptr<ScanJob>> holder(static_cast<std::shared_ptr<ScanJob>*>(p));
    ScanJob& job = **holder;
    auto r = std::make_unique<SyncResult>(CompareTrees(job.left, job.right, job.options, job.cancel, &job.scanned));
    if (!job.cancel && PostMessageW(job.hwnd, WM_SCAN_DONE, job.number, reinterpret_cast<LPARAM>(r.get()))) {
        r.release();
    }
    return 0;
}

class SyncWindow {
public:
    static void Open(HWND owner, HINSTANCE instance, const std::wstring& left, const std::wstring& right, HFONT font,
                     const Palette& pal) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = WndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
            wc.lpszClassName = kSyncClass;
            registered = RegisterClassExW(&wc) != 0;
        }
        auto self = std::make_unique<SyncWindow>();
        self->owner_ = owner;
        self->pal_ = pal;
        self->left_ = left;
        self->right_ = right;
        LOGFONTW lf{};
        GetObjectW(font, sizeof(lf), &lf);
        self->font_ = CreateFontIndirectW(&lf);  // own copy: the main window may replace its font
        // From here on the window owns the object (deleted in WM_NCDESTROY).
        SyncWindow* w = self.release();
        HWND hwnd = CreateWindowExW(0, kSyncClass, T(S::SyncTitle), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 0, 0, owner,
                                    nullptr, instance, w);
        if (!hwnd) {
            return;
        }
        const int unit = FontLineHeight(hwnd, w->font_);
        CenterOnOwner(hwnd, owner, unit * 62, unit * 34);
        ShowWindow(hwnd, SW_SHOW);
        SetFocus(w->list_);
        w->Compare();
    }

    ~SyncWindow() { DeleteObject(font_); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* self = static_cast<SyncWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<SyncWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        if (msg == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (self->job_) {
                self->job_->cancel = true;
            }
            delete self;
            return 0;
        }
        return self->Handle(msg, wParam, lParam);
    }

    // The header sends its drawing notifications to the list: light text in dark mode.
    static LRESULT CALLBACK ListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref) {
        if (m == WM_NOTIFY && reinterpret_cast<NMHDR*>(l)->code == NM_CUSTOMDRAW) {
            const auto* self = reinterpret_cast<SyncWindow*>(ref);
            const auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(l);
            if (self->pal_.dark && cd->dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (self->pal_.dark && cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                SetTextColor(cd->hdc, self->pal_.text);
                return CDRF_DODEFAULT;
            }
        } else if (m == WM_NCDESTROY) {
            RemoveWindowSubclass(h, ListProc, id);
        }
        return DefSubclassProc(h, m, w, l);
    }

    HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd_, GWLP_HINSTANCE)), nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        return h;
    }

    bool Checked(int id) const { return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED; }

    void CreateControls() {
        MarkAsDialog(hwnd_);
        Child(L"STATIC", (left_ + L"   ↔   " + right_).c_str(), SS_NOPREFIX | SS_ENDELLIPSIS, kIdRoots);
        for (const auto& [id, label] : {std::pair<int, S>{kIdSubfolders, S::BtnSubfolders}, {kIdContent, S::SyncContent},
                                        {kIdMirror, S::SyncMirror}, {kIdShowSame, S::SyncShowSame}}) {
            Child(L"BUTTON", T(label), WS_TABSTOP | BS_AUTOCHECKBOX, id);
        }
        CheckDlgButton(hwnd_, kIdSubfolders, BST_CHECKED);
        list_ = Child(WC_LISTVIEWW, L"", WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS, kIdList);
        ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
        SetWindowSubclass(list_, ListProc, 1, reinterpret_cast<DWORD_PTR>(this));
        const int unit = FontLineHeight(hwnd_, font_);
        struct Column {
            S text;
            int width;
            int format;
        };
        const Column columns[] = {{S::ColName, 18, LVCFMT_LEFT},      {S::SyncLeftSize, 6, LVCFMT_RIGHT},
                                  {S::SyncLeftDate, 10, LVCFMT_LEFT}, {S::SyncAction, 9, LVCFMT_CENTER},
                                  {S::SyncRightSize, 6, LVCFMT_RIGHT}, {S::SyncRightDate, 10, LVCFMT_LEFT}};
        for (int i = 0; i < static_cast<int>(std::size(columns)); ++i) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.fmt = columns[i].format;
            col.cx = columns[i].width * unit;
            col.pszText = const_cast<LPWSTR>(T(columns[i].text));
            ListView_InsertColumn(list_, i, &col);
        }
        Child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, kIdStatus);
        Child(L"BUTTON", T(S::SyncCompare), WS_TABSTOP | BS_PUSHBUTTON, kIdCompare);
        Child(L"BUTTON", T(S::SyncRun), WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, kIdRun);
        Child(L"BUTTON", T(S::BtnClose), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
        ThemeDialog(hwnd_, pal_);
        theme::ApplyControl(ListView_GetHeader(list_), pal_.dark, L"ItemsView", L"DarkMode_ItemsView");
        ListView_SetBkColor(list_, pal_.window);
        ListView_SetTextBkColor(list_, pal_.window);
        ListView_SetTextColor(list_, pal_.text);
    }

    int TextWidth(const std::wstring& text) const {
        HDC hdc = GetDC(hwnd_);
        HGDIOBJ old = SelectObject(hdc, font_);
        SIZE size{};
        GetTextExtentPoint32W(hdc, text.c_str(), static_cast<int>(text.size()), &size);
        SelectObject(hdc, old);
        ReleaseDC(hwnd_, hdc);
        return size.cx;
    }

    void Layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int unit = FontLineHeight(hwnd_, font_);
        const int pad = unit / 2;
        const int btnH = unit + unit * 3 / 4;
        int y = pad;
        MoveWindow(GetDlgItem(hwnd_, kIdRoots), pad, y, rc.right - pad * 2, unit + 2, TRUE);
        y += unit + pad;
        int x = pad;
        for (int id : {+kIdSubfolders, +kIdContent, +kIdMirror, +kIdShowSame}) {
            HWND h = GetDlgItem(hwnd_, id);
            wchar_t text[200]{};
            GetWindowTextW(h, text, 200);
            const int w = TextWidth(text) + unit * 2;
            if (x > pad && x + w > rc.right - pad) {
                x = pad;  // next line in a narrow window
                y += unit + pad;
            }
            MoveWindow(h, x, y, w, unit + 4, TRUE);
            x += w + pad;
        }
        y += unit + pad + 4;
        const int top = rc.bottom - pad - btnH;
        int right = rc.right - pad;
        for (int id : {IDCANCEL + 0, +kIdRun, +kIdCompare}) {
            HWND h = GetDlgItem(hwnd_, id);
            wchar_t text[100]{};
            GetWindowTextW(h, text, 100);
            const int w = std::max(unit * 6, TextWidth(text) + unit * 2);
            MoveWindow(h, right - w, top, w, btnH, TRUE);
            right -= w + pad;
        }
        MoveWindow(GetDlgItem(hwnd_, kIdStatus), pad, top + (btnH - unit) / 2, std::max(0, right - pad), unit + 2, TRUE);
        MoveWindow(list_, pad, y, rc.right - pad * 2, std::max(0, top - pad - y), TRUE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void SetStatus(const std::wstring& text) { SetDlgItemTextW(hwnd_, kIdStatus, text.c_str()); }

    void Compare() {
        if (running_) {
            return;
        }
        if (job_) {
            job_->cancel = true;
        }
        job_ = std::make_shared<ScanJob>();
        job_->left = left_;
        job_->right = right_;
        job_->options.subfolders = Checked(kIdSubfolders);
        job_->options.content = Checked(kIdContent);
        job_->hwnd = hwnd_;
        job_->number = ++scanNumber_;
        scanning_ = true;
        items_.clear();
        unread_ = 0;
        ShowItems();
        auto* holder = new std::shared_ptr<ScanJob>(job_);
        const uintptr_t th = _beginthreadex(nullptr, 0, ScanThread, holder, 0, nullptr);
        if (!th) {
            delete holder;
            scanning_ = false;
            SetStatus(T(S::OpStartFailed));
            return;
        }
        CloseHandle(reinterpret_cast<HANDLE>(th));
        SetTimer(hwnd_, kScanTimer, 150, nullptr);
        UpdateState();
    }

    void OnScanDone(WPARAM number, std::unique_ptr<SyncResult> r) {
        if (number != scanNumber_ || !scanning_) {
            return;  // a newer comparison is running
        }
        KillTimer(hwnd_, kScanTimer);
        scanning_ = false;
        items_ = std::move(r->items);
        unread_ = r->unread.size();
        ApplyDefaults();
        ShowItems();
        UpdateState();
        if (r->error) {
            SetStatus(Fmt(S::CannotOpenFolderFmt, SystemErrorText(r->error).c_str()));
        }
    }

    void ApplyDefaults() {
        const bool mirror = Checked(kIdMirror);
        for (auto& it : items_) {
            it.action = DefaultAction(it.state, mirror);
        }
    }

    void ShowItems() {
        const bool all = Checked(kIdShowSame);
        shown_.clear();
        for (size_t i = 0; i < items_.size(); ++i) {
            if (all || items_[i].state != SyncState::Same) {
                shown_.push_back(i);
            }
        }
        ListView_SetItemState(list_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemCountEx(list_, static_cast<int>(shown_.size()), 0);
        InvalidateRect(list_, nullptr, TRUE);
    }

    void UpdateState() {
        const SyncTotals t = CountActions(items_);
        EnableWindow(GetDlgItem(hwnd_, kIdRun), !scanning_ && !running_ && !t.Empty());
        EnableWindow(GetDlgItem(hwnd_, kIdCompare), !running_);
        for (int id : {+kIdSubfolders, +kIdContent, +kIdMirror}) {
            EnableWindow(GetDlgItem(hwnd_, id), !running_);
        }
        if (running_) {
            SetStatus(T(S::SyncRunning));
            return;
        }
        if (scanning_) {
            SetStatus(Fmt(S::SyncScanningFmt, static_cast<unsigned long long>(job_->scanned.load())));
            return;
        }
        std::wstring s;
        if (shown_.empty() && t.Empty()) {
            s = T(S::SyncIdentical);
        } else {
            s = Fmt(S::SyncCountsFmt, t.create, t.replace, t.remove, FormatSize(t.bytes).c_str());
        }
        if (unread_) {
            s = Fmt(S::SyncUnreadFmt, unread_) + L"   —   " + s;
        }
        SetStatus(s);
    }

    std::wstring ActionText(const SyncItem& it) const {
        switch (it.action) {
        case SyncAction::ToRight:
            return L"→";
        case SyncAction::ToLeft:
            return L"←";
        case SyncAction::DeleteLeft:
            return T(S::SyncDeleteLeft);
        case SyncAction::DeleteRight:
            return T(S::SyncDeleteRight);
        default:
            return it.state == SyncState::Same ? L"=" : it.state == SyncState::Blocked ? T(S::SyncBlocked) : L"≠";
        }
    }

    std::wstring CellText(const SyncItem& it, int column) const {
        const bool left = column == kLeftSize || column == kLeftDate;
        const SyncSide& side = left ? it.left : it.right;
        switch (column) {
        case kName:
            return it.rel;
        case kAction:
            return ActionText(it);
        case kLeftSize:
        case kRightSize:
            return !side.stamp.exists ? L"" : side.link ? T(S::SyncLink) : side.isDir ? T(S::PreviewFolder) : FormatSize(side.stamp.size);
        default:
            return side.stamp.exists ? FormatFileTime(side.stamp.time) : L"";
        }
    }

    // Changes the action of the clicked item, or of the whole selection if it is part of it.
    void Cycle(int row) {
        if (row < 0 || row >= static_cast<int>(shown_.size()) || running_ || scanning_) {
            return;
        }
        const SyncAction next = NextAction(items_[shown_[static_cast<size_t>(row)]]);
        std::vector<int> rows{row};
        if (ListView_GetItemState(list_, row, LVIS_SELECTED) & LVIS_SELECTED) {
            for (int i = -1; (i = ListView_GetNextItem(list_, i, LVNI_SELECTED)) != -1;) {
                rows.push_back(i);
            }
        }
        for (int i : rows) {
            SyncItem& it = items_[shown_[static_cast<size_t>(i)]];
            SyncItem probe = it;
            for (int k = 0; k < 3; ++k) {  // only if this action exists for the item
                if (probe.action == next) {
                    it.action = next;
                    break;
                }
                probe.action = NextAction(probe);
            }
        }
        InvalidateRect(list_, nullptr, FALSE);
        UpdateState();
    }

    void Run() {
        const SyncTotals t = CountActions(items_);
        if (running_ || scanning_ || t.Empty()) {
            return;
        }
        std::wstring text = left_ + L"\n" + right_ + L"\n\n" +
                            Fmt(S::SyncConfirmFmt, t.create, t.replace, t.remove, FormatSize(t.bytes).c_str());
        if (t.replaceNewer) {
            text += L"\n\n" + Fmt(S::SyncNewerFmt, t.replaceNewer);
        }
        if (t.replace) {
            text += std::wstring(L"\n\n") + T(S::SyncNoUndo);
        }
        if (t.remove) {
            text += std::wstring(L"\n\n") + T(S::SyncRemoveNote);
        }
        text += std::wstring(L"\n\n") + T(S::SyncAsk);
        const HWND self = hwnd_;  // the main window can be closed, and this object deleted, while the question is open
        const UINT icon = t.remove || t.replaceNewer ? MB_ICONWARNING : MB_ICONQUESTION;
        if (MessageBoxW(hwnd_, text.c_str(), T(S::SyncTitle), MB_YESNO | icon | (t.remove || t.replaceNewer ? MB_DEFBUTTON2 : 0)) != IDYES ||
            !IsWindow(self)) {
            return;
        }
        auto req = std::make_unique<FileOpRequest>(BuildSyncRequest(left_, right_, items_));
        req->replyTo = hwnd_;
        running_ = true;
        UpdateState();
        if (!SendMessageW(owner_, WM_SYNC_START, 0, reinterpret_cast<LPARAM>(req.release()))) {
            running_ = false;
            UpdateState();
        }
    }

    void OnDone(size_t changed, size_t notRemoved) {
        running_ = false;
        UpdateState();
        std::wstring text;
        if (changed) {
            text = Fmt(S::SyncChangedFmt, changed);
        }
        if (notRemoved) {
            text += (text.empty() ? L"" : L"\n\n") + Fmt(S::SyncNotRemovedFmt, notRemoved);
        }
        const HWND self = hwnd_;
        if (!text.empty()) {
            MessageBoxW(self, text.c_str(), T(S::SyncTitle), MB_OK | MB_ICONWARNING);
        }
        if (IsWindow(self)) {
            Compare();
        }
    }

    // Themed check boxes ignore the text color: in dark mode they are drawn here.
    LRESULT DrawCheckBox(const NMCUSTOMDRAW* cd) const {
        if (!pal_.dark || cd->dwDrawStage != CDDS_PREPAINT) {
            return CDRF_DODEFAULT;
        }
        HWND h = cd->hdr.hwndFrom;
        RECT rc = cd->rc;
        FillRect(cd->hdc, &rc, theme::Brush(pal_.chrome));
        const bool checked = Button_GetCheck(h) == BST_CHECKED;
        const bool disabled = !IsWindowEnabled(h);
        const int box = FontLineHeight(h, font_) * 4 / 5;
        RECT mark{rc.left, rc.top + (rc.bottom - rc.top - box) / 2, rc.left + box, 0};
        mark.bottom = mark.top + box;
        if (HTHEME theme = OpenThemeData(h, L"Button")) {
            const int base = checked ? CBS_CHECKEDNORMAL : CBS_UNCHECKEDNORMAL;
            const int state = base + (disabled ? 3 : (cd->uItemState & CDIS_SELECTED) ? 2 : (cd->uItemState & CDIS_HOT) ? 1 : 0);
            DrawThemeBackground(theme, cd->hdc, BP_CHECKBOX, state, &mark, nullptr);
            CloseThemeData(theme);
        }
        wchar_t text[200]{};
        GetWindowTextW(h, text, 200);
        rc.left = mark.right + box / 3;
        HGDIOBJ old = SelectObject(cd->hdc, font_);
        SetBkMode(cd->hdc, TRANSPARENT);
        SetTextColor(cd->hdc, disabled ? pal_.subtext : pal_.text);
        DrawTextW(cd->hdc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (cd->uItemState & CDIS_FOCUS) {
            DrawFocusRect(cd->hdc, &rc);
        }
        SelectObject(cd->hdc, old);
        return CDRF_SKIPDEFAULT;
    }

    LRESULT OnNotify(NMHDR* hdr) {
        if (hdr->hwndFrom != list_) {
            return hdr->code == NM_CUSTOMDRAW && hdr->idFrom >= kIdSubfolders && hdr->idFrom <= kIdShowSame
                       ? DrawCheckBox(reinterpret_cast<NMCUSTOMDRAW*>(hdr))
                       : 0;
        }
        switch (hdr->code) {
        case LVN_GETDISPINFOW: {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
            const int row = di->item.iItem;
            if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0 && row >= 0 &&
                row < static_cast<int>(shown_.size())) {
                wcsncpy_s(di->item.pszText, static_cast<size_t>(di->item.cchTextMax),
                          CellText(items_[shown_[static_cast<size_t>(row)]], di->item.iSubItem).c_str(), _TRUNCATE);
            }
            return 0;
        }
        case NM_CLICK:
        case NM_DBLCLK: {
            const auto* click = reinterpret_cast<NMITEMACTIVATE*>(hdr);
            if (click->iSubItem == kAction) {
                Cycle(click->iItem);
            }
            return 0;
        }
        case LVN_KEYDOWN:
            if (reinterpret_cast<NMLVKEYDOWN*>(hdr)->wVKey == VK_SPACE) {
                Cycle(ListView_GetNextItem(list_, -1, LVNI_FOCUSED));
            }
            return 0;
        default:
            return 0;
        }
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
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = POINT{unit * 36, unit * 16};
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, theme::Brush(pal_.chrome));
            return 1;
        }
        case WM_TIMER:
            if (scanning_) {
                UpdateState();
            }
            return 0;
        case WM_NOTIFY:
            return OnNotify(reinterpret_cast<NMHDR*>(lParam));
        case WM_SCAN_DONE:
            OnScanDone(wParam, std::unique_ptr<SyncResult>(reinterpret_cast<SyncResult*>(lParam)));
            return 0;
        case WM_SYNC_DONE:
            OnDone(static_cast<size_t>(wParam), static_cast<size_t>(lParam));
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case kIdSubfolders:
            case kIdContent:
            case kIdCompare:
                Compare();
                return 0;
            case kIdMirror:
                ApplyDefaults();
                InvalidateRect(list_, nullptr, FALSE);
                UpdateState();
                return 0;
            case kIdShowSame:
                ShowItems();
                UpdateState();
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
    std::wstring left_;
    std::wstring right_;
    bool scanning_ = false;
    bool running_ = false;
    WPARAM scanNumber_ = 0;
    size_t unread_ = 0;
    std::shared_ptr<ScanJob> job_;
    std::vector<SyncItem> items_;
    std::vector<size_t> shown_;  // indices in items_
};

}  // namespace

void ShowSyncWindow(HWND owner, HINSTANCE instance, const std::wstring& left, const std::wstring& right, HFONT font,
                    const Palette& pal) {
    SyncWindow::Open(owner, instance, left, right, font, pal);
}
