// Test bench: videos, made by the test itself with the encoder of Windows.
// Usage: VideoTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
// Where Windows has no player or no encoder (some servers, "N" editions), the checks are skipped.
#include "MediaInfo.h"
#include "TestUtil.h"
#include "VideoPlayer.h"

#include <clocale>
#include <cmath>
#include <functional>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

namespace {

constexpr UINT kEvent = WM_APP + 1;
constexpr UINT kWidth = 320;
constexpr UINT kHeight = 240;
constexpr std::uint32_t kRed = 0xFFE00000;
constexpr std::uint32_t kGreen = 0xFF00C000;
constexpr std::uint32_t kBlue = 0xFF0000E0;

void Check(const std::wstring& what, bool ok) {
    CHECK(ok, what.c_str());
}

// Two seconds: red, then blue. The top left corner is always green.
// sound: with a silent sound track.
bool MakeVideo(const std::wstring& path, UINT fps, UINT rotation, int images, bool sound = false) {
    ComPtr<IMFSinkWriter> writer;
    ComPtr<IMFMediaType> out;
    ComPtr<IMFMediaType> in;
    DWORD stream = 0;
    auto common = [&](IMFMediaType* t, const GUID& format) {
        return SUCCEEDED(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) && SUCCEEDED(t->SetGUID(MF_MT_SUBTYPE, format)) &&
               SUCCEEDED(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
               SUCCEEDED(MFSetAttributeSize(t, MF_MT_FRAME_SIZE, kWidth, kHeight)) &&
               SUCCEEDED(MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps, 1)) &&
               SUCCEEDED(MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    };
    if (FAILED(MFCreateSinkWriterFromURL(path.c_str(), nullptr, nullptr, writer.Put())) || FAILED(MFCreateMediaType(out.Put())) ||
        FAILED(MFCreateMediaType(in.Put())) || !common(out.Get(), MFVideoFormat_H264) || !common(in.Get(), MFVideoFormat_RGB32) ||
        FAILED(out->SetUINT32(MF_MT_AVG_BITRATE, 1'000'000)) || FAILED(out->SetUINT32(MF_MT_VIDEO_ROTATION, rotation)) ||
        FAILED(in->SetUINT32(MF_MT_DEFAULT_STRIDE, kWidth * 4)) || FAILED(writer->AddStream(out.Get(), &stream)) ||
        FAILED(writer->SetInputMediaType(stream, in.Get(), nullptr))) {
        return false;
    }
    if (sound) {
        constexpr UINT kRate = 48000;
        ComPtr<IMFMediaType> aac;
        ComPtr<IMFMediaType> pcm;
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> sample;
        BYTE* bytes = nullptr;
        DWORD track = 0;
        auto type = [](IMFMediaType* t, const GUID& format) {
            return SUCCEEDED(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) && SUCCEEDED(t->SetGUID(MF_MT_SUBTYPE, format)) &&
                   SUCCEEDED(t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) && SUCCEEDED(t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1)) &&
                   SUCCEEDED(t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate));
        };
        const DWORD size = kRate * 2 * static_cast<DWORD>(images) / fps;
        if (FAILED(MFCreateMediaType(aac.Put())) || FAILED(MFCreateMediaType(pcm.Put())) || !type(aac.Get(), MFAudioFormat_AAC) ||
            !type(pcm.Get(), MFAudioFormat_PCM) || FAILED(aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 12000)) ||
            FAILED(writer->AddStream(aac.Get(), &track)) || FAILED(writer->SetInputMediaType(track, pcm.Get(), nullptr)) ||
            FAILED(writer->BeginWriting()) || FAILED(MFCreateMemoryBuffer(size, buffer.Put())) ||
            FAILED(buffer->Lock(&bytes, nullptr, nullptr))) {
            return false;
        }
        memset(bytes, 0, size);
        buffer->Unlock();
        buffer->SetCurrentLength(size);
        if (FAILED(MFCreateSample(sample.Put())) || FAILED(sample->AddBuffer(buffer.Get())) || FAILED(sample->SetSampleTime(0)) ||
            FAILED(sample->SetSampleDuration(10'000'000ll * images / fps)) || FAILED(writer->WriteSample(track, sample.Get()))) {
            return false;
        }
    } else if (FAILED(writer->BeginWriting())) {
        return false;
    }
    for (int i = 0; i < images; ++i) {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> sample;
        BYTE* bytes = nullptr;
        if (FAILED(MFCreateMemoryBuffer(kWidth * kHeight * 4, buffer.Put())) || FAILED(buffer->Lock(&bytes, nullptr, nullptr))) {
            return false;
        }
        auto* p = reinterpret_cast<std::uint32_t*>(bytes);
        for (UINT y = 0; y < kHeight; ++y) {
            for (UINT x = 0; x < kWidth; ++x) {
                *p++ = x < kWidth / 4 && y < kHeight / 4 ? kGreen : i < static_cast<int>(fps) ? kRed : kBlue;
            }
        }
        buffer->Unlock();
        buffer->SetCurrentLength(kWidth * kHeight * 4);
        if (FAILED(MFCreateSample(sample.Put())) || FAILED(sample->AddBuffer(buffer.Get())) ||
            FAILED(sample->SetSampleTime(10'000'000ll * i / fps)) || FAILED(sample->SetSampleDuration(10'000'000ll / fps)) ||
            FAILED(writer->WriteSample(stream, sample.Get()))) {
            return false;
        }
    }
    return SUCCEEDED(writer->Finalize());
}

std::string ReadBytes(const std::wstring& path) {
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string data(GetFileSize(f, nullptr), '\0');
    DWORD read = 0;
    ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &read, nullptr);
    CloseHandle(f);
    return data;
}

// --- Images for the Photos view ---

struct Shown {
    int w = 0;
    int h = 0;
    unsigned ms = 0;
    bool last = false;
    char corner[4]{};  // top left, top right, bottom left, bottom right: r, g, b or ?
    char center = '?';
};

char Name(std::uint32_t c) {
    const int r = (c >> 16) & 255;
    const int g = (c >> 8) & 255;
    const int b = c & 255;
    return c >> 24 != 255 ? '?' : r > 150 && g < 90 && b < 90 ? 'r' : g > 120 && r < 90 && b < 90 ? 'g' : b > 150 && r < 90 && g < 90 ? 'b' : '?';
}

bool NextImage(AnimationReader& reader, Shown* s) {
    AnimationImage image;
    if (!reader.Next(&image)) {
        return false;
    }
    DIBSECTION d{};
    GetObjectW(image.bitmap, sizeof(d), &d);
    const auto* p = static_cast<const std::uint32_t*>(d.dsBm.bmBits);
    s->w = d.dsBm.bmWidth;
    s->h = d.dsBm.bmHeight;
    s->ms = image.ms;
    s->last = image.last;
    auto at = [&](int x, int y) { return Name(p[static_cast<size_t>(y) * static_cast<size_t>(s->w) + static_cast<size_t>(x)]); };
    const int m = 6;
    s->corner[0] = at(m, m);
    s->corner[1] = at(s->w - 1 - m, m);
    s->corner[2] = at(m, s->h - 1 - m);
    s->corner[3] = at(s->w - 1 - m, s->h - 1 - m);
    s->center = at(s->w / 2, s->h / 2);
    DeleteObject(image.bitmap);
    return true;
}

void TestImages(const std::wstring& base, const std::wstring& video) {
    wprintf(L"--- Images\n");
    AnimationReader reader;
    Shown s;
    Check(L"opens", reader.Open(video, 1000));
    Check(L"first image: size, red, green corner at the top left", NextImage(reader, &s) && s.w == 320 && s.h == 240 && s.center == 'r' &&
                                                                        s.corner[0] == 'g' && s.corner[1] == 'r' && s.corner[2] == 'r');
    // Read without waiting: no image is late, none is skipped.
    unsigned ms = s.ms;
    int count = 1;
    std::string colors(1, s.center);
    while (ms < 3990 && count < 400 && NextImage(reader, &s) && !s.last) {
        ms += s.ms;
        ++count;
        if (colors.back() != s.center) {
            colors += s.center;
        }
    }
    Check(L"two rounds: red, blue, red, blue (" + std::wstring(colors.begin(), colors.end()) + L")", colors == "rbrb");
    Check(L"right speed: " + std::to_wstring(count) + L" images in " + std::to_wstring(ms) + L" ms", count >= 118 && count <= 122 && ms < 4100);

    Check(L"reduced", reader.Open(video, 100) && NextImage(reader, &s) && s.w == 100 && std::abs(s.h - 75) <= 1 && s.corner[0] == 'g');

    // Too slow: goes on at the right place in the video.
    reader.Open(video, 100);
    NextImage(reader, &s);
    ms = s.ms;
    const ULONGLONG from = GetTickCount64();
    for (int i = 0; i < 8; ++i) {
        Sleep(100);
        NextImage(reader, &s);
        ms += s.ms;
    }
    const int behind = static_cast<int>(GetTickCount64() - from) - static_cast<int>(ms);
    Check(L"late images are skipped (" + std::to_wstring(behind) + L" ms behind)", std::abs(behind) < 250);

    const std::wstring fast = JoinPath(base, L"fast.mp4");
    if (MakeVideo(fast, 60, 0, 120)) {
        count = 0;
        ms = 0;
        for (reader.Open(fast, 100); ms < 1990 && count < 400 && NextImage(reader, &s); ms += s.ms) {
            ++count;
        }
        Check(L"60 images per second: every second one (" + std::to_wstring(count) + L")", count >= 58 && count <= 62);
    }
    const std::wstring turned = JoinPath(base, L"turned.mp4");
    if (MakeVideo(turned, 30, 90, 60)) {
        Check(L"turned video: upright", reader.Open(turned, 1000) && NextImage(reader, &s) && s.w == 240 && s.h == 320);
        Check(L"turned video: the corner moved", (s.corner[0] == 'g') + (s.corner[1] == 'g') + (s.corner[2] == 'g') + (s.corner[3] == 'g') == 1 &&
                                                     s.corner[0] != 'g' && s.center == 'r');
    }
    Check(L"file renamed while open", reader.Open(video, 100) && NextImage(reader, &s) &&
                                          MoveFileW(video.c_str(), (video + L"2").c_str()) && NextImage(reader, &s));
    Check(L"and back", MoveFileW((video + L"2").c_str(), video.c_str()) != 0);
    reader.Close();
    const HANDLE alone = CreateFileW(video.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Check(L"file free after Close", alone != INVALID_HANDLE_VALUE);
    CloseHandle(alone);
}

void TestRules(const std::wstring& base, const std::wstring& video) {
    wprintf(L"--- Which files\n");
    Check(L"videos by extension", IsVideoFile(L"a.MP4") && IsVideoFile(L"a.webm") && IsVideoFile(L"a.ogv") && !IsVideoFile(L"a.ts") &&
                                      !IsVideoFile(L"a.webp") && !IsVideoFile(L"mp4"));
    Check(L"time", FormatSeconds(0) == L"0:00" && FormatSeconds(65) == L"1:05" && FormatSeconds(3723) == L"1:02:03");
    const std::string bytes = ReadBytes(video);
    auto open = [&](const wchar_t* name, const std::string& data, bool internet, DWORD attributes) {
        const std::wstring path = JoinPath(base, name);
        WriteBytes(path, data);
        if (internet) {
            WriteBytes(path + L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
        }
        SetFileAttributesW(path.c_str(), attributes);
        ComPtr<IMFByteStream> stream;
        const VideoState state = OpenVideo(path, &stream);
        stream.Reset();
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return state;
    };
    Check(L"usual format from the Internet: yes", open(L"i.mp4", bytes, true, FILE_ATTRIBUTE_NORMAL) == VideoState::Ok);
    Check(L"unusual format from the Internet: no", open(L"i.3gp", bytes, true, FILE_ATTRIBUTE_NORMAL) == VideoState::NotAllowed);
    Check(L"unusual format, local: yes", open(L"l.3gp", bytes, false, FILE_ATTRIBUTE_NORMAL) == VideoState::Ok);
    Check(L"online only: not downloaded", open(L"o.mp4", bytes, false, FILE_ATTRIBUTE_OFFLINE) == VideoState::Online);
    ComPtr<IMFByteStream> none;
    Check(L"missing file", OpenVideo(JoinPath(base, L"nothing.mp4"), &none) == VideoState::Failed);
}

// --- Player ---

VideoPlayer g_player;
bool g_ready = false;
bool g_failed = false;

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == kEvent) {
        const VideoPlayer::Change change = g_player.OnMessage(w, l);
        g_ready = g_ready || change == VideoPlayer::Change::Ready;
        g_failed = g_failed || change == VideoPlayer::Change::Failed;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool PumpUntil(const std::function<bool()>& done, DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (!done()) {
        if (GetTickCount64() >= end) {
            return false;
        }
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
    return true;
}

void Pump(DWORD ms) {
    PumpUntil([] { return false; }, ms);
}

// Opens a file and waits for the answer.
bool Open(HWND h, const std::wstring& path, bool withoutSound = false) {
    g_ready = g_failed = false;
    return g_player.Open(h, GetModuleHandleW(nullptr), kEvent, path, withoutSound) && PumpUntil([] { return g_ready || g_failed; }, 10000) && g_ready;
}

void TestPlayer(const std::wstring& base, const std::wstring& video) {
    wprintf(L"--- Player\n");
    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"VideoTest";
    RegisterClassW(&wc);
    const HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"VideoTest", L"", WS_POPUP, 0, 0, 400, 300, nullptr, nullptr,
                                   wc.hInstance, nullptr);
    if (!Open(h, video)) {
        Check(L"opens", false);
        return;
    }
    const SIZE size = g_player.Size();
    Check(L"size and length", size.cx == 320 && size.cy == 240 && std::abs(g_player.Length() - 2) < 0.1);
    Check(L"silent at first", g_player.Muted());
    Check(L"does not start alone", (Pump(300), g_player.Position() < 0.01));
    g_player.Mute(false);
    const bool sound = !g_player.Muted();
    g_player.Mute(true);
    Check(L"sound on and off", sound && g_player.Muted());

    g_player.Place({0, 0, 320, 240}, RGB(0, 0, 0));
    g_player.Play(true);
    Check(L"plays", PumpUntil([] { return g_player.Position() > 0.4; }, 5000));
    g_player.Play(false);
    Pump(200);
    const double stopped = g_player.Position();
    Pump(300);
    Check(L"pause", std::abs(g_player.Position() - stopped) < 0.02);
    for (int i = 0; i <= 10; ++i) {
        g_player.Seek(0.15 * i, i == 10);  // like the mouse on the position
    }
    Check(L"goes to the last place asked for", PumpUntil([] { return std::abs(g_player.Position() - 1.5) < 0.05; }, 3000) && (Pump(300), std::abs(g_player.Position() - 1.5) < 0.05));
    g_player.Play(true);
    Check(L"starts again at the end", PumpUntil([] { return g_player.Position() < 1; }, 3000));

    const std::wstring copy = JoinPath(base, L"copy.mp4");
    CopyFileW(video.c_str(), copy.c_str(), FALSE);
    Open(h, copy);
    g_player.Play(true);
    Pump(200);
    Check(L"renamed while it plays", MoveFileW(copy.c_str(), (copy + L"2").c_str()) != 0);
    Check(L"deleted while it plays", DeleteFileW((copy + L"2").c_str()) && !Exists(copy + L"2"));
    const double before = g_player.Position();
    Check(L"goes on playing", PumpUntil([&] { return std::abs(g_player.Position() - before) > 0.2; }, 3000));

    const std::wstring heard = JoinPath(base, L"sound.mp4");
    if (MakeVideo(heard, 30, 0, 60, true)) {
        Check(L"with sound", Open(h, heard) && !g_player.NoSound());
        // The way used when Windows cannot decode the sound, whatever this version of Windows does by itself.
        Check(L"sound left out: opens", Open(h, heard, true) && g_player.NoSound() && g_player.Size().cx == 320);
        Check(L"sound left out: length " + std::to_wstring(g_player.Length()), std::abs(g_player.Length() - 2) < 0.1);
        g_player.Place({0, 0, 320, 240}, RGB(0, 0, 0));
        g_player.Play(true);
        Check(L"sound left out: plays", PumpUntil([] { return g_player.Position() > 0.4; }, 5000));
        g_player.Seek(1.5, true);
        Check(L"sound left out: changes place", PumpUntil([] { return g_player.Position() >= 1.5; }, 3000));
        Check(L"no sound to leave out: refused", !Open(h, video, true) && g_failed);
        // The name of a sound format that does not exist: no decoder, like Dolby or DTS on many computers.
        std::string data = ReadBytes(heard);
        const size_t at = data.find("mp4a");
        Check(L"sound track found", at != std::string::npos);
        if (at != std::string::npos) {
            data.replace(at, 4, "zzzz");
            const std::wstring unknown = JoinPath(base, L"unknown.mp4");
            WriteBytes(unknown, data);
            Check(L"unknown sound: opens", Open(h, unknown) && g_player.Size().cx == 320);
            Check(L"unknown sound: length " + std::to_wstring(g_player.Length()), std::abs(g_player.Length() - 2) < 0.1);
            // Some versions of Windows leave out such a sound by themselves: then there is no second try.
            wprintf(L"  note: sound left out by %s\n", g_player.NoSound() ? L"the program" : L"Windows");
            g_player.Place({0, 0, 320, 240}, RGB(0, 0, 0));
            g_player.Play(true);
            Check(L"unknown sound: plays", PumpUntil([] { return g_player.Position() > 0.4; }, 5000));
            g_player.Seek(1.5, true);
            Check(L"unknown sound: changes place", PumpUntil([] { return g_player.Position() >= 1.5; }, 3000));
            Check(L"unknown sound: starts again at the end", PumpUntil([] { return g_player.Position() < 1; }, 3000));
            g_player.Close();
            Pump(300);
            const HANDLE alone = CreateFileW(unknown.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            Check(L"unknown sound: file free after Close", alone != INVALID_HANDLE_VALUE);
            CloseHandle(alone);
        }
        Check(L"the next one has its sound again", Open(h, heard) && !g_player.NoSound());
    } else {
        wprintf(L"  skipped: Windows has no sound encoder here\n");
    }

    const std::string bytes = ReadBytes(video);
    const std::pair<const wchar_t*, std::string> bad[] = {
        {L"cut.mp4", bytes.substr(0, bytes.size() / 2)}, {L"empty.mp4", ""}, {L"text.mp4", std::string(5000, 'x')}};
    for (const auto& [name, data] : bad) {
        const std::wstring path = JoinPath(base, name);
        WriteBytes(path, data);
        Check(std::wstring(L"not played: ") + name, !Open(h, path) && g_failed && g_player.State() == VideoState::Failed);
        AnimationReader reader;
        Check(std::wstring(L"no images: ") + name, !reader.Open(path, 100));
    }
    // Damaged in the middle: anything but a crash or an endless wait.
    for (int round = 0; round < 6; ++round) {
        std::string damaged = bytes;
        for (size_t i = 200 + static_cast<size_t>(round) * 37; i < damaged.size(); i += 311) {
            damaged[i] = static_cast<char>(damaged[i] ^ 0x5A);
        }
        const std::wstring path = JoinPath(base, L"damaged.mp4");
        WriteBytes(path, damaged);
        AnimationReader reader;
        Shown s;
        if (reader.Open(path, 100)) {
            for (int i = 0; i < 70 && NextImage(reader, &s); ++i) {
            }
        }
        if (Open(h, path)) {
            g_player.Play(true);
            Pump(100);
        }
    }
    Check(L"damaged files: still there", true);

    g_player.Close();
    Pump(300);
    auto handles = [] {
        DWORD n = 0;
        GetProcessHandleCount(GetCurrentProcess(), &n);
        return static_cast<int>(n);
    };
    auto switches = [&] {
        for (int i = 0; i < 30; ++i) {
            g_player.Open(h, wc.hInstance, kEvent, video);
            Pump(i % 3 ? 5 : 80);
        }
        const bool ok = Open(h, video);
        g_player.Close();
        Pump(800);
        return ok;
    };
    Check(L"quick changes: the last one plays", switches());
    const int handles1 = handles();
    const DWORD gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    switches();
    const int more = handles() - handles1;
    Check(L"nothing left behind (" + std::to_wstring(more) + L" handles)",
          more < 30 && GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdi + 2 && GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS) <= user + 4);

    Open(h, video);
    g_player.Play(true);
    Pump(100);
    const ULONGLONG from = GetTickCount64();
    g_player.End();
    const ULONGLONG took = GetTickCount64() - from;
    Check(L"ends quickly (" + std::to_wstring(took) + L" ms)", took < 1500);
    DestroyWindow(h);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2 || FAILED(OleInitialize(nullptr))) {
        return 2;
    }
    {
        MediaFoundation player;
        const std::wstring video = JoinPath(argv[1], L"video.mp4");
        if (!player.Start()) {
            wprintf(L"  skipped: Windows has no media player here\n");
        } else if (!MakeVideo(video, 30, 0, 60)) {
            wprintf(L"  skipped: Windows has no video encoder here\n");
        } else {
            TestRules(argv[1], video);
            TestImages(argv[1], video);
            TestPlayer(argv[1], video);
        }
    }
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
