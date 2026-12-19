// Test bench: batch rename (rules, checks, order of the steps, execution and undo).
// Usage: RenameTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
#include "FileOps.h"
#include "RenamePlan.h"
#include "TestUtil.h"

#include <clocale>

extern bool g_testEngine;
extern int g_testStopAfter;  // FileOps.cpp, test builds only

namespace {

void Check(const std::wstring& what, bool ok) {
    CHECK(ok, what.c_str());
}

std::unique_ptr<FileOpResult> Perform(FileOpRequest request) {
    static HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    FileOpManager ops;
    if (!ops.Start(hwnd, std::move(request))) {
        return nullptr;
    }
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_FILEOP_DONE) {
            return std::unique_ptr<FileOpResult>(reinterpret_cast<FileOpResult*>(msg.lParam));
        }
        DispatchMessageW(&msg);
    }
    return nullptr;
}

void Put(const std::wstring& path, const std::string& data) {
    SHCreateDirectoryExW(nullptr, ParentPath(path).c_str(), nullptr);
    WriteBytes(path, data);
}

std::string Get(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return "<missing>";
    }
    char buf[256]{};
    DWORD n = 0;
    ReadFile(h, buf, sizeof(buf), &n, nullptr);
    CloseHandle(h);
    return std::string(buf, n);
}

// "name=content|…" of a folder and its subfolders, sorted.
std::wstring Tree(const std::wstring& dir, const std::wstring& prefix = {}) {
    std::vector<std::wstring> lines;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") {
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            lines.push_back(prefix + name + L"\\|" + Tree(JoinPath(dir, name), prefix + name + L"\\"));
        } else {
            const std::string data = Get(JoinPath(dir, name));
            lines.push_back(prefix + name + L"=" + std::wstring(data.begin(), data.end()) + L"|");
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(lines.begin(), lines.end());
    std::wstring all;
    for (const auto& l : lines) {
        all += l;
    }
    return all;
}

std::vector<RenameEntry> Entries(const std::vector<std::wstring>& names) {
    std::vector<RenameEntry> e;
    for (const auto& n : names) {
        const bool dir = n.back() == L'/';
        e.push_back({L"C:\\t\\" + (dir ? n.substr(0, n.size() - 1) : n), dir});
    }
    return e;
}

std::wstring Names(const std::vector<std::wstring>& names, const RenameRules& rules) {
    auto e = Entries(names);
    std::wstring error;
    if (!BuildNewNames(e, rules, &error)) {
        return L"error";
    }
    std::wstring all;
    for (const auto& x : e) {
        all += (all.empty() ? L"" : L"|") + x.newName;
    }
    return all;
}

void TestRules() {
    RenameRules r;
    Check(L"nothing changes by default", Names({L"a.txt", L"B C.tar.gz", L"d.x/"}, r) == L"a.txt|B C.tar.gz|d.x");
    r.find = L"IMG_";
    r.replace = L"Trip ";
    Check(L"find and replace, any case", Names({L"img_1.jpg", L"IMG_IMG_2.JPG", L"IMG_/"}, r) == L"Trip 1.jpg|Trip Trip 2.JPG|Trip ");
    r.matchCase = true;
    Check(L"match case", Names({L"img_1.jpg", L"IMG_2.JPG"}, r) == L"img_1.jpg|Trip 2.JPG");
    r = {};
    r.find = L".";
    r.replace = L"_";
    Check(L"plain text, not a regex; extension kept", Names({L"a.b.txt", L".gitignore"}, r) == L"a_b.txt|_gitignore");
    r.extension = true;
    Check(L"extension too", Names({L"a.b.txt"}, r) == L"a_b_txt");
    r = {};
    r.regex = true;
    r.find = L"^(\\w+) (\\d+)$";
    r.replace = L"$2-$1";
    Check(L"regex with groups", Names({L"page 12.txt", L"other.txt"}, r) == L"12-page.txt|other.txt");
    r.find = L"(";
    Check(L"invalid regex reported", Names({L"a.txt"}, r) == L"error");
    r = {};
    r.pattern = L"<name>_<n:3>";
    r.start = 9;
    Check(L"numbers", Names({L"a.txt", L"b.txt"}, r) == L"a_009.txt|b_010.txt");
    r.pattern = L"Holiday <N>";
    Check(L"new name with a number", Names({L"a.txt", L"b.JPG", L"c/"}, r) == L"Holiday 9.txt|Holiday 10.JPG|Holiday 11");
    r = {};
    r.letters = RenameCase::Upper;
    Check(L"upper case", Names({L"été.Txt"}, r) == L"ÉTÉ.Txt");
    r.letters = RenameCase::Title;
    Check(L"first letters", Names({L"my big file.txt"}, r) == L"My Big File.txt");
    r = {};
    r.pattern = L"<date> <name>";
    auto e = Entries({L"a.txt"});
    SYSTEMTIME st{2026, 12, 0, 19, 12, 0, 0, 0};
    FILETIME local{};
    SystemTimeToFileTime(&st, &local);
    LocalFileTimeToFileTime(&local, &e[0].modified);
    std::wstring error;
    Check(L"date", BuildNewNames(e, r, &error) && e[0].newName == L"2026-12-19 a.txt");
}

std::wstring States(std::vector<RenameEntry> e, const std::vector<std::wstring>& newNames, const FolderNames& existing) {
    for (size_t i = 0; i < e.size(); ++i) {
        e[i].newName = newNames[i];
    }
    CheckNewNames(e, existing);
    std::wstring s;
    for (const auto& x : e) {
        s += L"=oidt"[static_cast<int>(x.state)];
    }
    return s;
}

void TestChecks() {
    const FolderNames names{{RenameKey(L"C:\\t"), {RenameKey(L"a"), RenameKey(L"b"), RenameKey(L"c"), RenameKey(L"other")}}};
    Check(L"free name, same name", States(Entries({L"a", L"b"}), {L"x", L"b"}, names) == L"o=");
    Check(L"invalid names", States(Entries({L"a", L"b", L"c"}), {L"x/y", L"con", L""}, names) == L"iii");
    Check(L"used twice, ignoring case", States(Entries({L"a", L"b"}), {L"x", L"X"}, names) == L"dd");
    Check(L"used twice with an unchanged name", States(Entries({L"a", L"b"}), {L"b", L"b"}, names) == L"d=");
    Check(L"already there", States(Entries({L"a"}), {L"OTHER"}, names) == L"t");
    Check(L"swap and chain are allowed", States(Entries({L"a", L"b", L"c"}), {L"b", L"a", L"d"}, names) == L"ooo");
    Check(L"case only", States(Entries({L"a"}), {L"A"}, names) == L"o");
}

FileOpRequest Request(const std::wstring& dir, const std::vector<std::pair<std::wstring, std::wstring>>& pairs) {
    FileOpRequest req;
    req.kind = FileOpKind::Rename;
    for (const auto& [from, to] : pairs) {
        req.items.push_back(FileOpItem{JoinPath(dir, from), {}, to, {}});
    }
    return req;
}

// Renames, checks the result, undoes and checks that everything is back.
void RoundTrip(std::wstring what, const std::wstring& dir, const std::vector<std::pair<std::wstring, std::wstring>>& pairs,
               const std::wstring& expected, size_t skipped = 0) {
    const std::wstring before = Tree(dir);
    auto r = Perform(Request(dir, pairs));
    if (g_testEngine) {
        what += L" (engine)";
    }
    const std::wstring after = Tree(dir);
    const bool ok = r && after == expected && r->changed == skipped;
    Check(what, ok);
    if (!ok) {
        wprintf(L"    expected %s\n    got      %s (skipped %zu)\n", expected.c_str(), after.c_str(), r ? r->changed : 0);
    }
    if (!r || r->undo.items.empty()) {
        Check(L"  nothing to undo", before == after);
        return;
    }
    FileOpRequest undo;
    undo.kind = FileOpKind::Rename;
    undo.isUndo = true;
    undo.items = r->undo.items;
    auto u = Perform(std::move(undo));
    const std::wstring back = Tree(dir);
    Check(L"  undone", u && r->undo.type == UndoType::Rename && back == before);
    if (back != before) {
        wprintf(L"    expected %s\n    got      %s\n", before.c_str(), back.c_str());
    }
}

void TestExecution(const std::wstring& root) {
    const std::wstring d = JoinPath(root, L"run");
    Put(JoinPath(d, L"a.txt"), "A");
    Put(JoinPath(d, L"b.txt"), "B");
    Put(JoinPath(d, L"c.txt"), "C");
    RoundTrip(L"simple", d, {{L"a.txt", L"x é.txt"}, {L"b.txt", L"y.txt"}}, L"c.txt=C|x é.txt=A|y.txt=B|");
    RoundTrip(L"case only", d, {{L"a.txt", L"A.TXT"}}, L"A.TXT=A|b.txt=B|c.txt=C|");
    RoundTrip(L"chain", d, {{L"a.txt", L"b.txt"}, {L"b.txt", L"c.txt"}, {L"c.txt", L"d.txt"}}, L"b.txt=A|c.txt=B|d.txt=C|");
    RoundTrip(L"chain, other order", d, {{L"c.txt", L"d.txt"}, {L"b.txt", L"c.txt"}, {L"a.txt", L"b.txt"}}, L"b.txt=A|c.txt=B|d.txt=C|");
    RoundTrip(L"swap", d, {{L"a.txt", L"b.txt"}, {L"b.txt", L"a.txt"}}, L"a.txt=B|b.txt=A|c.txt=C|");
    RoundTrip(L"cycle of three", d, {{L"a.txt", L"b.txt"}, {L"b.txt", L"c.txt"}, {L"c.txt", L"a.txt"}}, L"a.txt=C|b.txt=A|c.txt=B|");
    RoundTrip(L"name taken: never overwritten", d, {{L"a.txt", L"c.txt"}, {L"b.txt", L"y.txt"}}, L"a.txt=A|c.txt=C|y.txt=B|", 1);
    RoundTrip(L"waiting for a name that stays taken", d, {{L"a.txt", L"b.txt"}, {L"b.txt", L"c.txt"}}, L"a.txt=A|b.txt=B|c.txt=C|", 2);
    RoundTrip(L"missing and invalid items", d, {{L"gone.txt", L"z"}, {L"a.txt", L"..\\a"}}, L"a.txt=A|b.txt=B|c.txt=C|", 2);

    const std::wstring t = JoinPath(root, L"tree");
    Put(JoinPath(t, L"dir\\sub\\f.txt"), "F");
    Put(JoinPath(t, L"dir\\g.txt"), "G");
    Put(JoinPath(t, L"other\\h.txt"), "H");
    RoundTrip(L"folders with their content", t,
              {{L"dir", L"other"}, {L"other", L"dir"}, {L"dir\\sub", L"SUB2"}, {L"dir\\sub\\f.txt", L"f2.txt"}, {L"dir\\g.txt", L"g2.txt"}},
              L"dir\\|dir\\h.txt=H|other\\|other\\SUB2\\|other\\SUB2\\f2.txt=F|other\\g2.txt=G|");

    // Cancelled in the middle: no temporary name is left, and what was renamed can be undone.
    const std::wstring files = Tree(d);
    for (int stop = 0; stop < 6; ++stop) {
        g_testStopAfter = stop;
        auto half = Perform(Request(d, {{L"a.txt", L"b.txt"}, {L"b.txt", L"a.txt"}, {L"c.txt", L"d.txt"}}));
        g_testStopAfter = -1;
        const std::wstring now = Tree(d);
        std::string content = Get(JoinPath(d, L"a.txt")) + Get(JoinPath(d, L"b.txt")) + Get(JoinPath(d, L"c.txt")) + Get(JoinPath(d, L"d.txt"));
        const bool complete = now.find(L"~ne") == std::wstring::npos && content.find('A') != std::string::npos &&
                              content.find('B') != std::string::npos && content.find('C') != std::string::npos;
        FileOpRequest undo;
        undo.kind = FileOpKind::Rename;
        undo.isUndo = true;
        undo.items = half->undo.items;
        if (!undo.items.empty()) {
            Perform(std::move(undo));
        }
        Check((L"cancelled after " + std::to_wstring(stop)).c_str(), complete && Tree(d) == files);
        if (Tree(d) != files) {
            wprintf(L"    during %s\n    after  %s\n", now.c_str(), Tree(d).c_str());
        }
    }

    const std::wstring many = JoinPath(root, L"many");
    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    SHCreateDirectoryExW(nullptr, many.c_str(), nullptr);
    const int count = g_testEngine ? 60 : 1000;
    for (int i = 0; i < count; ++i) {
        Put(JoinPath(many, std::to_wstring(i) + L".txt"), std::to_string(i));
        pairs.push_back({std::to_wstring(i) + L".txt", std::to_wstring((i + 1) % count) + L".txt"});
    }
    const ULONGLONG t0 = GetTickCount64();
    auto r = Perform(Request(many, pairs));
    wprintf(L"    %d files: %llu ms\n", count, GetTickCount64() - t0);
    Check(L"many files in one cycle", r && r->changed == 0 && Get(JoinPath(many, L"0.txt")) == std::to_string(count - 1) &&
                                            Get(JoinPath(many, L"50.txt")) == "49" &&
                                            r->undo.items.size() == static_cast<size_t>(count));
    Check(L"paths followed", PathAfterRenames(L"C:\\a\\b\\c", {{L"C:\\a\\b", L"C:\\a\\x"}, {L"C:\\a", L"C:\\z"}}) == L"C:\\z\\x\\c");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        return 2;
    }
    if (FAILED(OleInitialize(nullptr))) {
        return 2;
    }
    TestRules();
    TestChecks();
    TestExecution(JoinPath(argv[1], L"direct"));
    g_testEngine = true;
    TestExecution(JoinPath(argv[1], L"engine"));
    OleUninitialize();
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    return g_fail ? 1 : 0;
}
