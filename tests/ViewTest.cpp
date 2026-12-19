// Test bench: views remembered per folder, address bar, Photos view, pictures, menu messages.
// Usage: ViewTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
#include "Breadcrumb.h"
#include "FolderViews.h"
#include "MediaInfo.h"
#include "MenuHost.h"
#include "PhotoLayout.h"
#include "PictureLoader.h"
#include "TestUtil.h"

#include <clocale>
#include <random>

namespace {

void Check(const std::wstring& what, bool ok) {
    CHECK(ok, what.c_str());
}

void TestFolderViews() {
    FolderLook look;
    look.view = ViewMode::Photos;
    look.iconSize = 256;
    look.photoSize = 280;
    look.sortCol = 3;
    look.sortAsc = false;
    look.duration = ColumnShow::Never;
    look.attributes = true;
    const auto read = ReadFolderLook(FolderLookText(L"C:\\été|;1", look));
    Check(L"written and read back", read && read->first == L"C:\\été|;1" && read->second == look);
    for (const wchar_t* bad : {L"", L"|", L"4;192;220;0;1;0;0;0;0|", L"4;192;220;0;1;0;0;0|C:\\", L"9;192;220;0;1;0;0;0;0|C:\\",
                               L"1;192;220;0;1;0;0;0;0|C:\\", L"4;193;220;0;1;0;0;0;0|C:\\", L"4;192;1000000;0;1;0;0;0;0|C:\\",
                               L"4;192;220;99;1;0;0;0;0|C:\\", L"4;192;220;-1;1;0;0;0;0|C:\\", L"4;192;220;0;2;0;0;0;0|C:\\",
                               L"4;192;220;0;1;3;0;0;0|C:\\", L"4;192;220;0;1;0;0;0;0;7|C:\\", L"x|C:\\"}) {
        Check(std::wstring(L"refused: ") + bad, !ReadFolderLook(bad));
    }
    FolderViews views;
    for (int i = 0; i < 700; ++i) {
        look.sortCol = i % 3;
        views.Set(L"C:\\f" + std::to_wstring(i), look);
    }
    Check(L"limit: the oldest are forgotten",
          views.Count() == FolderViews::kMax && !views.Find(L"C:\\f199") && views.Find(L"C:\\f200") && views.Find(L"C:\\f699"));
    look.view = ViewMode::List;
    views.Set(L"c:\\F300\\", look);
    Check(L"same folder, other case and trailing backslash",
          views.Count() == FolderViews::kMax && views.Find(L"C:\\f300")->view == ViewMode::List);
    views.Set(L"C:\\new", look);
    Check(L"a change makes a folder recent", views.Find(L"C:\\f300") && !views.Find(L"C:\\f200"));
    FolderViews other;
    auto lines = views.Lines();
    lines.insert(lines.begin(), L"damaged");
    other.Load(lines);
    Check(L"saved and loaded", other.Count() == views.Count() && other.Lines() == views.Lines());
    other.Clear();
    Check(L"cleared", other.Count() == 0 && !other.Find(L"C:\\new"));
}

std::wstring Split(const std::wstring& path) {
    std::wstring all;
    for (const auto& p : SplitAddress(path)) {
        all += p.name + L"=" + p.path + L" ";
    }
    return all;
}

void TestAddress() {
    Check(L"drive", Split(L"C:\\") == L"C:=C:\\ ");
    Check(L"folders", Split(L"C:\\a b\\c") == L"C:=C:\\ a b=C:\\a b c=C:\\a b\\c ");
    Check(L"trailing backslash", SplitAddress(L"C:\\a\\").size() == 2);
    Check(L"network root", Split(L"\\\\srv\\share") == L"\\\\srv\\share=\\\\srv\\share ");
    Check(L"network folder", Split(L"\\\\srv\\share\\x") == L"\\\\srv\\share=\\\\srv\\share x=\\\\srv\\share\\x ");
    Check(L"inside an archive", SplitAddress(L"C:\\a.zip\\sub").back().name == L"sub");
    Check(L"empty", SplitAddress(L"").empty());
    for (const wchar_t* odd : {L"\\", L"\\\\", L"\\\\srv", L"x", L"/", L"C:", L"\\\\?\\C:\\a", L"\\\\\\\\"}) {
        Check(std::wstring(L"unusual path: ") + odd, SplitAddress(odd).size() < 10);
    }
}

// No overlap, everything inside the width, the order kept, hit testing and rows coherent.
bool Coherent(const PhotoLayout& l, int width, int gap) {
    RECT before{};
    for (int i = 0; i < l.Count(); ++i) {
        const RECT c = l.Cell(i);
        if (c.right <= c.left || c.bottom <= c.top || c.left < gap || (width >= 100 && c.right > width - gap) || c.bottom > l.Height()) {
            return false;
        }
        if (i > 0 && !(c.top == before.top ? c.left >= before.right : c.top >= before.bottom && c.left == gap)) {
            return false;
        }
        if (l.Hit((c.left + c.right) / 2, (c.top + c.bottom) / 2) != i) {
            return false;
        }
        before = c;
    }
    return true;
}

void TestPhotos() {
    PhotoLayout l;
    l.Build({}, 800, 200, 4);
    Check(L"empty", l.Count() == 0 && l.Height() == 0 && l.Hit(10, 10) == -1 && l.Visible(0, 500) == std::pair(0, 0) &&
                        IsRectEmpty(std::make_unique<RECT>(l.Cell(0)).get()) && l.Above(0) == 0 && l.AtDistance(-1, 10) == -1);
    l.Build({1.5f}, 800, 200, 4);
    const RECT one = l.Cell(0);
    Check(L"one picture keeps its shape", one.right - one.left == 300 && one.bottom - one.top == 200);
    l.Build(std::vector<float>(10, 1.5f), 1000, 200, 4);
    Check(L"rows fill the width", l.Cell(2).right == 996 && Coherent(l, 1000, 4));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<float> extreme{0, -1, nan, 1e30f, 1e-30f, 100, 0.001f, 1, 50, 50, 0.01f, 0.01f, 2};
    for (int width : {-5, 0, 1, 8, 9, 30, 100, 317, 1000, 20000}) {
        for (int row : {0, 1, 20, 220, 5000}) {
            l.Build(extreme, width, row, 4);
            if (!Coherent(l, width, 4)) {
                Check(L"extreme shapes, width " + std::to_wstring(width) + L", row " + std::to_wstring(row), false);
            }
        }
    }
    std::mt19937 rnd(7);
    std::uniform_real_distribution<float> shape(0.4f, 2.5f);
    std::vector<float> many(100000);
    for (float& r : many) {
        r = shape(rnd);
    }
    const ULONGLONG t0 = GetTickCount64();
    l.Build(many, 1280, 220, 4);
    const ULONGLONG ms = GetTickCount64() - t0;
    wprintf(L"    100,000 items placed in %llu ms\n", ms);
    Check(L"100,000 items", Coherent(l, 1280, 4) && ms < 500);
    bool rows = true;
    bool shapes = true;
    for (int i = 0; i + 50 < l.Count(); ++i) {
        const RECT c = l.Cell(i);
        const double h = c.bottom - c.top;
        rows = rows && h >= 220 * 0.5 && h <= 220 * 1.4;
        shapes = shapes && std::abs((c.right - c.left) / h - many[static_cast<size_t>(i)]) < 0.05;
    }
    Check(L"row heights stay near the one asked", rows);
    Check(L"shapes kept: nothing is cropped", shapes);
    const auto [first, last] = l.Visible(50000, 51000);
    Check(L"visible part", l.Cell(first).bottom > 50000 && l.Cell(first - 1).bottom <= 50000 && l.Cell(last - 1).top < 51000 &&
                                l.Cell(last).top >= 51000);
    bool moves = true;
    for (int i = 500; i < 600; ++i) {
        moves = moves && l.Cell(l.Below(i)).top > l.Cell(i).top && l.Cell(l.Above(i)).top < l.Cell(i).top &&
                l.Cell(l.AtDistance(i, 900)).top > l.Cell(i).top && l.Cell(l.AtDistance(i, -900)).top < l.Cell(i).top;
    }
    Check(L"arrows and pages", moves && l.Above(0) == 0 && l.Below(l.Count() - 1) == l.Count() - 1);
    const RECT c = l.Cell(1000);
    Check(L"selection rectangle", l.Inside(RECT{c.left + 2, c.top + 2, c.left + 4, c.top + 4}) == std::vector<int>{1000} &&
                                      l.Inside(RECT{0, 0, 1280, l.Height()}).size() == many.size());
}

template <class T, class Decode>
void Damage(const wchar_t* what, const std::vector<BYTE>& good, Decode decode) {
    size_t accepted = 0;
    for (size_t n = 0; n < good.size(); ++n) {
        T out;
        accepted += decode(std::vector<BYTE>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)), &out);
    }
    Check(std::wstring(what) + L": every truncated message is refused", accepted == 0);
    auto longer = good;
    longer.push_back(0);
    T out;
    Check(std::wstring(what) + L": a longer message is refused", !decode(longer, &out));
    // Any value anywhere: refused or read, never a crash or a huge allocation.
    std::mt19937 rnd(3);
    for (int i = 0; i < 20000; ++i) {
        auto bytes = good;
        for (int k = 0; k < 3; ++k) {
            bytes[rnd() % bytes.size()] = static_cast<BYTE>(rnd() % 4 ? 0xFF : rnd());
        }
        T ignored;
        decode(bytes, &ignored);
    }
    Check(std::wstring(what) + L": damaged messages survive", true);
}

void TestMenuMessages() {
    MenuRequest q;
    q.pt = POINT{-5, 7};
    q.extended = true;
    q.app = 0x123456789ABCull;
    q.folder = L"C:\\dossier été";
    q.paths = {L"C:\\a", L"C:\\b c", L""};
    q.extras = {{0x8001, L"One"}, {0, L""}, {0, L"Sub", {{0x8002, L"Inside"}}}, {0, L"Title", {}, true}};
    MenuRequest back;
    Check(L"request", DecodeMenuRequest(EncodeMenuRequest(q), &back) && back.pt.x == -5 && back.pt.y == 7 && back.extended &&
                          !back.background && back.app == q.app && back.folder == q.folder && back.paths == q.paths &&
                          back.extras.size() == 4 && back.extras[2].children[0].text == L"Inside" && back.extras[3].heading);
    ContextMenuResult r;
    r.verb = L"rename";
    r.shift = true;
    r.extraCommand = 0x8105;
    ContextMenuResult rb;
    Check(L"result", DecodeMenuResult(EncodeMenuResult(r), &rb) && rb.verb == L"rename" && rb.shift && !rb.invoked &&
                         rb.extraCommand == 0x8105);
    Damage<MenuRequest>(L"request", EncodeMenuRequest(q), DecodeMenuRequest);
    Damage<ContextMenuResult>(L"result", EncodeMenuResult(r), DecodeMenuResult);
}

// A 24-bit BMP, w x h, all in one color.
void TestPictures(const std::wstring& base) {
    const int w = 300, h = 200;
    const DWORD stride = (w * 3 + 3) / 4 * 4;
    BITMAPFILEHEADER fh{0x4D42, 54 + stride * h, 0, 0, 54};
    BITMAPINFOHEADER ih{sizeof(ih), w, h, 1, 24, BI_RGB, stride * h, 0, 0, 0, 0};
    std::string data(reinterpret_cast<char*>(&fh), sizeof(fh));
    data.append(reinterpret_cast<char*>(&ih), sizeof(ih));
    data.append(stride * h, '\x40');
    const std::wstring file = JoinPath(base, L"picture.bmp");
    WriteBytes(file, data);
    for (const auto& [side, ew, eh] : {std::tuple{2048u, 300, 200}, std::tuple{150u, 150, 100}}) {
        bool opaque = false;
        HBITMAP b = LoadPicture(file, side, &opaque);
        BITMAP bm{};
        GetObjectW(b, sizeof(bm), &bm);
        Check(L"picture reduced to " + std::to_wstring(side), b && opaque && bm.bmWidth == ew && bm.bmHeight == eh);
        DeleteObject(b);
    }
    WriteBytes(JoinPath(base, L"bad.png"), "not a picture");
    bool opaque = false;
    Check(L"damaged and missing pictures",
          !LoadPicture(JoinPath(base, L"bad.png"), 100, &opaque) && !LoadPicture(JoinPath(base, L"gone.jpg"), 100, &opaque));
    Check(L"picture files", IsPictureFile(L"C:\\A.JPG") && IsPictureFile(L"x.heic") && !IsPictureFile(L"jpg") && !IsPictureFile(L"a.txt"));

    // A smallest JPEG made by Windows with an EXIF orientation is not simple to write by hand: System.Drawing
    // does it in run-tests.ps1 (turned.jpg: 60 x 40 pixels, camera held upright).
    wchar_t turned[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"NE_TEST_TURNED", turned, MAX_PATH)) {
        HBITMAP b = LoadPicture(turned, 2048, &opaque);
        BITMAP bm{};
        GetObjectW(b, sizeof(bm), &bm);
        Check(L"EXIF orientation: the picture is turned", b && bm.bmWidth == 40 && bm.bmHeight == 60);
        DeleteObject(b);
        const MediaInfo info = ReadMediaInfo(turned);
        Check(L"EXIF orientation: dimensions once turned", info.width == 40 && info.height == 60);
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2 || FAILED(OleInitialize(nullptr))) {
        return 2;
    }
    TestFolderViews();
    TestAddress();
    TestPhotos();
    TestMenuMessages();
    TestPictures(argv[1]);
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
