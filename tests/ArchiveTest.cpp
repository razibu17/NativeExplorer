// Test bench: archives (list, extract, create, background jobs).
// Usage: ArchiveTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
// It also starts itself as the sandboxed reader (see ArchiveHost.h).
// Needs an installed 7-Zip, except for the .rpa part; the WinRAR part is skipped, with a message, if WinRAR is missing.
#include "ArchiveHost.h"
#include "ArchiveJobs.h"
#include "FileOps.h"
#include "Hash.h"
#include "RpaArchive.h"
#include "ShellOps.h"
#include "TestUtil.h"

#include <clocale>
#include <iterator>
#include <map>
#include <thread>
#include <tlhelp32.h>
#include <shlwapi.h>
#include <userenv.h>
#include <wincodec.h>
#include <winsock2.h>

static ExternalTools g_tools;
static std::wstring g_base;

static std::wstring Dir(const wchar_t* name) {
    const std::wstring d = JoinPath(g_base, name);
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static std::string ReadBytes(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string data(GetFileSize(h, nullptr), '\0');
    DWORD n = 0;
    ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &n, nullptr);
    CloseHandle(h);
    return data;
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
                               L"\\\\srv\\s\\x", L"\\\\?\\C:\\x", L"a:stream", L"NUL", L"a/CON.txt", L"a ", L"a./b", L"a\nb", L"a*b", L"photo\u202Egpj.exe", L"a\u2067b"}) {
        if (SafeEntryPath(bad, &s)) {
            wprintf(L"       accepted: %s\n", bad);
            refused = false;
        }
    }
    CHECK(refused, L"unsafe names refused");
    CHECK(IsHarmlessToOpen(L"C:\\x\\A.JPG") && IsHarmlessToOpen(L"a.txt"), L"pictures and texts open without a question");
    bool asked = true;
    for (const wchar_t* risky : {L"a.exe", L"a.jpg.exe", L"a.bat", L"a.ps1", L"a.lnk", L"a.url", L"a.js", L"a.hta", L"a.py", L"a.rpy",
                                 L"a.docm", L"a.iso", L"a.html", L"a.library-ms", L"jpg", L".jpg", L"a.jpg ", L"a.unknown"}) {
        asked = asked && !IsHarmlessToOpen(risky);
    }
    CHECK(asked, L"programs, scripts and unknown types: a question first");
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
    CHECK(!RemoveTree(L"") && !RemoveTree(L"sub") && GetLastError() == ERROR_INVALID_NAME, L"the current folder is never emptied");
    if (!job->stagingDir.empty()) {
        RemoveTree(job->stagingDir);
    }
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

// --- Ren'Py archives (no 7-Zip needed) ---------------------------------------------------------

template <size_t N>
static std::string Bin(const char (&s)[N]) {
    return std::string(s, N - 1);
}

// Made with Python (pickle, zlib): script.rpy, empty.txt, images/pre.bin (with a prefix), images/two.txt (two
// segments) and a file with a Unicode name.
static const std::string kRpa3Protocol5 = Bin(
    "\x52\x50\x41\x2d\x33\x2e\x30\x20\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x35\x34\x20\x64\x65\x61"
    "\x64\x62\x65\x65\x66\x0a\x4d\x61\x64\x65\x20\x77\x69\x74\x68\x20\x52\x65\x6e\x27\x50\x79\x2e\x6c\x61\x62\x65\x6c"
    "\x20\x73\x74\x61\x72\x74\x3a\x0a\x75\x6e\x69\x63\x6f\x64\x65\x47\x20\x72\x65\x73\x74\x6f\x6e\x65\x2d\x74\x77\x6f"
    "\x78\xda\x6b\x60\x9d\xfa\x90\x01\x02\x6a\xa7\x68\xf4\x70\x15\x27\x17\x65\x16\x94\xe8\x15\x15\x54\x4e\x89\x9d\xd2"
    "\xc5\x7a\x67\xdf\xda\x7b\x0c\x5d\xac\x8f\x40\x94\x33\xc3\x94\xf6\x29\x89\x3d\x32\x99\xb9\x89\xe9\xa9\xc5\xfa\x87"
    "\x57\x96\x1c\x5e\xa9\xff\x6c\xfa\xd2\x67\x73\xd6\x28\x7c\x98\x3f\xa3\x41\xaf\xa4\xa2\x04\xac\x69\x3d\x44\xd3\x0b"
    "\x10\x95\xc1\x0c\xd2\xc3\x07\xd5\x53\x50\x94\xaa\x97\x94\x99\x07\x56\xb5\x02\xa2\xea\x25\xd8\x68\x96\xce\x00\xbf"
    "\xff\x60\xe3\x39\x53\x73\x0b\x4a\x2a\xe1\x66\x2d\x82\xa8\x7a\x8f\x69\x56\x49\x79\x3e\x54\x95\x06\x5c\xd9\x6b\x98"
    "\xb2\x2e\xd6\x7d\x10\x91\x37\x30\x91\xd4\x52\x3d\x00\x07\x9c\x69\xfd");
static const std::string kRpa3Protocol2 = Bin(
    "\x52\x50\x41\x2d\x33\x2e\x30\x20\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x35\x34\x20\x64\x65\x61"
    "\x64\x62\x65\x65\x66\x0a\x4d\x61\x64\x65\x20\x77\x69\x74\x68\x20\x52\x65\x6e\x27\x50\x79\x2e\x6c\x61\x62\x65\x6c"
    "\x20\x73\x74\x61\x72\x74\x3a\x0a\x75\x6e\x69\x63\x6f\x64\x65\x47\x20\x72\x65\x73\x74\x6f\x6e\x65\x2d\x74\x77\x6f"
    "\x78\xda\x6b\x60\xaa\x2d\x64\xd0\x88\xe0\x62\x60\x60\x28\x4e\x2e\xca\x2c\x28\xd1\x2b\x2a\xa8\x2c\x64\x8c\x2d\x64"
    "\xea\x62\xbd\xb3\x6f\xed\x3d\x86\x2e\xd6\x47\x20\x2a\x39\x3e\x3e\xa9\x34\x33\xa7\x24\x33\x2f\x3e\x9e\x2b\xa9\xb2"
    "\x24\xb5\x98\xab\x90\x59\x33\xa8\x90\xa5\xbd\x90\x35\x31\x42\x06\xa8\x3d\x33\x37\x31\x3d\xb5\x58\xff\xf0\xca\x92"
    "\xc3\x2b\xf5\x9f\x4d\x5f\xfa\x6c\xce\x1a\x85\x0f\xf3\x67\x34\xe8\x95\x54\x94\x14\xb2\xc5\x16\xb2\x77\xb1\xae\x87"
    "\x18\xf8\x02\x44\x65\x00\x75\x72\x24\x46\xf0\x21\x74\x16\x14\xa5\xea\x25\x65\xe6\x15\x72\xc6\x16\x72\x75\xb1\xae"
    "\x80\xa8\x7d\x09\xb1\x3c\x39\x3f\x25\x35\xb9\x98\x2b\x35\x0f\xc4\xe0\x2a\xe4\x8e\x60\x03\xea\x3b\xd4\x19\xe0\x77"
    "\x78\x7f\x21\x0f\x98\x93\x93\x08\x74\x9b\x61\x21\x6f\x5b\x21\x5f\x50\x21\x7f\x7b\xa1\x40\x62\x04\x27\x50\x38\x35"
    "\xb7\xa0\xa4\x12\xec\x04\xc1\xd8\x42\xa1\x2e\xd6\x45\x10\x63\xdf\xc3\x9c\x20\x8c\xe2\x84\x92\xf2\x7c\xb0\x5a\x91"
    "\xd8\x42\x51\x0d\xb8\xe2\xd7\x30\xc5\x62\x5d\xac\xfb\x20\x42\x6f\x60\x42\xe2\xa9\xa5\x7a\x00\xeb\x5d\x7a\x0d");
static const std::string kRpa3Protocol0 = Bin(
    "\x52\x50\x41\x2d\x33\x2e\x30\x20\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x35\x34\x20\x64\x65\x61"
    "\x64\x62\x65\x65\x66\x0a\x4d\x61\x64\x65\x20\x77\x69\x74\x68\x20\x52\x65\x6e\x27\x50\x79\x2e\x6c\x61\x62\x65\x6c"
    "\x20\x73\x74\x61\x72\x74\x3a\x0a\x75\x6e\x69\x63\x6f\x64\x65\x47\x20\x72\x65\x73\x74\x6f\x6e\x65\x2d\x74\x77\x6f"
    "\x78\xda\x75\x90\x4d\x6a\xc3\x30\x10\x85\xf7\x73\x8a\x2e\xbd\x72\xf4\xe3\x91\xa5\x3b\x98\x52\x02\xf5\x2a\x60\x6c"
    "\x45\x0d\x06\xc7\x19\x2c\x85\xd6\x47\xe8\x51\x73\x8a\x56\x4a\x52\xac\x4d\x37\xe2\x09\xe6\xcd\xf7\xde\x14\x47\x62"
    "\xd0\x7a\xbb\x8c\x14\xca\x85\x56\x20\x0e\xc5\x44\x02\x8a\x46\xd6\x12\x8d\xd0\x58\xb1\x06\xb6\x8f\x6a\xc0\x76\xdd"
    "\x70\x1d\xa7\x30\xce\x5d\x07\xc3\x1a\x9c\x07\x92\x50\x84\x3d\x55\x10\x08\xa1\xf7\xed\x78\xee\x4f\xce\xef\x6e\xe1"
    "\xb6\x3b\x5c\x15\x3a\x8c\x6f\x2d\xec\xcb\xe1\x9d\x31\xc6\x3f\x14\x63\x65\xf8\x0a\x40\x2a\xc1\xea\x0d\x56\x19\xcc"
    "\x60\x28\x1a\x38\xa5\x9d\x3a\xdb\x49\x8b\x2b\x87\x71\x06\x32\xc9\xcb\x59\x66\xd6\x3a\x37\xcb\x94\xd4\x5e\x8e\xce"
    "\x7a\x70\x73\x12\xb1\x5c\x6c\xd7\x7e\xbf\xbd\xfe\x44\x29\xa0\x9d\xfa\x58\x82\x47\x2d\x23\x84\x57\xb0\x27\x8e\x49"
    "\xa9\xc4\x73\x67\x0a\xeb\x23\x26\xaf\xef\x2c\x9d\xb3\x44\xce\x32\xcf\xa0\xdc\x64\x49\xc3\xe7\xe5\x61\x17\xec\x7e"
    "\x53\xfe\xaf\x1d\x9f\x76\x21\xa0\xdf\x0e\xcf\xf3\xc3\xa3\xfa\x9b\x91\x11\x51\xfe\x02\x82\xcc\x77\x2c");
static const std::string kRpa2Protocol2 = Bin(
    "\x52\x50\x41\x2d\x32\x2e\x30\x20\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x30\x34\x62\x0a\x4d\x61\x64"
    "\x65\x20\x77\x69\x74\x68\x20\x52\x65\x6e\x27\x50\x79\x2e\x6c\x61\x62\x65\x6c\x20\x73\x74\x61\x72\x74\x3a\x0a\x75"
    "\x6e\x69\x63\x6f\x64\x65\x47\x20\x72\x65\x73\x74\x6f\x6e\x65\x2d\x74\x77\x6f\x78\xda\x6b\x60\xaa\x2d\x64\xd0\x88"
    "\xe0\x62\x60\x60\x28\x4e\x2e\xca\x2c\x28\xd1\x2b\x2a\xa8\x2c\x64\x8c\x2d\x64\xf2\xd6\xf2\xe6\x6d\x2b\x64\x4e\x8c"
    "\x90\x01\xca\x65\xe6\x26\xa6\xa7\x16\xeb\x1f\x5e\x59\x72\x78\xa5\xfe\xb3\xe9\x4b\x9f\xcd\x59\xa3\xf0\x61\xfe\x8c"
    "\x06\xbd\x92\x8a\x92\x42\x96\xd8\x42\x56\x6f\x73\x6f\xf6\xb6\x42\xb6\xc4\x08\x3e\x84\xea\x82\xa2\x54\xbd\xa4\xcc"
    "\xbc\x42\xf6\xd8\x42\x0e\x6f\x3b\x6f\xb6\xe4\xf8\xe4\xfc\x94\xd4\xe4\x62\xae\xd4\x3c\x10\x83\xab\x90\x33\x82\x0d"
    "\xa8\xfa\x50\x67\x80\xdf\xe1\xfd\x85\x5c\x60\x4e\x4e\x62\x49\x66\x9e\x61\x21\x77\x5b\x21\x4f\x50\x21\x6f\x7b\x21"
    "\x5f\x62\x04\x27\x50\x38\x35\xb7\xa0\xa4\x12\x6c\x19\x7f\x6c\xa1\x80\xb7\x8b\x37\x43\x5b\xa1\x20\x8a\x65\x25\xe5"
    "\xf9\x60\x79\xa1\xd8\x42\x61\x0d\xa0\x02\x96\xb6\x42\x11\x6f\x0f\x6f\xe6\xb6\x42\xd1\xd4\x52\x3d\x00\x09\xad\x49"
    "\x03");
static const std::string kZlibDynamic = Bin(
    "\x78\xda\x1d\xd1\xc9\x01\x04\x31\x08\x03\xc1\x84\xfa\x81\x00\x63\x93\x7f\x62\xab\xd9\xbf\xb8\x8a\x40\x24\x45\x73"
    "\x18\x2e\x8f\x45\x81\x84\x12\x15\x6a\x74\xd0\xa0\x8b\x1e\x5a\x32\x48\xd7\x24\x59\x64\x93\x87\x1c\xf2\x92\x8f\x5c"
    "\x2a\x28\x51\x6e\x59\x54\x53\x87\x1a\xea\x52\x8f\x5a\x3a\x68\xd1\x49\x7b\x62\xd3\x87\x1e\xfa\xd2\x8f\x5e\x4e\x70"
    "\xc4\x49\x4e\x71\xbc\xd0\xe1\x0c\xe7\x72\x1e\x67\x99\x60\xc4\x24\x53\x4c\x33\xde\x77\x98\xcb\x3c\x66\xb9\xc1\x15"
    "\x37\xb9\xc5\x6d\xee\xe1\xfa\x9c\xcb\x7d\xdc\xe5\x05\x4f\xbc\xe4\x15\xaf\x79\x87\x37\x3c\x5f\xfb\x78\xcb\x06\x2b"
    "\x36\xd9\x62\x9b\x3d\xec\xb0\x97\x35\xc6\xa7\x61\x8e\xb0\x47\x18\x24\x2c\x12\x26\x09\x9b\x84\x51\xc2\x2a\x61\x96"
    "\x70\xee\xcf\xe6\xdc\x07\xf7\xc9\x7d\x74\x9f\xdd\x87\xf7\xe9\x7d\x7c\xf6\x93\x01\x95\x9f\xaf\x73\x36\x94\x11\x65"
    "\x45\x99\x51\x76\x94\x21\x65\x49\x99\x52\xb6\x54\x7d\x8f\x70\xce\x9c\xb2\xa7\x0c\x2a\x8b\xca\xa4\xb2\xa9\x8c\x2a"
    "\xab\xca\xac\xea\xef\x63\xce\x59\x56\xa6\x95\x6d\x65\x5c\xf5\xf2\x03\x98\x21\x5e\x84");
static const std::string kZlibFixed = Bin(
    "\x78\x01\x4b\x4c\x4a\x4e\xc4\x40\x0a\x19\xa9\x39\x39\xf9\x00\x8f\x9e\x0a\x3f");

// zlib data without compression.
static std::string StoredZlib(const std::string& data) {
    std::string out = Bin("\x78\x01");
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(data.size() - pos, 0xFFFF);
        out += pos + n == data.size() ? '\1' : '\0';
        for (const size_t v : {n, n ^ 0xFFFF}) {
            out += static_cast<char>(v);
            out += static_cast<char>(v >> 8);
        }
        out.append(data, pos, n);
        pos += n;
    } while (pos < data.size());
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const char c : data) {
        a = (a + static_cast<unsigned char>(c)) % 65521;
        b = (b + a) % 65521;
    }
    for (const std::uint32_t v : {b >> 8, b, a >> 8, a}) {
        out += static_cast<char>(v);
    }
    return out;
}

// RPA-3.0 archive (key 0) made of a body and of the bytes stored as its index.
static std::string RawRpa(const std::string& body, const std::string& index, const char* signature = "RPA-3.0") {
    char head[64];
    sprintf_s(head, "%s %016llx 00000000\n", signature, static_cast<unsigned long long>(34 + body.size()));
    return head + body + index;
}

static std::string PickleInt(size_t v) {
    std::string s = "J";
    for (int i = 0; i < 4; ++i) {
        s += static_cast<char>(v >> (8 * i));
    }
    return s;
}

static std::string RpaOf(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string body;
    std::string index = "}(";
    for (const auto& [name, content] : entries) {
        index += "X" + PickleInt(name.size()).substr(1) + name + "]" + PickleInt(34 + body.size()) +
                 PickleInt(content.size()) + "\x86" + "a";
        body += content;
    }
    return RawRpa(body, StoredZlib(index + "u."));
}

static void TestRpa() {
    wprintf(L"[Ren'Py archives]\n");
    const std::wstring dir = Dir(L"rpa");
    std::string out;
    std::string numbers;
    for (int i = 0; i < 150; ++i) {
        numbers += std::to_string(i) + ",";
    }
    CHECK(InflateZlib(kZlibDynamic, 10000, &out) && out == numbers, L"zlib: dynamic codes");
    CHECK(InflateZlib(kZlibFixed, 10000, &out) && out == "abcabcabcabcabcabcabc hello", L"zlib: fixed codes");
    CHECK(InflateZlib(StoredZlib(std::string(70000, 'x')), 70000, &out) && out == std::string(70000, 'x'), L"zlib: stored blocks");
    CHECK(!InflateZlib(kZlibDynamic, numbers.size() - 1, &out) && !InflateZlib(StoredZlib("abc"), 2, &out), L"zlib: size limit");
    bool refused = true;
    for (size_t n = 0; n < kZlibDynamic.size(); ++n) {
        refused = refused && !InflateZlib(kZlibDynamic.substr(0, n), 10000, &out);
    }
    CHECK(refused, L"zlib: cut at any place");
    int accepted = 0;
    for (size_t bit = 0; bit < kZlibDynamic.size() * 8; ++bit) {
        std::string bad = kZlibDynamic;
        bad[bit / 8] = static_cast<char>(bad[bit / 8] ^ 1 << (bit % 8));
        accepted += InflateZlib(bad, 10000, &out);
    }
    // The checksum is weak: zlib itself accepts 6 of these 1960 streams, the same ones.
    CHECK(accepted == 6, L"zlib: any changed bit, same answers as zlib");

    ArcProgress progress;
    ArcError e;
    const std::wstring unicode = L"images\\été\\日本 \U0001F600.txt";
    const std::pair<const wchar_t*, const std::string*> samples[] = {
        {L"p5.rpa", &kRpa3Protocol5}, {L"p2.rpa", &kRpa3Protocol2}, {L"p0.rpa", &kRpa3Protocol0}, {L"v2.rpa", &kRpa2Protocol2}};
    for (const auto& [name, data] : samples) {
        const std::wstring rpa = JoinPath(dir, name);
        WriteBytes(rpa, *data);
        const auto list = ListArchive(L"", rpa, {}, progress, &e);
        std::vector<FileItem> items;
        CHECK(list && list->entries.size() == 5 && list->skipped == 0 && list->type == (data == &kRpa2Protocol2 ? L"RPA-2.0" : L"RPA-3.0"),
              (std::wstring(name) + L": listed with its type").c_str());
        CHECK(list && ArchiveFolder(*list, L"images", rpa + L"\\images", true, &items) && items.size() == 3,
              (std::wstring(name) + L": folders deduced").c_str());
        const std::wstring dest = Dir((std::wstring(L"rpa\\out-") + name).c_str());
        const auto job = Job(ExtractRequest(rpa, dest));
        CHECK(job->message.empty() && MoveIntoPlace(*job), (std::wstring(name) + L": extracted").c_str());
        const auto tree = Tree(dest);
        CHECK(tree.size() == 7 && tree.count(unicode) && ReadBytes(JoinPath(dest, unicode)) == "unicode" &&
                  ReadBytes(JoinPath(dest, L"script.rpy")) == "label start:\n" && ReadBytes(JoinPath(dest, L"empty.txt")).empty() &&
                  Exists(JoinPath(dest, L"empty.txt")),
              (std::wstring(name) + L": content").c_str());
        CHECK(ReadBytes(JoinPath(dest, L"images\\pre.bin")) == "\x89PN\xffG rest" && ReadBytes(JoinPath(dest, L"images\\two.txt")) == "one-two",
              (std::wstring(name) + L": prefix and segments").c_str());
    }

    // Part of an archive, one file, Internet mark, cancellation.
    const std::wstring rpa = JoinPath(dir, L"p5.rpa");
    WriteBytes(rpa + L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
    std::wstring dest = Dir(L"rpa\\part");
    ArcJobRequest r = ExtractRequest(rpa, dest);
    r.base = L"images";
    r.items = {L"images\\été", L"images\\two.txt"};
    MoveIntoPlace(*Job(r));
    auto tree = Tree(dest);
    CHECK(tree.size() == 3 && tree.count(L"two.txt") && tree.count(L"été\\日本 \U0001F600.txt"), L"only the selected items");
    CHECK(IsFromInternetZone(JoinPath(dest, L"two.txt")), L"Internet mark copied");
    r.kind = ArcJobKind::Open;
    r.items = {L"images\\two.txt"};
    const auto opened = Job(r);
    CHECK(ReadBytes(opened->created) == "one-two" && (GetFileAttributesW(opened->created.c_str()) & FILE_ATTRIBUTE_READONLY),
          L"one file opened from a read-only copy");
    dest = Dir(L"rpa\\cancel");
    const auto cancelled = Job(ExtractRequest(rpa, dest), {}, true);
    CHECK(cancelled->cancelled && EnumerateDirectory(dest, true).empty(), L"cancelled before the start, nothing left");
    const std::wstring large = JoinPath(dir, L"large.rpa");
    WriteBytes(large, RpaOf({{"a.bin", std::string(5 << 20, 'a')}, {"b.bin", std::string(5 << 20, 'b')}}));
    const std::wstring half = Dir(L"rpa\\half");
    ArcProgress stopped;
    size_t skipped = 0;
    std::atomic<bool> finished{false};
    std::thread canceller([&] {
        while (stopped.done == 0 && !finished) {
            std::this_thread::yield();
        }
        stopped.cancel = true;
    });
    e = ExtractArchive(L"", large, {}, {}, half, {}, stopped, &skipped);
    finished = true;
    canceller.join();
    CHECK(e.status == ArcStatus::Cancelled && stopped.total == 10u << 20, L"cancelled during the extraction");

    // Hostile names.
    const std::wstring bad = JoinPath(dir, L"names.rpa");
    WriteBytes(bad, RpaOf({{"good.txt", "good"}, {"../up.txt", "x"}, {"a/../../up2.txt", "x"}, {"C:/Windows/Temp/ne-abs.txt", "x"},
                           {"/ne-root.txt", "x"}, {"good.txt:stream", "x"}, {"\xff\xfe", "x"}, {"", "x"}, {"GOOD.TXT", "duplicate"},
                           {"good.txt/below", "x"}}));
    const auto list = ListArchive(L"", bad, {}, progress, &e);
    CHECK(list && list->skipped == 7, L"unsafe names not listed");
    dest = Dir(L"rpa\\names");
    const auto names = Job(ExtractRequest(bad, dest));
    MoveIntoPlace(*names);
    tree = Tree(dest);
    CHECK(tree.size() == 1 && ReadBytes(JoinPath(dest, L"good.txt")) == "good" && names->message.find(L"9") != std::wstring::npos,
          L"only the safe entry is written, the others are reported");
    CHECK(!Exists(JoinPath(dir, L"up.txt")) && !Exists(JoinPath(g_base, L"up2.txt")), L"nothing written outside the destination");

    // Damaged or hostile indexes.
    const std::string name = "X" + PickleInt(1).substr(1) + "a";
    auto index = [&](const std::string& value) { return RawRpa("body", StoredZlib("}" + name + value + "s.")); };
    std::string checksum = kRpa3Protocol5;
    checksum.back() = static_cast<char>(~checksum.back());
    std::string cycle = "}q";
    cycle += '\0';
    cycle += name + "]q\x01h\x01" "as.";
    std::string bomb = "}(";
    for (int i = 0; i < 100; ++i) {
        const std::string n = std::to_string(1000 + i);
        bomb += "X" + PickleInt(n.size()).substr(1) + n + "]" + PickleInt(34) + PickleInt(1 << 20) + "\x86" "a";
    }
    bomb = RawRpa(std::string(1 << 20, 'x'), StoredZlib(bomb + "u."));
    const std::pair<const wchar_t*, std::string> damaged[] = {
        {L"offset out of the file", index("]" + PickleInt(5000) + PickleInt(1) + "\x86" "a")},
        {L"length out of the file", index("]" + PickleInt(34) + PickleInt(5000) + "\x86" "a")},
        {L"negative length", index("]" + PickleInt(34) + PickleInt(~size_t{0}) + "\x86" "a")},
        {L"entries that share the same bytes to fill the disk", bomb},
        {L"list that contains itself", RawRpa("", StoredZlib(cycle))},
        {L"not a dictionary", RawRpa("", StoredZlib("]."))},
        {L"empty stack", RawRpa("", StoredZlib("."))},
        {L"no index", RawRpa("", "")},
        {L"index cut", kRpa3Protocol5.substr(0, kRpa3Protocol5.size() - 20)},
        {L"wrong checksum", checksum},
        {L"index offset out of the file", "RPA-3.0 00000000ffffffff 00000000\n"},
        {L"header not hexadecimal", "RPA-3.0 00000000zzzzzzzz 00000000\n"},
        {L"header cut", "RPA-3.0 0000"},
    };
    dest = Dir(L"rpa\\damaged");
    for (const auto& [label, data] : damaged) {
        const std::wstring path = JoinPath(dir, L"damaged.rpa");
        WriteBytes(path, data);
        const bool listed = ListArchive(L"", path, {}, progress, &e) != nullptr;
        const auto job = Job(ExtractRequest(path, dest));
        CHECK(!listed && e.status == ArcStatus::Damaged && e.type == L"RPA-3.0" && job->message.find(L"RPA-3.0") != std::wstring::npos &&
                  job->extracted.empty() && EnumerateDirectory(dest, true).empty(),
              (std::wstring(L"damaged: ") + label).c_str());
    }

    // Indexes that try to run code: a warning of their own.
    const std::string osSystem = "\x8c\x02" "os" "\x8c\x06" "system" "\x93";
    const std::pair<const wchar_t*, std::string> code[] = {
        {L"call of a function", RawRpa("", StoredZlib("cos\nsystem\n(S'calc.exe'\ntR."))},
        {L"name of a function", index("cos\nsystem\n")},
        {L"call of a function, protocol 4", RawRpa("", StoredZlib("\x80\x04" + osSystem + "\x8c\x04" "calc" "\x85R."))},
        {L"hidden in a normal index", index("]" + PickleInt(34) + PickleInt(1) + osSystem + "\x87" "a")},
        {L"function name that is not text", RawRpa("", StoredZlib("K\x01K\x02\x93."))},
        {L"object", RawRpa("", StoredZlib("(ios\nsystem\n."))},
        {L"new object", RawRpa("", StoredZlib("})\x81."))},
        {L"state of an object", RawRpa("", StoredZlib("}}b."))},
        {L"registered function", RawRpa("", StoredZlib("\x82\x01."))},
        {L"persistent object", RawRpa("", StoredZlib("Px\n."))},
    };
    for (const auto& [label, data] : code) {
        const std::wstring path = JoinPath(dir, L"code.rpa");
        WriteBytes(path, data);
        const bool listed = ListArchive(L"", path, {}, progress, &e) != nullptr;
        const auto job = Job(ExtractRequest(path, dest));
        CHECK(!listed && e.status == ArcStatus::RunsCode && e.type == L"RPA-3.0" &&
                  job->message.find(T(S::ArcRunsCode)) != std::wstring::npos && job->extracted.empty() &&
                  EnumerateDirectory(dest, true).empty(),
              (std::wstring(L"tries to run code: ") + label).c_str());
    }

    // Types.
    WriteBytes(JoinPath(dir, L"old.rpi"), "x");
    const struct {
        const wchar_t* file;
        std::string data;
        const wchar_t* type;
    } types[] = {
        {L"v32.rpa", RawRpa("", "", "RPA-3.2"), L"RPA-3.2"}, {L"v40.rpa", RawRpa("", "", "RPA-4.0"), L"RPA-4.0"},
        {L"zix.rpa", "ZiX-12B\nrest", L"ZiX-12B"},          {L"old.rpa", "raw data", L"RPA-1.0"},
        {L"text.rpa", "this is not an archive", L"?"},      {L"zero.rpa", "", L"?"},
        {L"control.rpa", "RPA-9\x1b[31m ", L"?"},
    };
    dest = Dir(L"rpa\\types");
    for (const auto& t : types) {
        const std::wstring path = JoinPath(dir, t.file);
        WriteBytes(path, t.data);
        const bool listed = ListArchive(L"", path, {}, progress, &e) != nullptr;
        const auto job = Job(ExtractRequest(path, dest));
        CHECK(!listed && e.status == ArcStatus::Unsupported && e.type == t.type &&
                  job->message.find(ArchiveTypeText(t.type)) != std::wstring::npos && EnumerateDirectory(dest, true).empty(),
              (std::wstring(L"unsupported type reported: ") + t.type).c_str());
    }
    CHECK(!NeedsSevenZip(L"A.RPA") && NeedsSevenZip(L"a.zip") && IsArchiveName(L"a.RPA") && ArchiveStem(L"a.rpa") == L"a", L"extension");
}

// --- Sandboxed reader --------------------------------------------------------------------------

static int Children(std::wstring* names = nullptr) {
    const HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W p{sizeof(p)};
    int n = 0;
    for (BOOL more = Process32FirstW(h, &p); more; more = Process32NextW(h, &p)) {
        if (p.th32ParentProcessID == GetCurrentProcessId() && _wcsicmp(p.szExeFile, L"whoami.exe") != 0 &&
            _wcsicmp(p.szExeFile, L"conhost.exe") != 0) {
            ++n;
            if (names) {
                *names += std::wstring(p.szExeFile) + L" (" + std::to_wstring(p.th32ProcessID) + L", " + std::to_wstring(p.cntThreads) + L" threads) ";
            }
        }
    }
    CloseHandle(h);
    return n;
}

static void TestSandbox() {
    wprintf(L"[Sandbox]\n");
    const std::wstring dir = Dir(L"sandbox");
    const std::wstring archive = JoinPath(dir, L"a.rpa");
    WriteBytes(archive, RpaOf({{"a.txt", "content"}}));
    const std::wstring secret = JoinPath(dir, L"secret.txt");
    WriteBytes(secret, "secret");

    // Everything the reader tries works here, outside the sandbox: a failure inside means something.
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const SOCKET server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    bind(server, reinterpret_cast<const sockaddr*>(&address), size);
    listen(server, 5);
    getsockname(server, reinterpret_cast<sockaddr*>(&address), &size);
    g_testReaderText = secret + L"|" + std::to_wstring(GetCurrentProcessId()) + L"|" + std::to_wstring(ntohs(address.sin_port));
    const DWORD outside = TryEverything(g_testReaderText);
    CHECK(outside == 511, (L"the 9 attempts are valid outside the sandbox: " + std::to_wstring(outside)).c_str());
    DeleteFileW((secret + L".new").c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\NativeExplorerTest");

    ArcProgress progress;
    ArcError e;
    for (const bool copy : {false, true}) {
        g_testReaderCopy = copy;
        g_testReader = 1;
        {
            ArchiveHostClient client(progress);
            e = client.Open(L"unused", JoinPath(dir, L"a.rpa"), {}, 0);
        }
        CHECK(e.status == ArcStatus::Failed && e.code == 0x1000,
              ((copy ? L"from the local copy: " : L"files, registry, programs, memory, network all refused: ") + std::to_wstring(e.code)).c_str());
        g_testReader = 0;
        ArchiveHostClient client(progress);
        e = client.Open({}, archive, {}, 0);
        CHECK(e.Ok() && client.Entries().size() == 1 && client.Type() == L"RPA-3.0", L"the same process reads an archive");
    }
    g_testReaderCopy = false;
    CHECK(!Exists(secret + L".new") && ReadBytes(secret) == "secret", L"nothing changed by the attempts");
    closesocket(server);

    // Several archives at once, while the registration of the sandbox disappears.
    std::atomic<int> read{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 5; ++i) {
                ArcProgress own;
                ArchiveHostClient client(own);
                const ArcError result = client.Open({}, archive, {}, 0);
                if (result.Ok()) {
                    ++read;
                } else {
                    wprintf(L"  %s\n", result.Text().c_str());
                }
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    CHECK(read == 30, L"30 archives read, 6 at a time");
    DeleteAppContainerProfile(L"NativeExplorer.ArchiveReader");
    {
        ArchiveHostClient client(progress);
        e = client.Open({}, archive, {}, 0);
        CHECK(e.Ok(), L"registration of the sandbox removed by something else: made again");
    }

    // Reader that misbehaves.
    const struct {
        std::uint32_t mode;
        const wchar_t* label;
    } hostile[] = {
        {2, L"crash"}, {4, L"oversized message"}, {5, L"wrong order"}, {6, L"damaged list"}, {8, L"type that is not one"},
        {21, L"entry that does not exist"}, {22, L"same entry twice"}, {23, L"more data than announced"},
        {24, L"data before any entry"}, {25, L"file missing at the end"}, {26, L"crash halfway"},
    };
    const std::wstring dest = Dir(L"sandbox\\out");
    for (const auto& h : hostile) {
        g_testReader = h.mode;
        const auto job = Job(ExtractRequest(archive, dest));
        std::wstring children;
        const bool noChild = Children(&children) == 0;
        const size_t left = EnumerateDirectory(dest, true).size();
        const bool stopped = job->message.find(T(S::ArcReaderStopped)) != std::wstring::npos;
        if (!stopped || !noChild || left > 0) {
            wprintf(L"  message: %s | items left: %zu | processes: %s\n", job->message.c_str(), left, children.c_str());
        }
        CHECK(stopped && job->extracted.empty() && job->stagingDir.empty() && left == 0 && noChild,
              (std::wstring(L"hostile reader: ") + h.label).c_str());
    }
    g_testReader = 20;
    MoveIntoPlace(*Job(ExtractRequest(archive, dest)));
    CHECK(Tree(dest).size() == 2 && ReadBytes(JoinPath(dest, L"b.txt")) == "bbbb", L"the same test with a correct reader");

    size_t skipped = 0;
    for (const std::uint32_t mode : {3u, 27u}) {
        g_testReader = mode;
        ArcProgress p;
        std::thread cancel([&] {
            Sleep(300);
            p.cancel = true;
        });
        const ULONGLONG start = GetTickCount64();
        e = ExtractArchive({}, archive, {}, {}, Dir(mode == 3 ? L"sandbox\\hang" : L"sandbox\\half"), {}, p, &skipped);
        const ULONGLONG time = GetTickCount64() - start;
        cancel.join();
        CHECK(e.status == ArcStatus::Cancelled && time < 2000 && Children() == 0,
              mode == 3 ? L"reader that does not answer: cancelled" : L"reader that stops halfway: cancelled");
    }

    // Other parts of an archive.
    WriteBytes(JoinPath(dir, L"b.rar"), "x");
    WriteBytes(JoinPath(dir, L"b.r00"), "x");
    WriteBytes(JoinPath(dir, L"other.r00"), "x");
    CreateDirectoryW(JoinPath(dir, L"b.r01").c_str(), nullptr);
    g_testReader = 7;
    const std::pair<std::wstring, DWORD> parts[] = {
        {L"b.r00", 2}, {L"b.r01", 1}, {L"b.r02", 1}, {L"other.r00", 1}, {L"secret.txt", 1}, {L"..\\sandbox\\b.r00", 1},
        {secret, 1},   {L"b.r00:x", 1}, {L"b.rar", 1}, {L"", 1}};
    for (const auto& [name, answer] : parts) {
        g_testReaderText = name;
        ArchiveHostClient client(progress);
        e = client.Open(L"unused", JoinPath(dir, L"b.rar"), {}, 0);
        CHECK(e.code == answer, ((answer == 2 ? L"part given: " : L"part refused: ") + name).c_str());
    }
    CHECK(IsVolumeName(L"A.part01.rar", L"a.part02.rar") && IsVolumeName(L"a.r00", L"a.r01") == false &&
              !IsVolumeName(L"a.part1.rar", L"a.part.rar") && !IsVolumeName(L"a.part1.rar", L"a.part1.exe") &&
              !IsVolumeName(L"a.part1.rar", L"b.part2.rar") && IsVolumeName(L"a.zip", L"a.z01") && !IsVolumeName(L"a.zip", L"a.zip") &&
              !IsVolumeName(L"a.7z", L"a.7z.002") && !IsVolumeName(L"a.rar", L"a.exe") && IsVolumeName(L"a.rar", L"a.s05"),
          L"names of the parts");

    // Disk space.
    g_testReader = 9;
    e = ExtractArchive({}, archive, {}, {}, Dir(L"sandbox\\bomb"), {}, progress, &skipped);
    CHECK(e.status == ArcStatus::Failed && e.code == ERROR_DISK_FULL, L"refused if the announced size does not fit");
    WriteBytes(JoinPath(dir, L"c.tar.gz"), "x");
    g_testReader = 3;
    g_testDiskBudget = 0;
    e = ExtractArchive(L"unused", JoinPath(dir, L"c.tar.gz"), {}, {}, Dir(L"sandbox\\targz"), {}, progress, &skipped);
    CHECK(e.status == ArcStatus::Failed && e.code == ERROR_DISK_FULL, L".tar.gz: stopped when the temporary file fills the disk");
    g_testDiskBudget = ~0ull;
    g_testReader = 0;
    CHECK(DiskBudget(dir) > 0 && DiskBudget(dir) < ~0ull, L"free space known");

    // List messages.
    WireWriter w;
    RawEntry entry;
    entry.path = L"été\\日本.txt";
    entry.size = 5;
    entry.sizeKnown = true;
    entry.modified = 7;
    entry.attributes = 3;
    EncodeEntry(w, entry);
    std::vector<RawEntry> decoded;
    CHECK(DecodeEntries(w.bytes, &decoded) && decoded.size() == 1 && decoded[0].path == entry.path && decoded[0].size == 5 &&
              decoded[0].sizeKnown && !decoded[0].isDir && decoded[0].modified == 7 && decoded[0].attributes == 3,
          L"entry encoded and decoded");
    bool refused = true;
    for (size_t n = 1; n < w.bytes.size(); ++n) {
        std::vector<RawEntry> none;
        refused = refused && !DecodeEntries({w.bytes.begin(), w.bytes.begin() + static_cast<ptrdiff_t>(n)}, &none);
    }
    CHECK(refused, L"cut messages refused");
}

// A picture of one color, encoded by Windows (container: GUID_ContainerFormatPng, Jpeg…).
static std::string EncodePicture(UINT width, UINT height, DWORD bgra, REFGUID container) {
    IWICImagingFactory* factory = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IStream* stream = nullptr;
    std::string out;
    std::vector<DWORD> pixels(static_cast<size_t>(width) * height, bgra);
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) && SUCCEEDED(factory->CreateEncoder(container, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(width, height)) &&
        SUCCEEDED(frame->SetPixelFormat(&format))) {
        IWICBitmap* bitmap = nullptr;
        if (SUCCEEDED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGRA, width * 4,
                                                      static_cast<UINT>(pixels.size() * 4), reinterpret_cast<BYTE*>(pixels.data()),
                                                      &bitmap)) &&
            SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
            HGLOBAL memory = nullptr;
            GetHGlobalFromStream(stream, &memory);
            STATSTG stat{};
            stream->Stat(&stat, STATFLAG_NONAME);
            out.assign(static_cast<const char*>(GlobalLock(memory)), static_cast<size_t>(stat.cbSize.QuadPart));
            GlobalUnlock(memory);
        }
        if (bitmap) {
            bitmap->Release();
        }
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{frame, encoder, stream, factory}) {
        if (u) {
            u->Release();
        }
    }
    return out;
}

// Channels within a few steps of each other (JPEG is not exact).
static bool NearColor(const DecodedPicture& p, DWORD bgra) {
    if (p.pixels.size() < 4) {
        return false;
    }
    const BYTE* c = p.pixels.data() + (p.pixels.size() / 8) * 4;  // a pixel in the middle
    for (int k = 0; k < 4; ++k) {
        if (abs(static_cast<int>(c[k]) - static_cast<int>((bgra >> (8 * k)) & 0xFF)) > 8) {
            return false;
        }
    }
    return true;
}

// Pictures inside archives: read by the archive reader, decoded by the picture decoder.
static void TestPictures() {
    wprintf(L"[Pictures inside archives]\n");
    const std::wstring dir = Dir(L"pictures");
    const DWORD red = 0xFFFF0000;
    const DWORD blue = 0xFF0000FF;
    const std::string png = EncodePicture(400, 200, red, GUID_ContainerFormatPng);
    const std::string jpg = EncodePicture(100, 300, blue, GUID_ContainerFormatJpeg);
    CHECK(!png.empty() && !jpg.empty(), L"test pictures made");
    std::string bomb = png;  // a valid picture, too large to be read
    bomb.resize(static_cast<size_t>(kMaxPictureBytes) + 1, '\0');
    const std::vector<std::pair<std::string, std::string>> content = {
        {"red.png", png}, {"blue.jpg", jpg}, {"broken.png", png.substr(0, 60)}, {"bomb.png", bomb}, {"notes.txt", "text"}};

    std::vector<std::wstring> archives = {JoinPath(dir, L"p.rpa")};
    WriteBytes(archives[0], RpaOf(content));
    if (!g_tools.sevenZipDll.empty()) {
        archives.push_back(JoinPath(dir, L"p.zip"));
        WriteZip(archives.back(), content);
        // A "solid" 7z, made by 7-Zip itself.
        const std::wstring files = Dir(L"pictures\\files");
        for (const auto& [name, data] : content) {
            WriteBytes(JoinPath(files, std::wstring(name.begin(), name.end())), data);
        }
        ArcJobRequest r;
        r.kind = ArcJobKind::Create;
        r.sources = {JoinPath(files, L"red.png"), JoinPath(files, L"blue.jpg"), JoinPath(files, L"broken.png"),
                     JoinPath(files, L"bomb.png"), JoinPath(files, L"notes.txt")};
        r.destDir = dir;
        r.baseName = L"p";
        r.extension = L".7z";
        archives.push_back(Job(r)->created);
    }
    for (const auto& archive : archives) {
        const std::wstring label = PathFindExtensionW(archive.c_str());
        ArcProgress progress;
        ArchiveHostClient client(progress);
        ArcError e = client.Open(g_tools.sevenZipDll, archive, {}, 0);
        CHECK(e.Ok() && client.Entries().size() == content.size(), (label + L": listed").c_str());
        std::map<std::wstring, std::uint32_t> index;
        std::vector<std::uint32_t> all;
        for (std::uint32_t i = 0; i < client.Entries().size(); ++i) {
            index[client.Entries()[i].path] = i;
            all.push_back(i);
        }
        std::map<std::uint32_t, std::vector<BYTE>> fetched;
        for (int round = 0; round < 2 && e.Ok(); ++round) {  // the same reader serves several requests
            fetched.clear();
            e = client.Fetch(all, [&](std::uint32_t i, std::vector<BYTE>& bytes) { fetched[i] = std::move(bytes); });
        }
        const auto same = [&](const wchar_t* name, const std::string& data) {
            const auto f = fetched.find(index[name]);
            return f != fetched.end() && std::string(f->second.begin(), f->second.end()) == data;
        };
        CHECK(e.Ok() && same(L"red.png", png) && same(L"blue.jpg", jpg) && same(L"notes.txt", "text") &&
                  fetched.find(index[L"bomb.png"]) == fetched.end(),
              (label + L": entries read into memory, twice; the one over the limit left out").c_str());
        std::vector<std::uint32_t> one = {index[L"blue.jpg"]};
        fetched.clear();
        e = client.Fetch(one, [&](std::uint32_t i, std::vector<BYTE>& bytes) { fetched[i] = std::move(bytes); });
        CHECK(e.Ok() && fetched.size() == 1 && same(L"blue.jpg", jpg), (label + L": one entry alone").c_str());

        PictureHostClient decoder(progress);
        DecodedPicture p;
        bool ok = decoder.Decode({png.begin(), png.end()}, L".png", 192, 192, &p);
        CHECK(ok && p.width == 192 && p.height == 96 && p.pixels.size() == 192 * 96 * 4 && NearColor(p, red),
              (label + L": PNG decoded, reduced to the box").c_str());
        ok = decoder.Decode({jpg.begin(), jpg.end()}, L".jpg", 768, 192, &p);
        CHECK(ok && p.width == 64 && p.height == 192 && NearColor(p, blue), (label + L": JPEG decoded").c_str());
        ok = decoder.Decode({png.begin(), png.begin() + 60}, L".png", 192, 192, &p);
        CHECK(!ok && p.pixels.empty(), (label + L": damaged picture: none").c_str());
        ok = decoder.Decode({png.begin(), png.end()}, L".png", 4096, 192, &p);
        CHECK(!ok, (label + L": box too large: refused").c_str());
        ok = decoder.Decode({png.begin(), png.end()}, L".png", 1000, 1000, &p);
        CHECK(ok && p.width == 400 && p.height == 200, (label + L": never enlarged").c_str());
    }
    if (g_fail) {
        return;
    }

    // Reader that misbehaves: the client stops it, in time.
    g_testPictureSilenceMs = 1000;
    g_testPictureBatchMs = 3000;
    const std::wstring archive = archives[0];
    const struct {
        std::uint32_t mode;
        bool ok;
        const wchar_t* label;
    } readers[] = {
        {30, true, L"correct reader"}, {31, false, L"more data than announced"}, {32, false, L"entries out of order"},
        {33, false, L"silent"}, {34, false, L"endless progress"}, {35, true, L"correct twice"},
        {36, false, L"entry not asked for"}, {37, false, L"data before any entry"},
    };
    for (const auto& r : readers) {
        g_testReader = r.mode;
        ArcError e;
        std::vector<std::wstring> got;
        const ULONGLONG start = GetTickCount64();
        {
            ArcProgress progress;
            ArchiveHostClient client(progress);
            e = client.Open({}, archive, {}, 0);
            for (int round = 0; round < (r.mode == 35 ? 2 : 1) && e.Ok(); ++round) {
                e = client.Fetch({0, 1}, [&](std::uint32_t i, std::vector<BYTE>& bytes) {
                    got.push_back(std::to_wstring(i) + L":" + std::wstring(bytes.begin(), bytes.end()));
                });
            }
        }  // a correct reader is ended here; the others already are
        const ULONGLONG time = GetTickCount64() - start;
        const bool expected = r.ok ? e.Ok() && got.size() == (r.mode == 35 ? 2u : 1u) && got[0] == L"0:aaaa"
                                   : !e.Ok() && (r.mode != 31 || got.empty());
        CHECK(expected && time < 5000 && Children() == 0, (std::wstring(L"hostile reader: ") + r.label).c_str());
    }
    g_testReader = 0;

    // Decoder that misbehaves.
    const struct {
        std::uint32_t mode;
        const wchar_t* label;
    } decoders[] = {{1, L"larger than asked"}, {2, L"fewer pixels than announced"}, {3, L"silent"}, {4, L"crash"}};
    for (const auto& d : decoders) {
        g_testDecoder = d.mode;
        ArcProgress progress;
        PictureHostClient decoder(progress);
        DecodedPicture p;
        const ULONGLONG start = GetTickCount64();
        const bool ok = decoder.Decode({png.begin(), png.end()}, L".png", 64, 64, &p);
        const ULONGLONG time = GetTickCount64() - start;
        g_testDecoder = 0;
        const bool after = decoder.Decode({png.begin(), png.end()}, L".png", 64, 64, &p);  // started again
        CHECK(!ok && time < 3000 && after && p.width == 64, (std::wstring(L"hostile decoder: ") + d.label).c_str());
    }
    {
        ArcProgress progress;
        PictureHostClient decoder(progress);
        DecodedPicture p;
        g_testDecoder = 4;
        for (int i = 0; i < 4; ++i) {
            decoder.Decode({png.begin(), png.end()}, L".png", 64, 64, &p);
        }
        g_testDecoder = 0;
        CHECK(!decoder.Decode({png.begin(), png.end()}, L".png", 64, 64, &p), L"decoder that keeps crashing: given up");
    }

    g_testPictureSilenceMs = kPictureSilenceMs;
    g_testPictureBatchMs = kPictureBatchMs;

    // The decoder's sandbox, seen from the inside.
    const std::wstring secret = JoinPath(dir, L"secret.txt");
    WriteBytes(secret, "secret");
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const SOCKET server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    bind(server, reinterpret_cast<const sockaddr*>(&address), size);
    listen(server, 5);
    getsockname(server, reinterpret_cast<sockaddr*>(&address), &size);
    g_testReaderText = secret + L"|" + std::to_wstring(GetCurrentProcessId()) + L"|" + std::to_wstring(ntohs(address.sin_port));
    g_testDecoder = 5;
    {
        ArcProgress progress;
        PictureHostClient decoder(progress);
        DecodedPicture p;
        g_testPictureSilenceMs = 60000;  // the blocked network connection takes about 20 s to fail
        const bool ok = decoder.Decode({png.begin(), png.end()}, L".png", 64, 64, &p);
        g_testPictureSilenceMs = kPictureSilenceMs;
        DWORD reached = ~0u;
        if (ok && p.pixels.size() == 4) {
            memcpy(&reached, p.pixels.data(), 4);
        }
        // Reading the registry (8) is allowed: the decoders need it. Nothing else.
        CHECK(ok && (reached & ~8u) == 0,
              (L"decoder: files, programs, other processes, executable memory, network all refused: " + std::to_wstring(reached)).c_str());
    }
    g_testDecoder = 0;
    closesocket(server);
    CHECK(!Exists(secret + L".new") && ReadBytes(secret) == "secret", L"nothing changed by the decoder");
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\NativeExplorerTest");
}

// What the writer restores, and archives in several parts.
static void TestDetails(const std::wstring& src) {
    wprintf(L"[Dates, attributes, solid and multi-part archives]\n");
    const std::wstring dir = Dir(L"details");
    const std::wstring files = Dir(L"details\\files");
    CreateDirectoryW(JoinPath(files, L"empty").c_str(), nullptr);
    for (int i = 0; i < 40; ++i) {
        WriteBytes(JoinPath(files, L"f" + std::to_wstring(i) + L".txt"), std::string(20000, static_cast<char>('a' + i % 26)));
    }
    const std::wstring marked = JoinPath(files, L"f1.txt");
    const FILETIME old{0, 0x01C00000};
    for (const auto& path : {marked, JoinPath(files, L"empty")}) {
        const HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        SetFileTime(h, nullptr, nullptr, &old);
        CloseHandle(h);
    }
    SetFileAttributesW(marked.c_str(), FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN);
    const std::wstring sevenZip = JoinPath(ParentPath(g_tools.sevenZipDll), L"7z.exe");
    const std::wstring solid = JoinPath(dir, L"solid.7z");
    if (Exists(sevenZip) && Run(sevenZip, {L"a", L"-bso0", L"-ms=on", solid, files}, dir)) {
        const std::wstring out = Dir(L"details\\out");
        MoveIntoPlace(*Job(ExtractRequest(solid, out)));
        CHECK(Tree(JoinPath(out, L"files")) == Tree(files), L"solid .7z: same content");
        WIN32_FILE_ATTRIBUTE_DATA d{};
        GetFileAttributesExW(JoinPath(out, L"files\\f1.txt").c_str(), GetFileExInfoStandard, &d);
        CHECK(CompareFileTime(&d.ftLastWriteTime, &old) == 0 && (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) &&
                  (d.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN),
              L"date and attributes of a file");
        GetFileAttributesExW(JoinPath(out, L"files\\empty").c_str(), GetFileExInfoStandard, &d);
        CHECK((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && CompareFileTime(&d.ftLastWriteTime, &old) == 0, L"empty folder with its date");
        ArcJobRequest r = ExtractRequest(solid, Dir(L"details\\one"));
        r.base = L"files";
        r.items = {L"files\\f30.txt"};
        MoveIntoPlace(*Job(r));
        CHECK(Tree(r.destDir).size() == 1 && ReadBytes(JoinPath(r.destDir, L"f30.txt")) == std::string(20000, 'e'), L"one file of a solid .7z");
    }
    const std::wstring gz = JoinPath(dir, L"zeros.bin.gz");
    const std::wstring zeros = JoinPath(dir, L"zeros.bin");
    WriteBytes(zeros, std::string(3 << 20, '\0'));
    if (Exists(sevenZip) && Run(sevenZip, {L"a", L"-bso0", L"-tgzip", gz, zeros}, dir)) {
        const std::wstring out = Dir(L"details\\full");
        g_testDiskBudget = 100;
        const auto full = Job(ExtractRequest(gz, out));
        g_testDiskBudget = ~0ull;
        CHECK(full->message.find(SystemErrorText(ERROR_DISK_FULL)) != std::wstring::npos && full->stagingDir.empty() &&
                  EnumerateDirectory(out, true).empty(),
              L"stopped before the disk is full, nothing left");
    }
    const std::wstring rar = g_tools.winRar.empty() ? std::wstring() : JoinPath(ParentPath(g_tools.winRar), L"Rar.exe");
    if (!Exists(rar)) {
        wprintf(L"  SKIPPED: multi-part .rar (Rar.exe not found)\n");
        return;
    }
    for (const bool oldNames : {false, true}) {
        const std::wstring name = oldNames ? L"old" : L"parts";
        std::vector<std::wstring> args = {L"a", L"-idq", L"-r", L"-ep1", L"-m0", L"-v700k"};
        if (oldNames) {
            args.insert(args.end(), {L"-ma4", L"-vn"});
        }
        args.insert(args.end(), {JoinPath(dir, name + L".rar"), src});
        const std::wstring first = JoinPath(dir, name + (oldNames ? L".rar" : L".part1.rar"));
        if (!Run(rar, args, dir) || !Exists(first)) {
            wprintf(L"  SKIPPED: this WinRAR cannot create %s\n", oldNames ? L"a.r00" : L"a.part2.rar");
            continue;
        }
        const std::wstring out = Dir((L"details\\" + name).c_str());
        MoveIntoPlace(*Job(ExtractRequest(first, out)));
        CHECK(Tree(JoinPath(out, FileNameOf(src))) == Tree(src), oldNames ? L"a.rar, a.r00…" : L"a.part1.rar, a.part2.rar…");
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && wcscmp(argv[1], kArchiveHostArg) == 0) {
        return RunArchiveHost(argc, argv);
    }
    if (argc > 1 && wcscmp(argv[1], kPictureHostArg) == 0) {
        return RunPictureHost(argc, argv);
    }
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
    TestRpa();
    TestSandbox();
    TestPictures();
    if (g_tools.sevenZipDll.empty()) {
        wprintf(L"  SKIPPED: 7-Zip is not installed, other archives are not tested\n");
    } else {
        const std::wstring src = MakeSource();
        TestCreate(src);
        TestSelection(src);
        TestHostile();
        TestInternetMark();
        TestPrograms(src);
        TestDetails(src);
    }
    CleanArchiveTemp();
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
