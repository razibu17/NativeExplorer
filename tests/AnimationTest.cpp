// Test bench: animated WebP and GIF files, made by the test itself.
// Usage: AnimationTest.exe <empty work folder> [keep]     (built and run by tests/run-tests.ps1)
//   keep: only creates a few larger animations in the folder, to look at them in the application.
#include "Animation.h"
#include "PictureLoader.h"
#include "TestUtil.h"

#include <clocale>
#include <random>

namespace {

using Pixels = std::vector<std::uint32_t>;  // premultiplied BGRA

constexpr std::uint32_t kRed = 0xFFFF0000;
constexpr std::uint32_t kGreen = 0xFF00FF00;
constexpr std::uint32_t kBlue = 0xFF0000FF;
constexpr std::uint32_t kNone = 0;

void Check(const std::wstring& what, bool ok) {
    CHECK(ok, what.c_str());
}

std::string Little(unsigned value, int bytes) {
    std::string s;
    for (int i = 0; i < bytes; ++i) {
        s += static_cast<char>((value >> (8 * i)) & 0xFF);
    }
    return s;
}

// --- Writing files ---

struct Bits {
    std::string bytes;
    int used = 0;
    void Put(unsigned value, int count) {
        for (int i = 0; i < count; ++i, ++used) {
            if (used % 8 == 0) {
                bytes += '\0';
            }
            bytes.back() = static_cast<char>(bytes.back() | (((value >> i) & 1) << (used % 8)));
        }
    }
};

struct Image {
    int x = 0, y = 0, w = 1, h = 1;
    std::uint32_t color = kRed;
    unsigned ms = 100;
    int disposal = 1;  // as in GIF files
    std::string colors;  // GIF: indexes of the pixels instead of one color (0 none, 1 red, 2 green, 3 blue)
};

std::string Chunk(const char* name, const std::string& data) {
    return std::string(name, 4) + Little(static_cast<unsigned>(data.size()), 4) + data + (data.size() % 2 ? std::string(1, '\0') : "");
}

// A lossless image in one color.
std::string Vp8l(const Image& i) {
    Bits b;
    b.Put(0x2F, 8);
    b.Put(static_cast<unsigned>(i.w - 1), 14);
    b.Put(static_cast<unsigned>(i.h - 1), 14);
    b.Put(1, 1);  // has transparency
    b.Put(0, 3);
    b.Put(0, 3);  // no transformation, no color cache, no groups
    for (int shift : {8, 16, 0, 24}) {  // green, red, blue, alpha: one symbol each
        b.Put(1, 1);
        b.Put(0, 1);
        b.Put(1, 1);
        b.Put((i.color >> shift) & 0xFF, 8);
    }
    b.Put(1, 4);  // distance: one symbol, 0
    return Chunk("VP8L", b.bytes);
}

std::string Webp(int w, int h, int repeats, const std::vector<Image>& images) {
    std::string body = "WEBP" + Chunk("VP8X", Little(0x12, 4) + Little(static_cast<unsigned>(w - 1), 3) + Little(static_cast<unsigned>(h - 1), 3)) +
                       Chunk("ANIM", Little(0, 4) + Little(static_cast<unsigned>(repeats), 2));
    for (const Image& i : images) {
        body += Chunk("ANMF", Little(static_cast<unsigned>(i.x / 2), 3) + Little(static_cast<unsigned>(i.y / 2), 3) +
                                  Little(static_cast<unsigned>(i.w - 1), 3) + Little(static_cast<unsigned>(i.h - 1), 3) +
                                  Little(i.ms, 3) + std::string(1, static_cast<char>(i.disposal == 2 ? 1 : 0)) + Vp8l(i));
    }
    return "RIFF" + Little(static_cast<unsigned>(body.size()), 4) + body;
}

std::string Gif(int w, int h, int repeats, const std::vector<Image>& images) {
    std::string s = "GIF89a" + Little(static_cast<unsigned>(w), 2) + Little(static_cast<unsigned>(h), 2) + "\xF1" + std::string(2, '\0');
    s += std::string("\x00\x00\x00\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF", 12);  // black (transparent), red, green, blue
    if (repeats != 1) {
        s += std::string("\x21\xFF\x0BNETSCAPE2.0\x03\x01", 16) + Little(static_cast<unsigned>(repeats ? repeats - 1 : 0), 2) + '\0';
    }
    for (const Image& i : images) {
        s += std::string("\x21\xF9\x04", 3) + static_cast<char>(i.disposal << 2 | 1) + Little(i.ms / 10, 2) + std::string(2, '\0');
        s += ',' + Little(static_cast<unsigned>(i.x), 2) + Little(static_cast<unsigned>(i.y), 2) + Little(static_cast<unsigned>(i.w), 2) +
             Little(static_cast<unsigned>(i.h), 2) + '\0' + '\x02';
        // The codes keep their first size (3 bits) because the table is cleared every two pixels.
        Bits b;
        for (int p = 0; p < i.w * i.h; ++p) {
            if (p % 2 == 0) {
                b.Put(4, 3);
            }
            b.Put(!i.colors.empty()     ? static_cast<unsigned>(i.colors[static_cast<size_t>(p)] - '0')
                  : i.color == kRed     ? 1
                  : i.color == kGreen   ? 2
                  : i.color == kBlue    ? 3
                                        : 0,
                  3);
        }
        b.Put(5, 3);
        for (size_t at = 0; at < b.bytes.size(); at += 255) {
            const std::string block = b.bytes.substr(at, 255);
            s += static_cast<char>(block.size()) + block;
        }
        s += '\0';
    }
    return s + ';';
}

// --- Reading ---

Pixels Read(HBITMAP bitmap) {
    DIBSECTION ds{};
    GetObjectW(bitmap, sizeof(ds), &ds);
    const auto* px = static_cast<const std::uint32_t*>(ds.dsBm.bmBits);
    return px ? Pixels(px, px + static_cast<size_t>(ds.dsBm.bmWidth) * static_cast<size_t>(ds.dsBm.bmHeight)) : Pixels();
}

std::wstring Save(const std::wstring& base, const wchar_t* name, const std::string& data) {
    const std::wstring path = JoinPath(base, name);
    WriteBytes(path, data);
    return path;
}

struct Seen {
    Pixels pixels;
    unsigned ms = 0;
    bool last = false;
};

std::vector<Seen> Play(const std::wstring& path, size_t most, unsigned side = 1000) {
    std::vector<Seen> all;
    AnimationReader reader;
    AnimationImage image;
    if (reader.Open(path, side)) {
        while (all.size() < most && reader.Next(&image)) {
            all.push_back({Read(image.bitmap), image.ms, image.last});
            DeleteObject(image.bitmap);
            image = {};
        }
    }
    return all;
}

void TestCanvas() {
    const Pixels red(4, kRed);
    GifCanvas c;
    c.Start(3, 1);
    c.Draw(red.data(), -1, 0, 2, 1, GifCanvas::Keep);
    c.Draw(red.data(), 2, 0, 4, 1, GifCanvas::Keep);
    Check(L"images partly outside the canvas", c.Pixels() == Pixels{kRed, kNone, kRed});
    c.Draw(red.data(), 60000, 60000, 2, 2, GifCanvas::Clear);
    c.Draw(red.data(), 1, 0, 1, 1, GifCanvas::Restore);
    Check(L"image entirely outside", c.Pixels() == Pixels{kRed, kRed, kRed});
}

void TestGif(const std::wstring& base) {
    const std::vector<Image> images{{0, 0, 4, 1, kRed, 50, 1}, {1, 0, 2, 1, kGreen, 200, 2}, {0, 0, 1, 1, kBlue, 0, 3},
                                    {3, 0, 1, 1, kBlue, 100, 1}};
    const std::wstring path = Save(base, L"a.gif", Gif(4, 1, 2, images));
    const auto seen = Play(path, 100);
    Check(L"GIF: two repeats of four images", seen.size() == 8 && seen[7].last && !seen[3].last);
    if (seen.size() == 8) {
        Check(L"GIF: durations, 0 counts as 100 ms", seen[0].ms == 50 && seen[1].ms == 200 && seen[2].ms == 100 && seen[3].ms == 100);
        Check(L"GIF: first image", seen[0].pixels == Pixels{kRed, kRed, kRed, kRed});
        Check(L"GIF: drawn over the previous one", seen[1].pixels == Pixels{kRed, kGreen, kGreen, kRed});
        Check(L"GIF: cleared before the next one", seen[2].pixels == Pixels{kBlue, kNone, kNone, kRed});
        Check(L"GIF: restored before the next one", seen[3].pixels == Pixels{kRed, kNone, kNone, kBlue});
        Check(L"GIF: the second repeat is the same", seen[4].pixels == seen[0].pixels && seen[7].pixels == seen[3].pixels);
    }
    const auto holes = Play(Save(base, L"h.gif", Gif(4, 1, 1, {{0, 0, 4, 1, kRed}, {0, 0, 4, 1, kRed, 100, 1, "0203"}})), 100);
    Check(L"GIF: transparent pixels, played once", holes.size() == 2 && holes[1].last && holes[1].pixels == Pixels{kRed, kGreen, kRed, kBlue});
    Check(L"GIF: repeated forever", Play(Save(base, L"f.gif", Gif(4, 1, 0, images)), 50).size() == 50);
    Check(L"GIF: still picture", Play(Save(base, L"s.gif", Gif(4, 1, 0, {images[0]})), 5).empty());
    const auto reduced = Play(Save(base, L"b.gif", Gif(400, 200, 1, {{0, 0, 400, 200, kRed}, {0, 0, 400, 200, kBlue}})), 5, 100);
    Check(L"GIF: reduced", reduced.size() == 2 && reduced[1].pixels == Pixels(100 * 50, kBlue));
    // The size announced is only a number in the file: it must not be believed.
    Check(L"GIF: huge size refused", Play(Save(base, L"x.gif", Gif(65535, 65535, 1, images)), 5).empty());
}

void TestWebp(const std::wstring& base) {
    if (WebpDecoderMissing()) {
        wprintf(L"  skipped: no WebP decoder in this Windows\n");
        return;
    }
    const std::vector<Image> images{{0, 0, 4, 1, kRed, 50, 1}, {2, 0, 2, 1, kGreen, 200, 2}, {0, 0, 1, 1, kBlue, 0, 1}};
    const std::wstring path = Save(base, L"a.webp", Webp(4, 1, 2, images));
    const auto seen = Play(path, 100);
    Check(L"WebP: two repeats of three images", seen.size() == 6 && seen[5].last && !seen[2].last);
    if (seen.size() == 6) {
        Check(L"WebP: durations", seen[0].ms == 50 && seen[1].ms == 200 && seen[2].ms == 100);
        Check(L"WebP: first image", seen[0].pixels == Pixels{kRed, kRed, kRed, kRed});
        Check(L"WebP: drawn over the previous one", seen[1].pixels == Pixels{kRed, kRed, kGreen, kGreen});
        Check(L"WebP: cleared before the next one", seen[2].pixels == Pixels{kBlue, kRed, kNone, kNone});
        Check(L"WebP: the second repeat is the same", seen[3].pixels == seen[0].pixels && seen[5].pixels == seen[2].pixels);
    }
    Check(L"WebP: repeated forever", Play(Save(base, L"f.webp", Webp(4, 1, 0, images)), 50).size() == 50);
    Check(L"WebP: one image", Play(Save(base, L"1.webp", Webp(4, 1, 0, {images[0]})), 5).empty());
    const std::string still = "WEBP" + Vp8l({0, 0, 4, 2, kGreen});
    const std::wstring s = Save(base, L"s.webp", "RIFF" + Little(static_cast<unsigned>(still.size()), 4) + still);
    bool opaque = false;
    HBITMAP b = LoadPicture(s, 100, &opaque);
    Check(L"WebP: still picture", Play(s, 5).empty() && b && opaque && Read(b) == Pixels(8, kGreen));
    DeleteObject(b);
    Check(L"WebP: huge size refused", Play(Save(base, L"x.webp", Webp(16384, 16384, 1, images)), 5).empty());
}

// Any content: played up to some point or refused, never a crash.
void TestDamaged(const std::wstring& base) {
    const std::vector<Image> images{{0, 0, 4, 4, kRed}, {0, 0, 4, 4, kGreen, 30, 2}, {2, 2, 2, 2, kBlue, 30, 3}};
    std::mt19937 rnd(5);
    for (const auto& [name, good] : {std::pair{L"d.gif", Gif(4, 4, 2, images)}, std::pair{L"d.webp", Webp(4, 4, 2, images)}}) {
        size_t played = 0;
        for (size_t n = 0; n < good.size(); n += 3) {
            played += Play(Save(base, name, good.substr(0, n)), 20).size();
        }
        for (int i = 0; i < 300; ++i) {
            std::string bytes = good;
            for (int k = 0; k < 3; ++k) {
                bytes[rnd() % bytes.size()] = static_cast<char>(rnd() % 3 ? 0xFF : rnd());
            }
            played += Play(Save(base, name, bytes), 20).size();
        }
        Check(std::wstring(L"truncated and damaged files survive: ") + name, true);
    }
    Check(L"missing and empty files", Play(JoinPath(base, L"gone.gif"), 5).empty() && Play(Save(base, L"e.gif", ""), 5).empty());
    HANDLE h = CreateFileW(JoinPath(base, L"big.gif").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    const std::string start = Gif(4, 4, 2, images);
    DWORD written = 0;
    WriteFile(h, start.data(), static_cast<DWORD>(start.size()), &written, nullptr);
    LARGE_INTEGER size{};
    size.QuadPart = 101ll << 20;
    SetFilePointerEx(h, size, nullptr, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
    Check(L"file above the limit refused", Play(JoinPath(base, L"big.gif"), 5).empty());
}

// --- Player ---

constexpr UINT kImage = WM_APP + 1;
AnimationPlayer g_player;
int g_drawn = 0;

LRESULT CALLBACK PlayerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == kImage) {
        g_drawn += g_player.OnImage(l);
        return 0;
    }
    if (m == WM_TIMER) {
        g_drawn += g_player.OnTimer();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void Pump(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    for (ULONGLONG now = GetTickCount64(); now < end; now = GetTickCount64()) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
        }
    }
}

void TestPlayer(const std::wstring& base) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = PlayerProc;
    wc.lpszClassName = L"AnimationTest";
    RegisterClassW(&wc);
    // Visible, but outside the screens.
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, -30000, -30000, 10, 10, nullptr,
                             nullptr, nullptr, nullptr);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    const std::wstring once = Save(base, L"p1.gif", Gif(4, 1, 2, {{0, 0, 4, 1, kRed, 50}, {0, 0, 4, 1, kGreen, 50}}));
    const std::wstring forever = Save(base, L"p2.gif", Gif(4, 1, 0, {{0, 0, 4, 1, kRed, 50}, {0, 0, 4, 1, kGreen, 50}}));

    g_player.Play(h, kImage, 1, once, 100);
    Pump(600);
    Check(L"player: stops at the end, on the last image", g_drawn == 4 && Read(g_player.Bitmap()) == Pixels(4, kGreen));

    g_drawn = 0;
    g_player.Play(h, kImage, 1, forever, 100);
    Pump(1500);
    wprintf(L"    %d images of 50 ms in 1500 ms\n", g_drawn);
    Check(L"player: right speed", g_drawn >= 24 && g_drawn <= 32);
    Check(L"player: the file can be renamed and deleted",
          MoveFileW(forever.c_str(), (forever + L"x").c_str()) && DeleteFileW((forever + L"x").c_str()));
    g_drawn = 0;
    Pump(300);
    Check(L"player: goes on", g_drawn >= 3);

    ShowWindow(h, SW_HIDE);
    Pump(100);
    g_drawn = 0;
    Pump(700);
    Check(L"player: paused while hidden", g_drawn == 0);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump(900);
    Check(L"player: starts again", g_drawn >= 3);

    for (int i = 0; i < 200; ++i) {
        g_player.Play(h, kImage, 1, once, 100);
        if (i % 3 == 0) {
            Pump(1);
        }
    }
    g_player.Stop();
    g_drawn = 0;
    Pump(200);
    Check(L"player: nothing after Stop", g_drawn == 0 && !g_player.Bitmap());
    const DWORD before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (int i = 0; i < 100; ++i) {
        g_player.Play(h, kImage, 1, once, 100);
        Pump(5);
    }
    g_player.Stop();
    Pump(100);
    Check(L"player: no bitmap left behind", GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= before + 2);
    g_player.End();
    DestroyWindow(h);
}

// Larger files, to look at: a square that crosses the picture.
void Samples(const std::wstring& base) {
    auto make = [](int w, int h, int count, unsigned ms, int square) {
        std::vector<Image> images{{0, 0, w, h, kRed, ms, 1}};
        for (int i = 1; i < count; ++i) {
            images.push_back({(w - square) * i / count / 2 * 2, (h - square) * i / count / 2 * 2, square, square, i % 2 ? kBlue : kGreen, ms, 1});
        }
        return images;
    };
    Save(base, L"moving.webp", Webp(600, 400, 0, make(600, 400, 20, 100, 120)));
    Save(base, L"moving.gif", Gif(600, 400, 0, make(600, 400, 20, 100, 120)));
    Save(base, L"twice.webp", Webp(400, 600, 2, make(400, 600, 10, 100, 100)));
    Save(base, L"large.webp", Webp(1920, 1080, 0, make(1920, 1080, 100, 33, 400)));
    Save(base, L"large.gif", Gif(1920, 1080, 0, make(1920, 1080, 100, 30, 400)));
    auto clear = make(600, 400, 20, 100, 120);
    clear[0].color = kNone;
    for (Image& i : clear) {
        i.disposal = 2;
    }
    Save(base, L"clear.webp", Webp(600, 400, 0, clear));
    Save(base, L"clear.gif", Gif(600, 400, 0, clear));
    const std::string still = "WEBP" + Vp8l({0, 0, 300, 300, kGreen});
    Save(base, L"still.webp", "RIFF" + Little(static_cast<unsigned>(still.size()), 4) + still);
    Save(base, L"damaged.webp", "RIFF....WEBPnothing");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2 || FAILED(OleInitialize(nullptr))) {
        return 2;
    }
    if (argc > 2) {
        Samples(argv[1]);
        return 0;
    }
    TestCanvas();
    TestGif(argv[1]);
    TestWebp(argv[1]);
    TestDamaged(argv[1]);
    TestPlayer(argv[1]);
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
