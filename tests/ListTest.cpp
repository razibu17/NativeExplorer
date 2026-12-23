// Test bench: sort order, refresh without change, recursive search on several threads, date filter.
// Usage: ListTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
#include "DateFilter.h"
#include "IconLoader.h"
#include "ShellOps.h"
#include "Sorting.h"
#include "resource.h"
#include "TestUtil.h"

#include <clocale>
#include <random>
#include <set>

namespace {

int Sign(int x) {
    return (x > 0) - (x < 0);
}

FileItem Item(const std::wstring& name, bool isDir = false, std::uint64_t size = 0) {
    FileItem item;
    item.name = name;
    item.path = L"C:\\x\\" + name;
    item.isDir = isDir;
    item.size = size;
    return item;
}

std::wstring Sorted(std::vector<FileItem> items, int column, bool ascending) {
    FillSortKeys(items);
    std::vector<const FileItem*> rows;
    for (const auto& item : items) {
        rows.push_back(&item);
    }
    SortRows(rows, column, ascending);
    std::wstring text;
    for (const FileItem* item : rows) {
        text += item->name + L" ";
    }
    return text;
}

// The order of two lists of names, with the keys and with the function that Explorer uses.
size_t Differences(const std::vector<std::wstring>& names) {
    std::vector<std::string> keys;
    for (const auto& n : names) {
        keys.push_back(NameSortKey(n));
    }
    std::mt19937 random(1);
    size_t bad = 0;
    for (int i = 0; i < 300000; ++i) {
        const size_t a = random() % names.size();
        const size_t b = random() % names.size();
        if (Sign(StrCmpLogicalW(names[a].c_str(), names[b].c_str())) != Sign(keys[a].compare(keys[b]))) {
            ++bad;
        }
    }
    return bad;
}

void TestSorting() {
    wprintf(L"[Sorting]\n");
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    std::vector<std::wstring> names;
    for (const auto& item : EnumerateDirectory(system, true)) {
        names.push_back(item.name);
    }
    CHECK(names.size() > 500 && Differences(names) == 0, L"same order as StrCmpLogicalW: names of System32");
    const wchar_t* parts[] = {L"file", L"File", L"2", L"10", L"002", L"-", L"'", L"_", L" ", L".", L"é", L"e", L"É", L"co",
                              L"op", L"a", L"(1)", L"日本", L"ß", L"ss", L"~", L"00", L"1.5", L"!", L"#", L"œ"};
    std::mt19937 random(2);
    names.clear();
    for (int i = 0; i < 4000; ++i) {
        std::wstring name;
        for (int n = 1 + static_cast<int>(random() % 5); n > 0; --n) {
            name += parts[random() % std::size(parts)];
        }
        names.push_back(name);
    }
    CHECK(Differences(names) == 0, L"same order as StrCmpLogicalW: digits, accents, hyphens, apostrophes");
    CHECK(NameSortKey(std::wstring(5000, L'x')) < NameSortKey(std::wstring(5000, L'x') + L"y"), L"very long names");

    std::vector<FileItem> items = {Item(L"b10", false, 5), Item(L"b2", false, 5), Item(L"a", false, 9), Item(L"z", true), Item(L"c", true)};
    CHECK(Sorted(items, kColName, true) == L"c z a b2 b10 ", L"name: folders first, digits as numbers");
    CHECK(Sorted(items, kColName, false) == L"z c b10 b2 a ", L"name, reversed: folders still first");
    CHECK(Sorted(items, kColSize, true) == L"c z b2 b10 a ", L"size, then name");
    items[0].created.dwHighDateTime = 3;
    items[1].created.dwHighDateTime = 1;
    items[2].created.dwHighDateTime = 2;
    CHECK(Sorted(items, kColCreated, true) == L"c z b2 a b10 " && Sorted(items, kColCreated, false) == L"z c b10 a b2 ", L"creation date");
    items[1].attributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
    items[2].attributes = FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NORMAL;
    CHECK(FormatAttributes(items[1].attributes) == L"RA" && FormatAttributes(FILE_ATTRIBUTE_NORMAL).empty(), L"attribute letters");
    CHECK(Sorted(items, kColAttributes, true) == L"c z b10 a b2 ", L"attributes");
    items[0].width = items[0].height = 10;
    CHECK(Sorted(items, kColDimensions, true) == L"c z b10 a b2 " && Sorted(items, kColDimensions, false) == L"c z b10 a b2 ",
          L"dimensions: files without a value last in both directions");
}

void TestSameListing(const std::wstring& base) {
    wprintf(L"[Refresh]\n");
    const std::wstring dir = JoinPath(base, L"refresh");
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW(JoinPath(dir, L"sub").c_str(), nullptr);
    WriteBytes(JoinPath(dir, L"a.txt"), "one");
    WriteBytes(JoinPath(dir, L"b.txt"), "two");
    const auto before = EnumerateDirectory(dir, true);
    auto computed = before;
    for (auto& item : computed) {
        item.size = item.isDir ? 1234 : item.size;  // folder size computed on demand
    }
    CHECK(before.size() == 3 && SameListing(computed, EnumerateDirectory(dir, true)), L"nothing changed, folder size kept");
    SetFileAttributesW(JoinPath(dir, L"a.txt").c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(!SameListing(before, EnumerateDirectory(dir, true)), L"attribute changed");
    SetFileAttributesW(JoinPath(dir, L"a.txt").c_str(), FILE_ATTRIBUTE_ARCHIVE);
    CHECK(SameListing(before, EnumerateDirectory(dir, true)), L"attribute restored");
    WriteBytes(JoinPath(dir, L"b.txt"), "longer");
    CHECK(!SameListing(before, EnumerateDirectory(dir, true)), L"content changed");
    const auto changed = EnumerateDirectory(dir, true);
    MoveFileW(JoinPath(dir, L"b.txt").c_str(), JoinPath(dir, L"B.txt").c_str());
    CHECK(!SameListing(changed, EnumerateDirectory(dir, true)), L"only the case of a name changed");
    const auto renamed = EnumerateDirectory(dir, true);
    DeleteFileW(JoinPath(dir, L"B.txt").c_str());
    CHECK(!SameListing(renamed, EnumerateDirectory(dir, true)), L"file deleted");
}

std::multiset<std::wstring> Search(const std::wstring& root, const wchar_t* query, int threads, size_t limit, SearchStats* stats,
                                   std::atomic<bool>* cancel, bool cancelAtOnce = false) {
    std::multiset<std::wstring> found;
    const NameMatcher matcher(query, false);
    SearchTree(
        root, matcher, true, *cancel, limit,
        [&](std::vector<FileItem>&& items) {  // one call at a time: no lock
            for (const auto& item : items) {
                found.insert(item.path);
            }
            if (cancelAtOnce) {
                *cancel = true;
            }
        },
        stats, threads);
    return found;
}

void TestSearch(const std::wstring& base) {
    wprintf(L"[Search]\n");
    const std::wstring root = JoinPath(base, L"tree");
    CreateDirectoryW(root.c_str(), nullptr);
    size_t files = 0;
    for (int i = 0; i < 12; ++i) {
        std::wstring dir = JoinPath(root, L"d" + std::to_wstring(i));
        for (int depth = 0; depth < 8; ++depth) {
            CreateDirectoryW(dir.c_str(), nullptr);
            for (int f = 0; f < 8; ++f, ++files) {
                WriteBytes(JoinPath(dir, (f % 2 ? L"hit" : L"other") + std::to_wstring(f) + L".txt"), "x");
            }
            dir = JoinPath(dir, L"s" + std::to_wstring(depth));
        }
    }
    // A link back to the root would loop for ever if it were followed.
    const std::wstring command = L"cmd.exe /c mklink /J \"" + JoinPath(root, L"d0\\loop") + L"\" \"" + root + L"\" >nul";
    _wsystem(command.c_str());
    CHECK(Exists(JoinPath(root, L"d0\\loop")), L"junction created");

    std::atomic<bool> cancel{false};
    SearchStats one;
    const auto expected = Search(root, L"hit", 1, 50000, &one, &cancel);
    CHECK(expected.size() == files / 2 && one.found == expected.size() && !one.truncated && one.scannedDirs == 97, L"one thread");
    bool same = true;
    for (int round = 0; round < 40; ++round) {
        SearchStats four;
        same = same && Search(root, L"hit", 4, 50000, &four, &cancel) == expected && four.found == one.found &&
               four.scannedDirs == one.scannedDirs && !four.truncated;
    }
    CHECK(same, L"four threads, 40 times: same files, same number of folders");
    bool limited = true;
    for (int round = 0; round < 40; ++round) {
        SearchStats s;
        const auto found = Search(root, L"hit", 4, 50, &s, &cancel);
        limited = limited && found.size() == 50 && s.found == 50 && s.truncated &&
                  std::includes(expected.begin(), expected.end(), found.begin(), found.end());
    }
    CHECK(limited, L"limit: exactly 50 results, all valid");
    SearchStats automatic;
    CHECK(Search(root, L"hit", 0, 50000, &automatic, &cancel) == expected, L"number of threads chosen from the drive");
    SearchStats stopped;
    wchar_t windows[MAX_PATH];
    GetWindowsDirectoryW(windows, MAX_PATH);
    const ULONGLONG start = GetTickCount64();
    Search(windows, L"*", 4, SIZE_MAX, &stopped, &cancel, true);
    CHECK(GetTickCount64() - start < 3000 && !stopped.truncated, L"cancelled during a long search");
    RemoveDirectoryW(JoinPath(root, L"d0\\loop").c_str());  // the junction only
}

// Local time as shown in the Date modified column.
FILETIME Local(int year, int month, int day, int hour, int minute, int second) {
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(year);
    st.wMonth = static_cast<WORD>(month);
    st.wDay = static_cast<WORD>(day);
    st.wHour = static_cast<WORD>(hour);
    st.wMinute = static_cast<WORD>(minute);
    st.wSecond = static_cast<WORD>(second);
    FILETIME local{};
    FILETIME utc{};
    SystemTimeToFileTime(&st, &local);
    LocalFileTimeToFileTime(&local, &utc);
    return utc;
}

void TestDates() {
    wprintf(L"[Date filter]\n");
    const FILETIME now = Local(2026, 3, 1, 15, 30, 0);
    auto in = [&](const wchar_t* text, const FILETIME& t) {
        std::uint64_t from = 0;
        std::uint64_t to = 0;
        return ParseDateFilter(text, now, &from, &to) && FileTimeValue(t) >= from && FileTimeValue(t) < to;
    };
    const FILETIME firstToday = Local(2026, 3, 1, 0, 0, 0);
    const FILETIME lastYesterday = Local(2026, 2, 28, 23, 59, 59);
    const FILETIME lastToday = Local(2026, 3, 1, 23, 59, 59);
    const FILETIME tomorrow = Local(2026, 3, 2, 0, 0, 0);
    for (const wchar_t* word : {L"today", L"Aujourd'hui", L"aujourd’hui", L"2026-03-01"}) {
        CHECK(in(word, firstToday) && in(word, lastToday) && !in(word, lastYesterday) && !in(word, tomorrow), word);
    }
    for (const wchar_t* word : {L"yesterday", L"HIER", L"2026-02-28"}) {
        CHECK(in(word, lastYesterday) && in(word, Local(2026, 2, 28, 0, 0, 0)) && !in(word, firstToday) &&
                  !in(word, Local(2026, 2, 27, 23, 59, 59)), word);
    }
    for (const wchar_t* word : {L"7d", L"7j"}) {
        CHECK(in(word, Local(2026, 2, 22, 0, 0, 0)) && !in(word, Local(2026, 2, 21, 23, 59, 59)) && in(word, now), word);
    }
    CHECK(in(L"2026-02", lastYesterday) && !in(L"2026-02", firstToday) && !in(L"2026-02", Local(2026, 1, 31, 23, 59, 59)), L"month");
    CHECK(in(L"2025-12", Local(2025, 12, 31, 23, 59, 59)) && !in(L"2025-12", Local(2026, 1, 1, 0, 0, 0)), L"December");
    CHECK(in(L"2025", Local(2025, 1, 1, 0, 0, 0)) && in(L"2025", Local(2025, 12, 31, 23, 59, 59)) &&
              !in(L"2025", Local(2026, 1, 1, 0, 0, 0)), L"year");
    CHECK(in(L"2024-02-29", Local(2024, 2, 29, 12, 0, 0)), L"leap day");
    CHECK(in(L"2026-02-27..2026-02-28", lastYesterday) && !in(L"2026-02-27..2026-02-28", firstToday) &&
              in(L"2026-01..today", firstToday), L"ranges include their last day");
    CHECK(!in(L">2026-02-28", lastYesterday) && in(L">2026-02-28", firstToday) && in(L">=2026-02-28", lastYesterday), L"> and >=");
    CHECK(!in(L"<2026-03-01", firstToday) && in(L"<2026-03-01", lastYesterday) && in(L"<=2026-03-01", lastToday) &&
              !in(L"<=2026-03-01", tomorrow), L"< and <=");
    std::uint64_t from = 0;
    std::uint64_t to = 0;
    bool refused = true;
    for (const wchar_t* bad : {L"", L"soon", L"2026-13", L"2026-00", L"2026-02-30", L"2025-02-29", L"26-01-01", L"2026/01/01", L">", L"d", L"-7d",
                               L"2026-03..2026-01", L"..", L"2026..", L"2026-1", L"2026-01-01x", L"0000", L"99999999d"}) {
        if (ParseDateFilter(bad, now, &from, &to)) {
            wprintf(L"       accepted: %s\n", bad);
            refused = false;
        }
    }
    CHECK(refused, L"invalid values refused");

    const FILETIME old = Local(2020, 5, 5, 12, 0, 0);
    NameMatcher m(L"report date:2020 ext:pdf", false);
    CHECK(m.Valid() && m.Match(L"my report.pdf", false, 0, &old) && !m.Match(L"my report.pdf", false, 0, &now) &&
              !m.Match(L"other.pdf", false, 0, &old) && !m.Match(L"report.txt", false, 0, &old), L"date: with a name and ext:");
    NameMatcher d(L"DATE:2020", false);
    CHECK(!d.Empty() && d.Match(L"folder", true, 0, &old) && !d.Match(L"folder", true, 0, &now), L"date: also finds folders");
    const FILETIME none{};
    NameMatcher before(L"date:<2026", false);
    CHECK(!before.Match(L"a", false) && !before.Match(L"a", false, 0, &none), L"no date: never found");
    NameMatcher bad(L"date:soon", false);
    CHECK(!bad.Valid() && !bad.Match(L"a", false, 0, &old), L"invalid date reported, matches nothing");
    NameMatcher regex(L"^IMG date:2020", true);
    CHECK(regex.Match(L"IMG_1.jpg", false, 0, &old) && !regex.Match(L"x_IMG", false, 0, &old), L"date: + regex");
}

void TestIcons(const std::wstring& base) {
    wprintf(L"[Icons]\n");
    FileItem program = Item(L"app.exe");
    FileItem text = Item(L"a.txt");
    FileItem packed = Item(L"app.exe");
    FileItem online = Item(L"app.exe");
    online.attributes = FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    program.path = JoinPath(base, L"app.exe");
    FillShellInfo(program);
    FillShellInfo(text);
    FillShellInfo(packed, false);
    FillShellInfo(online);
    CHECK(program.ownIcon && program.iconIndex == packed.iconIndex && !program.typeName.empty(), L"program: icon of the type first");
    CHECK(!text.ownIcon && !packed.ownIcon && !online.ownIcon, L"file never opened: text, inside an archive, online-only");
}

}  // namespace

// A named pipe of this program, reached through \\localhost, plays the part of a server.
class FakeServer {
public:
    explicit FakeServer(const std::wstring& name) {
        pipe_ = CreateNamedPipeW((L"\\\\.\\pipe\\" + name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 4, 100, 100, 0, nullptr);
        o_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ConnectNamedPipe(pipe_, &o_);
    }
    ~FakeServer() {
        CancelIo(pipe_);
        CloseHandle(pipe_);
        CloseHandle(o_.hEvent);
    }
    bool Contacted() const { return WaitForSingleObject(o_.hEvent, 1000) == WAIT_OBJECT_0; }

private:
    HANDLE pipe_ = nullptr;
    OVERLAPPED o_{};
};

void MakeShortcut(const std::wstring& path, const wchar_t* target, const wchar_t* icon, const wchar_t* arguments = L"") {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.Put()))) &&
        SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(file.Put())))) {
        link->SetPath(target);
        link->SetArguments(arguments);
        if (icon) {
            link->SetIconLocation(icon, 0);
        }
        file->Save(path.c_str(), TRUE);
    }
}

std::string Utf16(const std::string& s) {
    std::string out = "\xFF\xFE";
    for (const char c : s) {
        out += c;
        out += '\0';
    }
    return out;
}

void TestIconServers(const std::wstring& base) {
    wprintf(L"[Icons that name a server]\n");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring dir = JoinPath(base, L"servers");
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring remote = JoinPath(dir, L"remote.lnk");
    const std::wstring local = JoinPath(dir, L"local.lnk");
    MakeShortcut(remote, L"C:\\Windows\\notepad.exe", L"\\\\localhost\\pipe\\ne-test-icon.ico");
    MakeShortcut(local, L"C:\\Windows\\notepad.exe", nullptr, L"--app=https://example.com/a?b=c");

    const HWND hwnd = CreateWindowExW(0, L"Static", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    IconLoader loader;
    loader.Start(hwnd);
    auto icon = [&](const std::wstring& path) {
        loader.Request({path, L"k"});
        for (const ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end; Sleep(10)) {
            MSG msg{};
            if (PeekMessageW(&msg, hwnd, WM_ICON_DONE, WM_ICON_DONE, PM_REMOVE)) {
                const std::unique_ptr<IconResult> r(reinterpret_cast<IconResult*>(msg.lParam));
                return r->icon;
            }
        }
        return -2;
    };
    {
        const FakeServer server(L"ne-test-icon.ico");
        CHECK(icon(remote) == -1 && !server.Contacted(), L"shortcut with its icon on a server: generic icon, server not contacted");
    }
    CHECK(icon(local) >= 0, L"local shortcut: own icon");
    {
        const FakeServer server(L"ne-test-icon.ico");
        SHFILEINFOW sfi{};
        SHGetFileInfoW(remote.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
        // Depends on Windows (file sharing service): not a failure.
        wprintf(server.Contacted() ? L"  (without the check, Windows contacts the server)\n" : L"  NOTE: Windows does not contact the server here, even without the check\n");
    }
    loader.Stop();
    DestroyWindow(hwnd);

    MakeShortcut(JoinPath(dir, L"target.lnk"), L"\\\\localhost\\pipe\\x.exe", nullptr);
    CHECK(IconMayContactServer(JoinPath(dir, L"target.lnk")), L"target on a server");
    const std::string url = "[InternetShortcut]\r\nURL=https://example.com/a\r\nIconFile=";
    const std::pair<std::string, bool> contents[] = {
        {url + "C:\\icons\\a.ico", false}, {url + "C:\\Sync\\a.ico", false}, {url + "\\\\server\\a.ico", true},
        {url + "//server/a.ico", true},    {url + "\\/server\\a.ico", true}, {url + "file://server/a.ico", true},
        {url + "\\??\\UNC\\server\\a.ico", true}, {url + "HTTP://example.com/a.ico", false},
        {url + "C:\\a.ico\r\n[InternetShortcut.W]\r\nIconFile=+AFwAXA-server+AFw-a.ico", true},
        {std::string((1 << 20) + 1, 'x'), true}, {"", false}};
    bool ok = true;
    const std::wstring file = JoinPath(dir, L"test.url");
    for (const auto& [content, expected] : contents) {
        WriteBytes(file, content);
        ok = ok && IconMayContactServer(file) == expected;
        WriteBytes(file, Utf16(content));
        ok = ok && IconMayContactServer(file) == expected;
        WriteBytes(file, "x" + Utf16(content));  // characters at odd positions
        ok = ok && IconMayContactServer(file) == expected;
        if (!ok) {
            wprintf(L"  wrong answer for: %hs\n", content.substr(0, 100).c_str());
            break;
        }
    }
    CHECK(ok, L".url: servers found, in every form and encoding");
    WriteBytes(JoinPath(dir, L"desktop.ini"), "[ViewState]\r\nLogo=\\\\server\\a.jpg\r\n");
    WriteBytes(JoinPath(dir, L"notes.txt"), "\\\\server\\a.jpg");
    CHECK(IconMayContactServer(JoinPath(dir, L"desktop.ini")) && !IconMayContactServer(JoinPath(dir, L"notes.txt")), L"desktop.ini checked, other types not concerned");
    WriteBytes(local + L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
    CHECK(IconMayContactServer(local), L"shortcut from the Internet: always the generic icon");
    if (SUCCEEDED(co)) {
        CoUninitialize();
    }
}

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage: ListTest.exe <empty work folder>\n");
        return 2;
    }
    OleInitialize(nullptr);
    const std::wstring base = argv[1];
    TestSorting();
    TestSameListing(base);
    TestSearch(base);
    TestDates();
    TestIcons(base);
    TestIconServers(base);
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
