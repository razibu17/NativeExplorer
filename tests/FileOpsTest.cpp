// Test bench: runs FileOpManager / NameMatcher / ComputeDirSize against real files.
// Usage: FileOpsTest.exe <empty work folder> [folder on another volume]
// Built and run by tests/run-tests.ps1 (compiled with FILEOPS_TEST: no Recycle Bin confirmation).
#include "FileOps.h"
#include "Lang.h"
#include "ShellOps.h"

#include <bcrypt.h>
#include <clocale>
#include <cstdio>
#include <map>
#include <random>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "uuid.lib")

static int g_fail = 0;
#define CHECK(c, msg)                                                   \
    do {                                                                \
        if (c) {                                                        \
            wprintf(L"  ok   %s\n", msg);                               \
        } else {                                                        \
            wprintf(L"  FAIL %s  (line %d)\n", msg, __LINE__);          \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

std::wstring Sha256(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"<missing>";
    BCRYPT_ALG_HANDLE alg{};
    BCRYPT_HASH_HANDLE h{};
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
    std::vector<BYTE> buf(1 << 20);
    DWORD got = 0;
    while (ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr) && got) BCryptHashData(h, buf.data(), got, 0);
    BYTE out[32];
    BCryptFinishHash(h, out, 32, 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    wchar_t hex[65];
    for (int i = 0; i < 32; ++i) swprintf_s(hex + i * 2, 3, L"%02x", out[i]);
    return hex;
}

void WriteRandom(const std::wstring& path, size_t bytes, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<char> data(bytes);
    for (auto& c : data) c = (char)rng();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD w = 0;
    WriteFile(f, data.data(), (DWORD)data.size(), &w, nullptr);
    CloseHandle(f);
}

// Hashes of all files under root, by relative path.
std::map<std::wstring, std::wstring> TreeHashes(const std::wstring& root, const std::wstring& rel = L"") {
    std::map<std::wstring, std::wstring> m;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(JoinPath(JoinPath(root, rel), L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return m;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        const std::wstring r = rel.empty() ? fd.cFileName : JoinPath(rel, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            auto sub = TreeHashes(root, r);
            m.insert(sub.begin(), sub.end());
            m[r + L"\\"] = L"<dir>";
        } else {
            m[r] = Sha256(JoinPath(root, r));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return m;
}

HWND g_wnd;
FileOpManager g_ops;

std::unique_ptr<FileOpResult> RunOp(FileOpRequest req) {
    if (!g_ops.Start(g_wnd, std::move(req))) return nullptr;
    MSG msg;
    const ULONGLONG deadline = GetTickCount64() + 30000;
    while (GetTickCount64() < deadline) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_FILEOP_DONE) {
                g_ops.Finished();
                return std::unique_ptr<FileOpResult>(reinterpret_cast<FileOpResult*>(msg.lParam));
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
    wprintf(L"  TIMEOUT (a dialog may be waiting)\n");
    return nullptr;
}

std::vector<std::wstring> Children(const std::wstring& dir) {
    std::vector<std::wstring> v;
    for (auto& it : EnumerateDirectory(dir, true)) v.push_back(it.path);
    return v;
}

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");  // readable non-ASCII characters in the console
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage: FileOpsTest.exe <empty work folder> [folder on another volume]\n");
        return 2;
    }
    OleInitialize(nullptr);
    SetErrorMode(SEM_FAILCRITICALERRORS);
    g_wnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const std::wstring base = argv[1];
    const std::wstring src = JoinPath(base, L"src"), dst = JoinPath(argc > 2 ? std::wstring(argv[2]) : base, L"dst"), dst2 = JoinPath(argc > 2 ? std::wstring(argv[2]) : base, L"dst2");
    for (auto& d : {src, dst, dst2, JoinPath(src, L"sub"), JoinPath(src, L"sub\\deep")}) CreateDirectoryW(d.c_str(), nullptr);
    WriteRandom(JoinPath(src, L"big.bin"), 64 * 1024 * 1024, 1);
    WriteRandom(JoinPath(src, L"small.txt"), 1234, 2);
    WriteRandom(JoinPath(src, L"sub\\a.dat"), 300000, 3);
    WriteRandom(JoinPath(src, L"sub\\deep\\b.dat"), 77777, 4);
    const auto original = TreeHashes(src);

    wprintf(L"[String table]\n");
    {
        // printf conversion specifiers of a format string, in order ("%%" excluded).
        auto specs = [](const wchar_t* s) {
            std::wstring out;
            for (; *s; ++s) {
                if (*s != L'%') continue;
                if (s[1] == L'%') { ++s; continue; }
                do { out += *++s; } while (*s && !wcschr(L"diuxXcsfgeEpnS", *s));
                out += L'|';
            }
            return out;
        };
        int emptyCount = 0, mismatch = 0;
        for (int i = 0; i < static_cast<int>(S::Count); ++i) {
            SetLanguage(Lang::En);
            const std::wstring en = T(static_cast<S>(i));
            SetLanguage(Lang::Fr);
            const std::wstring fr = T(static_cast<S>(i));
            if (en.empty() || fr.empty()) ++emptyCount;
            if (specs(en.c_str()) != specs(fr.c_str())) {
                ++mismatch;
                wprintf(L"    specifiers differ in entry %d: %s\n", i, en.c_str());
            }
        }
        CHECK(emptyCount == 0, L"every entry has an English and a French text");
        CHECK(mismatch == 0, L"same printf specifiers in both languages");
        SetLanguage(Lang::Fr);
        CHECK(FormatSize(3482) == L"3,4 Ko" && Fmt(S::OpsRunningManyFmt, 2) == L"2 opérations en cours", L"French formatting");
        SetLanguage(Lang::En);
        CHECK(FormatSize(3482) == L"3.4 KB" && FormatSize(12) == L"12 bytes", L"English formatting");
    }

    wprintf(L"[File name validation]\n");
    {
        CHECK(IsValidFileName(L"report.txt") && IsValidFileName(L"CONSOLE.log") && IsValidFileName(L"com10") &&
                  IsValidFileName(L"nullable"),
              L"ordinary names accepted (including ones starting like a device name)");
        CHECK(!IsValidFileName(L"a\\b") && !IsValidFileName(L"..") && !IsValidFileName(L"x.") && !IsValidFileName(L"x "),
              L"separators, dot names and trailing dot/space refused");
        CHECK(!IsValidFileName(L"CON") && !IsValidFileName(L"nul.txt") && !IsValidFileName(L"Com1") &&
                  !IsValidFileName(L"LPT9.tar.gz") && !IsValidFileName(L"aux .txt") && !IsValidFileName(L"COM\u00B9"),
              L"reserved device names refused, with or without an extension");
    }

    wprintf(L"[NameMatcher]\n");
    {
        NameMatcher w(L"*.jpg;*.png", false);
        CHECK(w.Match(L"a.JPG") && w.Match(L"b.png") && !w.Match(L"c.gif"), L"wildcards + ';' list (case-insensitive)");
        NameMatcher c(L"report", false);
        CHECK(c.Match(L"My REPORT final.docx") && !c.Match(L"x.txt"), L"implicit substring");
        NameMatcher r(L"^IMG_\\d{4}\\.jpe?g$", true);
        CHECK(r.Valid() && r.Match(L"img_0001.jpeg") && !r.Match(L"IMG_01.jpg"), L"anchored regex, case-insensitive");
        NameMatcher n(L"^(?!.*\\.tmp$)", true);
        CHECK(n.Match(L"a.txt") && !n.Match(L"b.tmp"), L"negative lookahead regex");
        NameMatcher bad(L"(abc", true);
        CHECK(!bad.Valid() && !bad.Match(L"abc"), L"invalid regex reported, matches nothing");
        NameMatcher e(L"", true);
        CHECK(e.Empty() && e.Match(L"x"), L"empty query = everything");
        NameMatcher f(L"file:report", false);
        CHECK(f.Match(L"report.pdf", false) && !f.Match(L"reports", true), L"file: = files only");
        NameMatcher d(L"DIR: photo*", false);
        CHECK(d.Match(L"Photos 2026", true) && !d.Match(L"photo.jpg", false), L"dir: = folders only (case, space)");
        NameMatcher dAll(L"dossier:", false);
        CHECK(!dAll.Empty() && dAll.Match(L"x", true) && !dAll.Match(L"y.txt", false), L"French alias dossier: alone = all folders");
        NameMatcher fr(L"fichier:\\.(mp4|mkv)$", true);
        CHECK(fr.Valid() && fr.Match(L"film.MKV", false) && !fr.Match(L"film.mkv", true), L"French alias fichier: + regex");
        NameMatcher fl(L"file:*.jpg;*.png", false);
        CHECK(fl.Match(L"a.png", false) && !fl.Match(L"a.png", true) && !fl.Match(L"a.gif", false), L"file: + ';' list");

        const std::uint64_t MB = 1024ull * 1024;
        NameMatcher x1(L"ext:pdf", false);
        CHECK(!x1.Empty() && x1.Match(L"Rapport.PDF", false) && !x1.Match(L"a.pdf.txt", false) && !x1.Match(L"pdf", false) &&
                  !x1.Match(L"folder.pdf", true), L"ext: (case, last extension, files only)");
        NameMatcher x2(L"ext:.jpg,*.png;heic", false);
        CHECK(x2.Match(L"a.jpg", false) && x2.Match(L"b.PNG", false) && x2.Match(L"c.heic", false) && !x2.Match(L"d.gif", false),
              L"ext: list with , ; . and *.");
        NameMatcher x3(L"my report ext:docx", false);
        CHECK(x3.Match(L"My Report 2026.docx", false) && !x3.Match(L"my report.pdf", false) && !x3.Match(L"other.docx", false),
              L"ext: combined with a name containing spaces");
        NameMatcher s1(L"size:>100MB", false);
        CHECK(s1.Match(L"a", false, 100 * MB + 1) && !s1.Match(L"a", false, 100 * MB) && !s1.Match(L"d", true, 500 * MB),
              L"size:> (strict, files only)");
        NameMatcher s2(L"size:<=1kb", false);
        CHECK(s2.Match(L"a", false, 1024) && !s2.Match(L"a", false, 1025) && s2.Match(L"a", false, 0), L"size:<= (lowercase unit)");
        NameMatcher s3(L"size:1,5Go-2GB", false);
        CHECK(s3.Match(L"a", false, 1536 * MB) && s3.Match(L"a", false, 2048 * MB) && !s3.Match(L"a", false, 1535 * MB),
              L"size: range, decimal comma, mixed French/English units");
        NameMatcher s4(L"size:5MB", false);
        CHECK(s4.Match(L"a", false, 5 * MB) && s4.Match(L"a", false, 6 * MB - 1) && !s4.Match(L"a", false, 6 * MB) &&
                  !s4.Match(L"a", false, 5 * MB - 1), L"size: bare value = from 5 MB up to 6 MB");
        NameMatcher s5(L"size:empty", false);
        CHECK(s5.Match(L"a", false, 0) && !s5.Match(L"a", false, 1), L"size:empty");
        NameMatcher s5fr(L"taille:vide", false);
        CHECK(s5fr.Match(L"a", false, 0) && !s5fr.Match(L"a", false, 1), L"French alias taille:vide");
        NameMatcher s6(L"size:>1MB report ext:pdf", false);
        CHECK(s6.Match(L"report final.pdf", false, 2 * MB) && !s6.Match(L"report final.pdf", false, MB) &&
                  !s6.Match(L"note.pdf", false, 2 * MB), L"options combined anywhere");
        NameMatcher s7(L"^IMG ext:jpg taille:>=1Mo", true);  // French alias and units
        CHECK(s7.Valid() && s7.Match(L"IMG_1.jpg", false, MB) && !s7.Match(L"x_IMG.jpg", false, MB), L"options + regex");
        NameMatcher bad1(L"size:>lots", false);
        CHECK(!bad1.Valid() && !bad1.Match(L"a", false, 1), L"invalid size reported");
        NameMatcher bad2(L"ext:", false);
        CHECK(!bad2.Valid() && !bad2.Match(L"a.txt", false), L"empty ext: reported");
        NameMatcher bad3(L"size:1,2,3MB", false);
        CHECK(!bad3.Valid(), L"size: malformed number reported");
    }

    wprintf(L"[ComputeDirSize]\n");
    {
        std::atomic<bool> cancel{false};
        std::uint64_t bytes = 0, files = 0;
        bool inc = false;
        ComputeDirSize(src, cancel, &bytes, &files, &inc);
        CHECK(bytes == 64ull * 1024 * 1024 + 1234 + 300000 + 77777 && files == 4 && !inc, L"exact size and count");
        cancel = true;
        ComputeDirSize(src, cancel, &bytes, &files, &inc);
        CHECK(bytes == 0, L"immediate cancellation");
    }

    wprintf(L"[QueryDrives]\n");
    for (auto& d : QueryDrives())
        wprintf(L"  %s  %-30s type=%u ready=%d free=%s\n", d.root.c_str(), d.label.c_str(), d.type, d.ready,
                d.hasSpace ? FormatSize(d.freeBytes).c_str() : L"-");

    wprintf(L"[Copy]\n");
    auto r = RunOp({FileOpKind::Copy, Children(src), dst});
    CHECK(r && SUCCEEDED(r->hr) && !r->aborted, L"copy completed");
    CHECK(TreeHashes(dst) == original, L"copied content identical (SHA-256)");
    CHECK(TreeHashes(src) == original, L"source intact");
    CHECK(r && r->undo.type == UndoType::RecycleCreated && r->undo.items.size() == 3, L"undo: 3 top-level items");

    wprintf(L"[Copy into the same folder]\n");
    auto rs = RunOp({FileOpKind::Copy, {JoinPath(dst, L"small.txt")}, dst});
    CHECK(rs && SUCCEEDED(rs->hr) && rs->undo.items.size() == 1 && !EqualsPath(rs->undo.items[0].src, JoinPath(dst, L"small.txt")),
          L"automatic rename, the original is not the undo target");
    if (rs && !rs->undo.items.empty()) {
        CHECK(Sha256(rs->undo.items[0].src) == original.at(L"small.txt"), L"renamed copy identical");
        FileOpRequest u{FileOpKind::Recycle, {rs->undo.items[0].src}};
        u.isUndo = true;
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Sha256(JoinPath(dst, L"small.txt")) == original.at(L"small.txt"),
              L"undo: only the copy is gone, the original stays");
    }

    wprintf(L"[Undo copy]\n");
    {
        FileOpRequest u;
        u.kind = FileOpKind::Recycle;
        u.isUndo = true;
        for (auto& it : r->undo.items) u.sources.push_back(it.src);
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Children(dst).empty(), L"copies sent to the Recycle Bin");
        CHECK(TreeHashes(src) == original, L"source still intact");
    }

    wprintf(L"[Move]\n");
    auto m = RunOp({FileOpKind::Move, Children(src), dst2});
    CHECK(m && SUCCEEDED(m->hr) && Children(src).empty(), L"source emptied");
    CHECK(TreeHashes(dst2) == original, L"moved content identical");
    CHECK(m && m->undo.type == UndoType::MoveBack && m->undo.items.size() == 3 && m->removed.size() == 3,
          L"undo record and removed items recorded");

    wprintf(L"[Undo move]\n");
    {
        FileOpRequest u;
        u.kind = FileOpKind::MoveBack;
        u.isUndo = true;
        u.items = m->undo.items;
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Children(dst2).empty(), L"destination emptied");
        CHECK(TreeHashes(src) == original, L"everything is back, content identical");
    }

    wprintf(L"[Undo rename]\n");
    {
        RenameItem(nullptr, JoinPath(src, L"small.txt"), L"renamed.txt");
        FileOpRequest u;
        u.kind = FileOpKind::MoveBack;
        u.isUndo = true;
        u.items.push_back(FileOpItem{JoinPath(src, L"renamed.txt"), src, L"small.txt", {}});
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && TreeHashes(src) == original, L"original name restored");
    }

    wprintf(L"[Recycle Bin, then restore]\n");
    {
        auto d = RunOp({FileOpKind::Recycle, {JoinPath(src, L"sub")}});
        CHECK(d && SUCCEEDED(d->hr) && GetFileAttributesW(JoinPath(src, L"sub").c_str()) == INVALID_FILE_ATTRIBUTES,
              L"folder sent to the Recycle Bin");
        CHECK(d && d->undo.type == UndoType::Restore && d->undo.items.size() == 1 && !d->undo.items[0].pidl.empty(),
              L"Recycle Bin item recorded");
        if (d && !d->undo.items.empty()) {
            FileOpRequest u;
            u.kind = FileOpKind::Restore;
            u.isUndo = true;
            u.items = d->undo.items;
            auto ur = RunOp(u);
            CHECK(ur && SUCCEEDED(ur->hr) && TreeHashes(src) == original, L"folder restored, content identical");
        }
    }

    wprintf(L"[Guards]\n");
    CHECK(FilterSources(FileOpKind::Move, {JoinPath(src, L"small.txt")}, src).empty(), L"moving into its own folder = nothing");
    CHECK(FilterSources(FileOpKind::Copy, {src}, JoinPath(src, L"sub")).empty(), L"copying a folder into itself = refused");

    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}


