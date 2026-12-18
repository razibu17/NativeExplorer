// Test bench: archives (list, extract, create, background jobs).
// Usage: ArchiveTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
// Needs an installed 7-Zip; the WinRAR part is skipped, with a message, if WinRAR is missing.
#include "ArchiveJobs.h"
#include "FileOps.h"
#include "Hash.h"
#include "ShellOps.h"
#include "TestUtil.h"

#include <clocale>
#include <iterator>
#include <map>

static ExternalTools g_tools;
static std::wstring g_base;

static std::wstring Dir(const wchar_t* name) {
    const std::wstring d = JoinPath(g_base, name);
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

// Relative path -> SHA-256 ("<dir>" for a folder).
static std::map<std::wstring, std::wstring> Tree(const std::wstring& root, const std::wstring& sub = {}) {
    std::map<std::wstring, std::wstring> out;
    const std::atomic<bool> cancel{false};
    for (const auto& i : EnumerateDirectory(JoinPath(root, sub), true)) {
        const std::wstring rel = sub.empty() ? i.name : sub + L"\\" + i.name;
        if (i.isDir) {
            out[rel] = L"<dir>";
            out.merge(Tree(root, rel));
        } else {
            out[rel] = HashFile(i.path, cancel).sha256;
        }
    }
    return out;
}

static std::wstring MakeSource() {
    const std::wstring src = Dir(L"source é 日本");
    CreateDirectoryW(JoinPath(src, L"vide €").c_str(), nullptr);
    CreateDirectoryW(JoinPath(src, L"sub").c_str(), nullptr);
    CreateDirectoryW(JoinPath(src, L"sub\\deep 한국").c_str(), nullptr);
    WriteBytes(JoinPath(src, L"été.txt"), "summer");
    WriteBytes(JoinPath(src, L"empty.bin"), "");
    WriteBytes(JoinPath(src, L"sub\\ファイル €.txt"), "japanese");
    WriteBytes(JoinPath(src, L"sub\\deep 한국\\smile \U0001F600.txt"), "emoji");
    WriteBytes(JoinPath(src, L"sub\\big.bin"), std::string(3000000, 'b') + "end");
    return src;
}

// Minimal uncompressed .zip with arbitrary entry names (UTF-8).
static void WriteZip(const std::wstring& path, const std::vector<std::pair<std::string, std::string>>& entries,
                     DWORD externalAttributes = 0) {
    auto crc = [](const std::string& s) {
        DWORD c = 0xFFFFFFFF;
        for (unsigned char ch : s) {
            c ^= ch;
            for (int k = 0; k < 8; ++k) {
                c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
            }
        }
        return ~c;
    };
    std::string data;
    std::string central;
    auto put = [](std::string& s, DWORD v, int bytes) {
        for (int i = 0; i < bytes; ++i) {
            s += static_cast<char>(v >> (8 * i));
        }
    };
    for (const auto& [name, content] : entries) {
        const DWORD offset = static_cast<DWORD>(data.size());
        std::string common;
        put(common, 20, 2);
        put(common, 0x800, 2);
        put(common, 0, 2);
        put(common, 0x58210000, 4);
        put(common, crc(content), 4);
        put(common, static_cast<DWORD>(content.size()), 4);
        put(common, static_cast<DWORD>(content.size()), 4);
        put(common, static_cast<DWORD>(name.size()), 2);
        put(common, 0, 2);
        data += "PK\x03\x04" + common + name + content;
        central += "PK\x01\x02";
        put(central, externalAttributes ? 0x0314 : 20, 2);  // 3 = Unix
        central += common;
        put(central, 0, 2);
        put(central, 0, 2);
        put(central, 0, 2);
        put(central, externalAttributes, 4);
        put(central, offset, 4);
        central += name;
    }
    const DWORD start = static_cast<DWORD>(data.size());
    data += central + "PK\x05\x06";
    put(data, 0, 4);
    put(data, static_cast<DWORD>(entries.size()), 2);
    put(data, static_cast<DWORD>(entries.size()), 2);
    put(data, static_cast<DWORD>(central.size()), 4);
    put(data, start, 4);
    put(data, 0, 2);
    WriteBytes(path, data);
}

static bool Run(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& dir) {
    HANDLE p = nullptr;
    if (!StartProgram(exe, args, dir, &p)) {
        return false;
    }
    const bool done = WaitForSingleObject(p, 30000) == WAIT_OBJECT_0;
    DWORD code = 1;
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return done && code == 0;
}

static std::unique_ptr<ArcJobResult> Job(ArcJobRequest r, const AskPassword& ask = {}, bool cancel = false) {
    r.programs = g_tools;
    ArcProgress progress;
    progress.cancel = cancel;
    return RunArchiveJob(std::move(r), progress, ask, [](const std::wstring&) {});
}

static ArcJobRequest ExtractRequest(const std::wstring& archive, const std::wstring& dest, bool own = false) {
    ArcJobRequest r;
    r.archives = {archive};
    r.destDir = dest;
    r.ownFolder = own;
    return r;
}

// Second half of an extraction: the move made by the main window.
static std::unique_ptr<FileOpResult> MoveIntoPlace(const ArcJobResult& job) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    FileOpRequest req;
    req.kind = FileOpKind::Move;
    req.sources = job.extracted;
    req.destDir = job.request.destDir;
    req.stagingDir = job.stagingDir;
    FileOpManager ops;
    std::unique_ptr<FileOpResult> result;
    if (ops.Start(hwnd, std::move(req))) {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_FILEOP_DONE) {
                result.reset(reinterpret_cast<FileOpResult*>(msg.lParam));
                break;
            }
            DispatchMessageW(&msg);
        }
    }
    DestroyWindow(hwnd);
    return result;
}

static void TestNames() {
    wprintf(L"[Names]\n");
    std::wstring s;
    CHECK(SafeEntryPath(L"a/b/c.txt", &s) && s == L"a\\b\\c.txt", L"slashes converted");
    CHECK(SafeEntryPath(L"./a/./b", &s) && s == L"a\\b", L"\".\" components removed");
    bool refused = true;
    for (const wchar_t* bad : {L"", L"..", L"../a", L"a/../../b", L"a\\..\\b", L"/etc/x", L"\\x", L"C:\\x", L"C:x", L"a/C:/x",
                               L"\\\\srv\\s\\x", L"\\\\?\\C:\\x", L"a:stream", L"NUL", L"a/CON.txt", L"a ", L"a./b", L"a\nb", L"a*b"}) {
        if (SafeEntryPath(bad, &s)) {
            wprintf(L"       accepted: %s\n", bad);
            refused = false;
        }
    }
    CHECK(refused, L"unsafe names refused");
    CHECK(IsArchiveName(L"A.ZIP") && IsArchiveName(L"a.tar.gz") && IsArchiveName(L"a.tgz") && !IsArchiveName(L"a.docx") &&
              !IsArchiveName(L".zip") && !IsArchiveName(L"zip"),
          L"archive extensions");
    CHECK(ArchiveStem(L"a.b.zip") == L"a.b" && ArchiveStem(L"x.tar.gz") == L"x" && ArchiveStem(L"x.tgz") == L"x", L"name of the folder");

    const std::wstring dir = Dir(L"fold.zip");  // a FOLDER with an archive extension
    const std::wstring zip = JoinPath(dir, L"in.zip");
    WriteZip(zip, {{"a.txt", "a"}});
    std::wstring archive;
    std::wstring inner;
    CHECK(SplitArchivePath(zip, &archive, &inner) && archive == zip && inner.empty(), L"path of the archive itself");
    CHECK(SplitArchivePath(zip + L"\\x\\y.zip", &archive, &inner) && archive == zip && inner == L"x\\y.zip", L"path inside the archive");
    CHECK(!SplitArchivePath(dir, &archive, &inner) && !SplitArchivePath(JoinPath(dir, L"no.zip\\a"), &archive, &inner) &&
              !SplitArchivePath(L"C:\\", &archive, &inner) && !SplitArchivePath(L"\\\\srv\\share", &archive, &inner),
          L"ordinary paths left alone");
}

// The copy engine reports long paths, and the work folder may have an 8.3 name (%TEMP% on GitHub).
static std::wstring LongPath(const std::wstring& path) {
    wchar_t buf[1024]{};
    const DWORD n = GetLongPathNameW(path.c_str(), buf, static_cast<DWORD>(std::size(buf)));
    return n && n < std::size(buf) ? buf : path;
}

static void RoundTrip(const std::wstring& archive, const std::wstring& src, const wchar_t* label) {
    ArcProgress progress;
    ArcError e;
    const auto list = ListArchive(g_tools.sevenZipDll, archive, {}, progress, &e);
    std::vector<FileItem> items;
    bool ok = list && ArchiveFolder(*list, FileNameOf(src), archive + L"\\" + FileNameOf(src), true, &items);
    int dirs = 0;
    for (const auto& i : items) {
        dirs += i.isDir;
    }
    CHECK(ok && items.size() == 4 && dirs == 2, (std::wstring(label) + L": folder content listed").c_str());
    CHECK(list && !ArchiveFolder(*list, L"missing", archive, true, &items), (std::wstring(label) + L": missing folder reported").c_str());

    const std::wstring dest = Dir((std::wstring(L"out-") + FileNameOf(archive)).c_str());
    const auto job = Job(ExtractRequest(archive, dest));
    CHECK(job->message.empty() && job->extracted.size() == 1, (std::wstring(label) + L": extracted to staging").c_str());
    CHECK(GetFileAttributesW(job->stagingDir.c_str()) & FILE_ATTRIBUTE_HIDDEN, (std::wstring(label) + L": staging folder hidden").c_str());
    const auto moved = MoveIntoPlace(*job);
    CHECK(Tree(JoinPath(dest, FileNameOf(src))) == Tree(src), (std::wstring(label) + L": same names and SHA-256").c_str());
    CHECK(!Exists(job->stagingDir) && EnumerateDirectory(dest, true).size() == 1, (std::wstring(label) + L": staging folder removed").c_str());
    CHECK(moved && moved->undo.type == UndoType::RecycleCreated && moved->undo.label == UndoLabel::Extract &&
              moved->undo.items.size() == 1 && EqualsPath(LongPath(moved->undo.items[0].src), LongPath(JoinPath(dest, FileNameOf(src)))),
          (std::wstring(label) + L": can be undone").c_str());
}

static void TestCreate(const std::wstring& src) {
    wprintf(L"[Create, list, extract]\n");
    for (const wchar_t* ext : {L".zip", L".7z"}) {
        ArcJobRequest r;
        r.kind = ArcJobKind::Create;
        r.sources = {src};
        r.destDir = g_base;
        r.baseName = L"créé 日本";
        r.extension = ext;
        const auto job = Job(r);
        CHECK(job->message.empty() && job->created == JoinPath(g_base, r.baseName + ext), (std::wstring(ext) + L" created").c_str());
        RoundTrip(job->created, src, ext);
        const auto second = Job(r);
        CHECK(second->created == JoinPath(g_base, r.baseName + L" (2)" + ext), (std::wstring(ext) + L": an existing archive is kept").c_str());
    }
    ArcJobRequest same;
    same.kind = ArcJobKind::Create;
    same.destDir = g_base;
    same.baseName = L"same";
    same.extension = L".7z";
    const std::wstring other = Dir(L"other");
    WriteBytes(JoinPath(other, L"été.txt"), "other");
    same.sources = {JoinPath(src, L"été.txt"), JoinPath(other, L"été.txt")};
    ArcProgress progress;
    ArcError e;
    const auto list = ListArchive(g_tools.sevenZipDll, Job(same)->created, {}, progress, &e);
    CHECK(list && list->entries.size() == 2, L"two files with the same name are both kept");

    // A file that cannot be read: no archive rather than an incomplete one.
    const std::wstring locked = JoinPath(other, L"locked.txt");
    WriteBytes(locked, "x");
    HANDLE h = CreateFileW(locked.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    same.sources = {other};
    same.baseName = L"locked";
    const auto fail = Job(same);
    CloseHandle(h);
    CHECK(!fail->message.empty() && fail->created.empty(), L"unreadable file: reported");
    const auto cancelled = Job(same, {}, true);
    CHECK(cancelled->cancelled && cancelled->message.empty() && cancelled->created.empty(), L"cancelled");
    bool leftovers = Exists(JoinPath(g_base, L"locked.7z"));
    for (const auto& i : EnumerateDirectory(g_base, true)) {
        leftovers = leftovers || i.name[0] == L'~';
    }
    CHECK(!leftovers, L"no temporary file left");
}

static void TestSelection(const std::wstring& src) {
    wprintf(L"[Part of an archive]\n");
    const std::wstring zip = JoinPath(g_base, L"créé 日本.zip");
    const std::wstring top = FileNameOf(src);
    const std::wstring dest = Dir(L"part");
    ArcJobRequest r = ExtractRequest(zip, dest);
    r.base = top;
    r.items = {top + L"\\sub\\deep 한국", top + L"\\été.txt"};
    auto job = Job(r);
    MoveIntoPlace(*job);
    const auto tree = Tree(dest);
    CHECK(tree.size() == 4 && tree.count(L"été.txt") && tree.count(L"sub\\deep 한국\\smile \U0001F600.txt") && tree.count(L"sub"),
          L"only the selected items, relative to the folder shown");
    r.kind = ArcJobKind::Open;
    r.base = top + L"\\sub";
    r.items = {top + L"\\sub\\ファイル €.txt"};
    job = Job(r);
    CHECK(FileNameOf(job->created) == L"ファイル €.txt" && (GetFileAttributesW(job->created.c_str()) & FILE_ATTRIBUTE_READONLY),
          L"file opened from a read-only temporary copy");
    const std::wstring copy = job->created;
    CleanArchiveTemp();
    CHECK(!Exists(copy), L"temporary copies removed at exit");
}

static void TestHostile() {
    wprintf(L"[Hostile and damaged archives]\n");
    const std::wstring dir = Dir(L"hostile");
    const std::wstring dest = Dir(L"hostile\\in");
    const std::wstring zip = JoinPath(dir, L"bad.zip");
    WriteZip(zip, {{"good.txt", "good"}, {"../up.txt", "x"}, {"a/../../up2.txt", "x"}, {"C:/Windows/Temp/ne-abs.txt", "x"},
                   {"/ne-root.txt", "x"}, {"good.txt:stream", "x"}, {"NUL.txt", "x"}, {"GOOD.TXT", "duplicate"}});
    ArcProgress progress;
    ArcError e;
    const auto list = ListArchive(g_tools.sevenZipDll, zip, {}, progress, &e);
    CHECK(list && list->skipped == 6 && list->entries.size() == 2, L"unsafe entries not listed");
    const auto job = Job(ExtractRequest(zip, dest));
    CHECK(job->message.find(L"7") != std::wstring::npos, L"left out entries are reported");
    MoveIntoPlace(*job);
    const auto tree = Tree(dest);
    CHECK(tree.size() == 1 && tree.count(L"good.txt"), L"only the safe entry is written");
    CHECK(!Exists(JoinPath(dir, L"up.txt")) && !Exists(JoinPath(g_base, L"up2.txt")) && !Exists(L"C:\\Windows\\Temp\\ne-abs.txt") &&
              !Exists(JoinPath(dest.substr(0, 3), L"ne-root.txt")),
          L"nothing written outside the destination");

    const std::wstring link = JoinPath(dir, L"link.zip");
    WriteZip(link, {{"link", "C:\\Windows"}}, 0xA1FF0000);  // Unix symbolic link
    const auto linked = Job(ExtractRequest(link, dest));
    CHECK(linked->extracted.empty() && !linked->message.empty() && linked->stagingDir.empty(), L"symbolic links not created");

    const std::wstring good = JoinPath(g_base, L"créé 日本.7z");
    HANDLE h = CreateFileW(good.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string data(GetFileSize(h, nullptr), '\0');
    DWORD n = 0;
    ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &n, nullptr);
    CloseHandle(h);
    const std::wstring cut = JoinPath(dir, L"cut.7z");
    WriteBytes(cut, data.substr(0, data.size() / 2));
    std::string flipped = data;
    for (size_t i = 40; i < 60; ++i) {
        flipped[i] = static_cast<char>(~flipped[i]);
    }
    const std::wstring bad = JoinPath(dir, L"flipped.7z");
    WriteBytes(bad, flipped);
    const std::wstring text = JoinPath(dir, L"text.rar");
    WriteBytes(text, "this is not an archive");
    const std::wstring zero = JoinPath(dir, L"zero.zip");
    WriteBytes(zero, "");
    for (const auto& a : {cut, bad, text, zero}) {
        const size_t before = EnumerateDirectory(dest, true).size();
        const auto r = Job(ExtractRequest(a, dest));
        CHECK(!r->message.empty() && r->extracted.empty() && EnumerateDirectory(dest, true).size() == before,
              (FileNameOf(a) + L": error reported, nothing left").c_str());
    }
    CHECK(ListArchive(L"", zip, {}, progress, &e) != nullptr || e.status == ArcStatus::NoEngine, L"without 7-Zip: no crash");
    CHECK(!ListArchive(L"C:\\missing\\7z.dll", text, {}, progress, &e) && e.status == ArcStatus::NoEngine, L"unusable 7z.dll reported");
}

static void TestInternetMark() {
    wprintf(L"[Internet mark, existing files]\n");
    const std::wstring dir = Dir(L"mark");
    const std::wstring zip = JoinPath(dir, L"web.zip");
    WriteZip(zip, {{"page.html", "new"}, {"sub/run.exe", "new"}});
    WriteBytes(zip + L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
    WriteBytes(JoinPath(dir, L"page.html"), "mine");
    auto job = Job(ExtractRequest(zip, dir));
    CHECK(Tree(dir)[L"page.html"] != L"" && job->extracted.size() == 2, L"extracted next to an existing file");
    HANDLE h = CreateFileW(JoinPath(dir, L"page.html").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    char buf[8]{};
    DWORD n = 0;
    ReadFile(h, buf, 7, &n, nullptr);
    CloseHandle(h);
    CHECK(std::string(buf) == "mine", L"the existing file is not touched by the extraction");
    RemoveTree(job->stagingDir);
    job = Job(ExtractRequest(zip, dir, true));
    MoveIntoPlace(*job);
    CHECK(IsFromInternetZone(JoinPath(dir, L"web\\page.html")) && IsFromInternetZone(JoinPath(dir, L"web\\sub\\run.exe")),
          L"mark copied to every extracted file, in a folder named after the archive");
}

static void TestPrograms(const std::wstring& src) {
    wprintf(L"[7-Zip and WinRAR]\n");
    const std::wstring dir = Dir(L"tools");
    const std::wstring sevenZip = JoinPath(ParentPath(g_tools.sevenZipDll), L"7z.exe");
    const std::wstring tar = JoinPath(dir, L"t.tar");
    if (!Exists(sevenZip)) {
        wprintf(L"  SKIPPED: 7z.exe not found\n");
        return;
    }
    // 7-Zip only accepts ASCII passwords for .zip.
    bool made = Run(sevenZip, {L"a", L"-bso0", L"-ttar", tar, src}, dir);
    made = made && Run(sevenZip, {L"a", L"-bso0", L"-tgzip", JoinPath(dir, L"t.tar.gz"), tar}, dir);
    made = made && Run(sevenZip, {L"a", L"-bso0", L"-tgzip", JoinPath(dir, L"plain.txt.gz"), JoinPath(src, L"été.txt")}, dir);
    made = made && Run(sevenZip, {L"a", L"-bso0", L"-tzip", L"-psecret", JoinPath(dir, L"pw.zip"), src}, dir);
    made = made && Run(sevenZip, {L"a", L"-bso0", L"-t7z", L"-mhe=on", L"-psecret é", JoinPath(dir, L"pw.7z"), src}, dir);
    CHECK(made, L"samples created by 7-Zip");
    RoundTrip(tar, src, L".tar");
    RoundTrip(JoinPath(dir, L"t.tar.gz"), src, L".tar.gz");
    const std::wstring dest = Dir(L"tools\\gz");
    MoveIntoPlace(*Job(ExtractRequest(JoinPath(dir, L"plain.txt.gz"), dest)));
    CHECK(EnumerateDirectory(dest, true).size() == 1, L".gz: one file");

    ArcProgress progress;
    ArcError e;
    const std::wstring hidden = JoinPath(dir, L"pw.7z");
    CHECK(!ListArchive(g_tools.sevenZipDll, hidden, {}, progress, &e) && e.status == ArcStatus::Password, L"encrypted names: password needed");
    CHECK(!ListArchive(g_tools.sevenZipDll, hidden, L"wrong", progress, &e) && e.status == ArcStatus::Password, L"encrypted names: wrong password");
    CHECK(ListArchive(g_tools.sevenZipDll, hidden, L"secret é", progress, &e) != nullptr, L"encrypted names: right password");
    for (const wchar_t* name : {L"pw.zip", L"pw.7z"}) {
        const std::wstring out = Dir((std::wstring(L"tools\\out-") + name).c_str());
        int asked = 0;
        bool flags = true;
        const auto job = Job(ExtractRequest(JoinPath(dir, name), out), [&](const std::wstring&, bool wrong, std::wstring* pw) {
            flags = flags && wrong == (asked > 0);
            *pw = ++asked == 1 ? L"wrong" : wcscmp(name, L"pw.zip") == 0 ? L"secret" : L"secret é";
            return true;
        });
        MoveIntoPlace(*job);
        CHECK(asked == 2 && flags && Tree(JoinPath(out, FileNameOf(src))) == Tree(src), (std::wstring(name) + L": wrong then right password").c_str());
        const auto refused = Job(ExtractRequest(JoinPath(dir, name), out), [](const std::wstring&, bool, std::wstring*) { return false; });
        CHECK(refused->cancelled && refused->stagingDir.empty() && EnumerateDirectory(out, true).size() == 1,
              (std::wstring(name) + L": prompt cancelled, nothing left").c_str());
    }

    auto external = [&](ArcTool tool, const std::wstring& archive, const wchar_t* label) {
        const std::wstring out = Dir((std::wstring(L"tools\\") + label).c_str());
        ArcJobRequest r = ExtractRequest(archive, out);
        r.tool = tool;
        MoveIntoPlace(*Job(r));
        CHECK(Tree(JoinPath(out, FileNameOf(src))) == Tree(src) && EnumerateDirectory(out, true).size() == 1, label);
    };
    if (!g_tools.sevenZipGui.empty()) {
        external(ArcTool::SevenZip, JoinPath(g_base, L"créé 日本.zip"), L"7-Zip extracts .zip");
        external(ArcTool::SevenZip, JoinPath(dir, L"t.tar.gz"), L"7-Zip extracts .tar.gz completely");
    }
    if (g_tools.winRar.empty()) {
        wprintf(L"  SKIPPED: WinRAR is not installed\n");
        return;
    }
    external(ArcTool::WinRar, JoinPath(g_base, L"créé 日本.zip"), L"WinRAR extracts .zip");
    external(ArcTool::WinRar, JoinPath(dir, L"t.tar.gz"), L"WinRAR extracts .tar.gz completely");
    for (const wchar_t* ext : {L".rar", L".zip"}) {
        ArcJobRequest r;
        r.kind = ArcJobKind::Create;
        r.tool = ArcTool::WinRar;
        r.sources = {src};
        r.destDir = dir;
        r.baseName = L"winrar é";
        r.extension = ext;
        const auto job = Job(r);
        CHECK(job->created == JoinPath(dir, r.baseName + ext), (std::wstring(L"WinRAR creates ") + ext).c_str());
        RoundTrip(job->created, src, ext);
    }
}

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage: ArchiveTest.exe <empty work folder>\n");
        return 2;
    }
    OleInitialize(nullptr);
    g_base = argv[1];
    g_tools = DetectTools();
    TestNames();
    if (g_tools.sevenZipDll.empty()) {
        wprintf(L"  SKIPPED: 7-Zip is not installed, archives are not tested\n");
    } else {
        const std::wstring src = MakeSource();
        TestCreate(src);
        TestSelection(src);
        TestHostile();
        TestInternetMark();
        TestPrograms(src);
        CleanArchiveTemp();
    }
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
