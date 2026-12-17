// Banc d'essai : exécute FileOpManager / NameMatcher / ComputeDirSize sur de vrais fichiers.
// Usage : FileOpsTest.exe <dossier de travail vide> [dossier sur un autre volume]
// Construit et lancé par tests/run-tests.ps1 (compilé avec FILEOPS_TEST : pas de confirmation de corbeille).
#include "FileOps.h"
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

// Hachages de tous les fichiers sous root, par chemin relatif.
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
    setlocale(LC_ALL, ".UTF8");  // accents lisibles dans la console
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage : FileOpsTest.exe <dossier de travail vide> [dossier sur un autre volume]\n");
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

    wprintf(L"[NameMatcher]\n");
    {
        NameMatcher w(L"*.jpg;*.png", false);
        CHECK(w.Match(L"a.JPG") && w.Match(L"b.png") && !w.Match(L"c.gif"), L"jokers + liste ';' (insensible casse)");
        NameMatcher c(L"rapport", false);
        CHECK(c.Match(L"Mon RAPPORT final.docx") && !c.Match(L"x.txt"), L"sous-chaîne implicite");
        NameMatcher r(L"^IMG_\\d{4}\\.jpe?g$", true);
        CHECK(r.Valid() && r.Match(L"img_0001.jpeg") && !r.Match(L"IMG_01.jpg"), L"regex ancrée, insensible à la casse");
        NameMatcher n(L"^(?!.*\\.tmp$)", true);
        CHECK(n.Match(L"a.txt") && !n.Match(L"b.tmp"), L"regex lookahead négatif");
        NameMatcher bad(L"(abc", true);
        CHECK(!bad.Valid() && !bad.Match(L"abc"), L"regex invalide signalée, ne correspond à rien");
        NameMatcher e(L"", true);
        CHECK(e.Empty() && e.Match(L"x"), L"requête vide = tout");
        NameMatcher f(L"file:rapport", false);
        CHECK(f.Match(L"rapport.pdf", false) && !f.Match(L"rapports", true), L"file: = fichiers seulement");
        NameMatcher d(L"DIR: photo*", false);
        CHECK(d.Match(L"Photos 2026", true) && !d.Match(L"photo.jpg", false), L"dir: = dossiers seulement (casse, espace)");
        NameMatcher dAll(L"dossier:", false);
        CHECK(!dAll.Empty() && dAll.Match(L"x", true) && !dAll.Match(L"y.txt", false), L"dossier: seul = tous les dossiers");
        NameMatcher fr(L"fichier:\\.(mp4|mkv)$", true);
        CHECK(fr.Valid() && fr.Match(L"film.MKV", false) && !fr.Match(L"film.mkv", true), L"fichier: + regex");
        NameMatcher fl(L"file:*.jpg;*.png", false);
        CHECK(fl.Match(L"a.png", false) && !fl.Match(L"a.png", true) && !fl.Match(L"a.gif", false), L"file: + liste ';'");

        const std::uint64_t MB = 1024ull * 1024;
        NameMatcher x1(L"ext:pdf", false);
        CHECK(!x1.Empty() && x1.Match(L"Rapport.PDF", false) && !x1.Match(L"a.pdf.txt", false) && !x1.Match(L"pdf", false) &&
                  !x1.Match(L"dossier.pdf", true), L"ext: (casse, extension finale, fichiers seulement)");
        NameMatcher x2(L"ext:.jpg,*.png;heic", false);
        CHECK(x2.Match(L"a.jpg", false) && x2.Match(L"b.PNG", false) && x2.Match(L"c.heic", false) && !x2.Match(L"d.gif", false),
              L"ext: liste avec , ; . et *.");
        NameMatcher x3(L"mon rapport ext:docx", false);
        CHECK(x3.Match(L"Mon Rapport 2026.docx", false) && !x3.Match(L"mon rapport.pdf", false) && !x3.Match(L"autre.docx", false),
              L"ext: combiné avec un nom contenant des espaces");
        NameMatcher s1(L"taille:>100Mo", false);
        CHECK(s1.Match(L"a", false, 100 * MB + 1) && !s1.Match(L"a", false, 100 * MB) && !s1.Match(L"d", true, 500 * MB),
              L"taille:> (strict, fichiers seulement)");
        NameMatcher s2(L"taille:<=1ko", false);
        CHECK(s2.Match(L"a", false, 1024) && !s2.Match(L"a", false, 1025) && s2.Match(L"a", false, 0), L"taille:<= (unité en minuscules)");
        NameMatcher s3(L"size:1,5Go-2GB", false);
        CHECK(s3.Match(L"a", false, 1536 * MB) && s3.Match(L"a", false, 2048 * MB) && !s3.Match(L"a", false, 1535 * MB),
              L"taille: intervalle, virgule décimale, alias size:");
        NameMatcher s4(L"taille:5Mo", false);
        CHECK(s4.Match(L"a", false, 5 * MB) && s4.Match(L"a", false, 6 * MB - 1) && !s4.Match(L"a", false, 6 * MB) &&
                  !s4.Match(L"a", false, 5 * MB - 1), L"taille: valeur seule = de 5 Mo à moins de 6 Mo");
        NameMatcher s5(L"taille:vide", false);
        CHECK(s5.Match(L"a", false, 0) && !s5.Match(L"a", false, 1), L"taille:vide");
        NameMatcher s6(L"taille:>1Mo rapport ext:pdf", false);
        CHECK(s6.Match(L"rapport final.pdf", false, 2 * MB) && !s6.Match(L"rapport final.pdf", false, MB) &&
                  !s6.Match(L"note.pdf", false, 2 * MB), L"options combinées n'importe où");
        NameMatcher s7(L"^IMG ext:jpg taille:>=1Mo", true);
        CHECK(s7.Valid() && s7.Match(L"IMG_1.jpg", false, MB) && !s7.Match(L"x_IMG.jpg", false, MB), L"options + regex");
        NameMatcher bad1(L"taille:>beaucoup", false);
        CHECK(!bad1.Valid() && !bad1.Match(L"a", false, 1), L"taille invalide signalée");
        NameMatcher bad2(L"ext:", false);
        CHECK(!bad2.Valid() && !bad2.Match(L"a.txt", false), L"ext: vide signalé");
        NameMatcher bad3(L"taille:1,2,3Mo", false);
        CHECK(!bad3.Valid(), L"taille: nombre mal formé signalé");
    }

    wprintf(L"[ComputeDirSize]\n");
    {
        std::atomic<bool> cancel{false};
        std::uint64_t bytes = 0, files = 0;
        bool inc = false;
        ComputeDirSize(src, cancel, &bytes, &files, &inc);
        CHECK(bytes == 64ull * 1024 * 1024 + 1234 + 300000 + 77777 && files == 4 && !inc, L"taille et nombre exacts");
        cancel = true;
        ComputeDirSize(src, cancel, &bytes, &files, &inc);
        CHECK(bytes == 0, L"annulation immédiate");
    }

    wprintf(L"[QueryDrives]\n");
    for (auto& d : QueryDrives())
        wprintf(L"  %s  %-30s type=%u ready=%d free=%s\n", d.root.c_str(), d.label.c_str(), d.type, d.ready,
                d.hasSpace ? FormatSize(d.freeBytes).c_str() : L"-");

    wprintf(L"[Copie]\n");
    auto r = RunOp({FileOpKind::Copy, Children(src), dst});
    CHECK(r && SUCCEEDED(r->hr) && !r->aborted, L"copie terminée");
    CHECK(TreeHashes(dst) == original, L"contenu copié identique (SHA-256)");
    CHECK(TreeHashes(src) == original, L"source intacte");
    CHECK(r && r->undo.type == UndoType::RecycleCreated && r->undo.items.size() == 3, L"annulation : 3 éléments de 1er niveau");

    wprintf(L"[Copie dans le même dossier]\n");
    auto rs = RunOp({FileOpKind::Copy, {JoinPath(dst, L"small.txt")}, dst});
    CHECK(rs && SUCCEEDED(rs->hr) && rs->undo.items.size() == 1 && !EqualsPath(rs->undo.items[0].src, JoinPath(dst, L"small.txt")),
          L"renommage automatique, l'original n'est pas la cible de l'annulation");
    if (rs && !rs->undo.items.empty()) {
        CHECK(Sha256(rs->undo.items[0].src) == original.at(L"small.txt"), L"copie renommée identique");
        FileOpRequest u{FileOpKind::Recycle, {rs->undo.items[0].src}};
        u.isUndo = true;
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Sha256(JoinPath(dst, L"small.txt")) == original.at(L"small.txt"),
              L"annulation : seule la copie est partie, l'original reste");
    }

    wprintf(L"[Annulation de la copie]\n");
    {
        FileOpRequest u;
        u.kind = FileOpKind::Recycle;
        u.isUndo = true;
        for (auto& it : r->undo.items) u.sources.push_back(it.src);
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Children(dst).empty(), L"copies placées à la corbeille");
        CHECK(TreeHashes(src) == original, L"source toujours intacte");
    }

    wprintf(L"[Déplacement]\n");
    auto m = RunOp({FileOpKind::Move, Children(src), dst2});
    CHECK(m && SUCCEEDED(m->hr) && Children(src).empty(), L"source vidée");
    CHECK(TreeHashes(dst2) == original, L"contenu déplacé identique");
    CHECK(m && m->undo.type == UndoType::MoveBack && m->undo.items.size() == 3 && m->removed.size() == 3,
          L"annulation et éléments retirés enregistrés");

    wprintf(L"[Annulation du déplacement]\n");
    {
        FileOpRequest u;
        u.kind = FileOpKind::MoveBack;
        u.isUndo = true;
        u.items = m->undo.items;
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && Children(dst2).empty(), L"destination vidée");
        CHECK(TreeHashes(src) == original, L"tout est revenu, contenu identique");
    }

    wprintf(L"[Annulation d'un renommage]\n");
    {
        RenameItem(nullptr, JoinPath(src, L"small.txt"), L"renamed.txt");
        FileOpRequest u;
        u.kind = FileOpKind::MoveBack;
        u.isUndo = true;
        u.items.push_back(FileOpItem{JoinPath(src, L"renamed.txt"), src, L"small.txt", {}});
        auto ur = RunOp(u);
        CHECK(ur && SUCCEEDED(ur->hr) && TreeHashes(src) == original, L"nom d'origine restauré");
    }

    wprintf(L"[Corbeille puis restauration]\n");
    {
        auto d = RunOp({FileOpKind::Recycle, {JoinPath(src, L"sub")}});
        CHECK(d && SUCCEEDED(d->hr) && GetFileAttributesW(JoinPath(src, L"sub").c_str()) == INVALID_FILE_ATTRIBUTES,
              L"dossier mis à la corbeille");
        CHECK(d && d->undo.type == UndoType::Restore && d->undo.items.size() == 1 && !d->undo.items[0].pidl.empty(),
              L"élément de la corbeille mémorisé");
        if (d && !d->undo.items.empty()) {
            FileOpRequest u;
            u.kind = FileOpKind::Restore;
            u.isUndo = true;
            u.items = d->undo.items;
            auto ur = RunOp(u);
            CHECK(ur && SUCCEEDED(ur->hr) && TreeHashes(src) == original, L"dossier restauré, contenu identique");
        }
    }

    wprintf(L"[Garde-fous]\n");
    CHECK(FilterSources(FileOpKind::Move, {JoinPath(src, L"small.txt")}, src).empty(), L"déplacer vers son dossier = rien");
    CHECK(FilterSources(FileOpKind::Copy, {src}, JoinPath(src, L"sub")).empty(), L"copier un dossier dans lui-même = refusé");

    wprintf(L"\n%s (%d échec(s))\n", g_fail ? L"ÉCHEC" : L"SUCCÈS", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}


