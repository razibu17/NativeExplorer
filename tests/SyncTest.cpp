// Test bench: folder comparison and synchronization, media columns, script launching.
// Usage: SyncTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
#include "FolderSync.h"
#include "MediaInfo.h"
#include "ShellOps.h"
#include "TestUtil.h"
#include "Tools.h"

#include <clocale>

namespace {

constexpr ULONGLONG kSecond = 10000000ull;
const ULONGLONG kBase = 133500000000000000ull;

void Put(const std::wstring& path, const std::string& data, ULONGLONG time) {
    SHCreateDirectoryExW(nullptr, ParentPath(path).c_str(), nullptr);
    WriteBytes(path, data);
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    const FILETIME ft{static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)};
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

std::string Get(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return "<missing>";
    }
    std::string s(65536, '\0');
    DWORD n = 0;
    ReadFile(h, s.data(), static_cast<DWORD>(s.size()), &n, nullptr);
    CloseHandle(h);
    s.resize(n);
    return s;
}

const SyncItem* Find(const SyncResult& r, const wchar_t* rel) {
    for (const auto& it : r.items) {
        if (it.rel == rel) {
            return &it;
        }
    }
    return nullptr;
}

// Runs the request as the application does and returns its result.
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

void Plan(SyncResult& r, bool mirror) {
    for (auto& it : r.items) {
        it.action = DefaultAction(it.state, mirror);
    }
}

void Fill(const std::wstring& l, const std::wstring& r) {
    Put(JoinPath(l, L"same.txt"), "same", kBase);
    Put(JoinPath(r, L"SAME.txt"), "same", kBase + kSecond);  // other case, 1 second apart (FAT)
    Put(JoinPath(l, L"newer.txt"), "new version", kBase + 100 * kSecond);
    Put(JoinPath(r, L"newer.txt"), "old", kBase);
    Put(JoinPath(l, L"older.txt"), "old", kBase);
    Put(JoinPath(r, L"older.txt"), "new version", kBase + 100 * kSecond);
    Put(JoinPath(l, L"size.txt"), "12345", kBase);
    Put(JoinPath(r, L"size.txt"), "123", kBase);
    Put(JoinPath(l, L"bytes.txt"), "AAAA", kBase);
    Put(JoinPath(r, L"bytes.txt"), "BBBB", kBase);
    Put(JoinPath(l, L"touched.txt"), "equal", kBase + 100 * kSecond);
    Put(JoinPath(r, L"touched.txt"), "equal", kBase);
    Put(JoinPath(l, L"sous dossier é\\日本.txt"), "left only", kBase);
    Put(JoinPath(r, L"extra\\deep\\right.txt"), "right only", kBase);
    Put(JoinPath(l, L"kind"), "a file", kBase);
    Put(JoinPath(r, L"kind\\inside.txt"), "a folder", kBase);
    Put(JoinPath(l, L"desktop.ini"), "system", kBase);
    SetFileAttributesW(JoinPath(l, L"desktop.ini").c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
}

void TestCompare(const std::wstring& base) {
    wprintf(L"[Comparison]\n");
    const std::wstring l = JoinPath(base, L"cmp-left");
    const std::wstring r = JoinPath(base, L"cmp-right");
    Fill(l, r);
    std::atomic<bool> cancel{false};
    SyncResult res = CompareTrees(l, r, {}, cancel);
    auto state = [&](const wchar_t* rel, SyncState s) { const auto* i = Find(res, rel); return i && i->state == s; };
    CHECK(state(L"same.txt", SyncState::Same), L"same file: other case and 1 second apart");
    CHECK(state(L"newer.txt", SyncState::LeftNewer) && state(L"older.txt", SyncState::RightNewer), L"newer side found");
    CHECK(state(L"size.txt", SyncState::Different), L"same date, other size: no side is chosen");
    CHECK(state(L"sous dossier é\\日本.txt", SyncState::LeftOnly), L"file in a folder missing on the right");
    CHECK(state(L"extra\\deep\\right.txt", SyncState::RightOnly), L"file in folders missing on the left");
    CHECK(state(L"kind", SyncState::Blocked) && !Find(res, L"kind\\inside.txt"), L"file facing a folder: blocked");
    CHECK(!Find(res, L"desktop.ini"), L"hidden system file ignored");
    CHECK(state(L"bytes.txt", SyncState::Same) && state(L"touched.txt", SyncState::LeftNewer), L"dates and sizes only");
    res = CompareTrees(l, r, {true, true}, cancel);
    CHECK(state(L"bytes.txt", SyncState::Different) && state(L"touched.txt", SyncState::Same), L"comparison by content");
    res = CompareTrees(l, r, {false, false}, cancel);
    CHECK(Find(res, L"newer.txt") && !Find(res, L"extra\\deep\\right.txt"), L"without subfolders");
    CHECK(CompareTrees(l, JoinPath(base, L"missing"), {}, cancel).error != 0, L"missing folder: error, not \"everything is new\"");

    CHECK(CheckSyncRoots(l, r) == SyncRoots::Ok, L"two separate folders");
    CHECK(CheckSyncRoots(l, l + L"\\") == SyncRoots::Same, L"same folder refused");
    CHECK(CheckSyncRoots(base, l) == SyncRoots::Nested && CheckSyncRoots(l, base) == SyncRoots::Nested, L"nested folders refused");

    SyncItem it;
    it.state = SyncState::RightOnly;
    CHECK(DefaultAction(it.state, false) == SyncAction::ToLeft && DefaultAction(it.state, true) == SyncAction::DeleteRight,
          L"deletion only proposed in mirror mode");
    it.state = SyncState::Blocked;
    CHECK(NextAction(it) == SyncAction::None && DefaultAction(it.state, true) == SyncAction::None, L"blocked: never an action");

    FileItem a;
    a.name = L"x.txt";
    a.size = 1;
    FileItem b = a;
    b.name = L"X.TXT";
    CHECK(FilesToCopy({a}, {b}).empty() && FilesToCopy({a}, {}).size() == 1, L"quick comparison of two lists");
    b.size = 2;
    CHECK(FilesToCopy({a}, {b}).size() == 1, L"quick comparison: other size");
    b.size = 1;
    b.modified.dwHighDateTime = 1;
    CHECK(FilesToCopy({a}, {b}).empty() && FilesToCopy({b}, {a}).size() == 1, L"quick comparison: newer side only");
}

void TestSync(const std::wstring& base) {
    wprintf(L"[Synchronization]\n");
    const std::wstring l = JoinPath(base, L"sync-left");
    const std::wstring r = JoinPath(base, L"sync-right");
    Fill(l, r);
    std::atomic<bool> cancel{false};
    SyncResult res = CompareTrees(l, r, {}, cancel);
    Plan(res, false);
    const SyncTotals totals = CountActions(res.items);
    CHECK(totals.create == 2 && totals.replace == 3 && totals.replaceNewer == 0 && totals.remove == 0, L"totals shown to the user");
    auto done = Perform(BuildSyncRequest(l, r, res.items));
    CHECK(done && SUCCEEDED(done->hr) && done->changed == 0, L"operation succeeded");
    CHECK(Get(JoinPath(r, L"newer.txt")) == "new version" && Get(JoinPath(l, L"older.txt")) == "new version", L"newest version on both sides");
    CHECK(Get(JoinPath(r, L"sous dossier é\\日本.txt")) == "left only" && Get(JoinPath(l, L"extra\\deep\\right.txt")) == "right only",
          L"missing files copied with their folders");
    CHECK(Get(JoinPath(l, L"size.txt")) == "12345" && Get(JoinPath(r, L"size.txt")) == "123", L"undecided files untouched");
    CHECK(Get(JoinPath(l, L"kind")) == "a file" && Get(JoinPath(r, L"kind\\inside.txt")) == "a folder", L"blocked items untouched");
    CHECK(done->undo.type == UndoType::RecycleCreated && done->undo.items.size() == 2, L"undo: new copies only, never a replaced file");
    res = CompareTrees(l, r, {}, cancel);
    Plan(res, false);
    CHECK(CountActions(res.items).Empty(), L"nothing left to do");

    // Mirror.
    Put(JoinPath(r, L"only right.txt"), "to delete", kBase);
    Put(JoinPath(r, L"newer.txt"), "edited on the right", kBase + 900 * kSecond);
    res = CompareTrees(l, r, {}, cancel);
    Plan(res, true);
    CHECK(CountActions(res.items).remove == 1 && CountActions(res.items).replaceNewer == 1, L"mirror: newer files announced");
    done = Perform(BuildSyncRequest(l, r, res.items));
    CHECK(Get(JoinPath(r, L"only right.txt")) == "<missing>" && Get(JoinPath(r, L"newer.txt")) == "new version", L"mirror done");
    CHECK(done->undoRemoved.type == UndoType::Restore && done->undoRemoved.items.size() == 1, L"deletion can be undone");
    FileOpRequest back;
    back.kind = FileOpKind::Restore;
    back.isUndo = true;
    back.items = done->undoRemoved.items;
    Perform(std::move(back));
    CHECK(Get(JoinPath(r, L"only right.txt")) == "to delete", L"deleted file restored by the undo");

    // Files that change between the comparison and the operation.
    Put(JoinPath(l, L"fresh.txt"), "fresh", kBase);
    Put(JoinPath(l, L"late.txt"), "late", kBase);
    res = CompareTrees(l, r, {}, cancel);
    Plan(res, true);
    CHECK(CountActions(res.items).create == 2 && CountActions(res.items).remove == 1, L"plan before the change");
    Put(JoinPath(l, L"fresh.txt"), "changed meanwhile", kBase + 5 * kSecond);
    Put(JoinPath(r, L"late.txt"), "appeared meanwhile", kBase);
    done = Perform(BuildSyncRequest(l, r, res.items));
    CHECK(done->changed == 2 && !Exists(JoinPath(r, L"fresh.txt")) && Get(JoinPath(r, L"late.txt")) == "appeared meanwhile",
          L"changed files are skipped");
    CHECK(done->notRemoved == 1 && Exists(JoinPath(r, L"only right.txt")), L"no deletion when a copy is missing");
}

void TestUnsafe(const std::wstring& base) {
    wprintf(L"[Unreadable folders and links]\n");
    const std::wstring l = JoinPath(base, L"safe-left");
    const std::wstring r = JoinPath(base, L"safe-right");
    const std::wstring outside = JoinPath(base, L"outside");
    Put(JoinPath(l, L"locked\\a.txt"), "a", kBase);
    Put(JoinPath(r, L"locked\\a.txt"), "a", kBase);
    Put(JoinPath(r, L"locked\\b.txt"), "b", kBase);
    Put(JoinPath(outside, L"target.txt"), "outside", kBase);
    Put(JoinPath(r, L"link\\real.txt"), "real", kBase);
    _wsystem((L"mklink /j \"" + JoinPath(l, L"link") + L"\" \"" + outside + L"\" >nul").c_str());
    const std::wstring locked = JoinPath(l, L"locked");
    _wsystem((L"icacls \"" + locked + L"\" /deny *S-1-1-0:(RD) >nul").c_str());
    std::atomic<bool> cancel{false};
    SyncResult res = CompareTrees(l, r, {}, cancel);
    _wsystem((L"icacls \"" + locked + L"\" /remove:d *S-1-1-0 >nul").c_str());
    Plan(res, true);
    CHECK(res.unread.size() == 1 && res.unread[0] == L"locked" && !Find(res, L"locked\\b.txt"),
          L"unreadable folder left out: nothing in it can be deleted");
    const SyncItem* link = Find(res, L"link");
    CHECK(link && link->state == SyncState::Blocked && !Find(res, L"link\\real.txt") && !Find(res, L"link\\target.txt"),
          L"junction neither followed nor replaced");
    CHECK(CountActions(res.items).Empty(), L"mirror: nothing to do");
    CHECK(CheckSyncRoots(JoinPath(l, L"link"), outside) == SyncRoots::Same, L"same folder through a junction refused");
    RemoveDirectoryW(JoinPath(l, L"link").c_str());  // the link only
    CHECK(Exists(JoinPath(outside, L"target.txt")), L"target of the junction intact");
}

void TestMedia(const std::wstring& base) {
    wprintf(L"[Media columns]\n");
    CHECK(FormatDimensions({1920, 1080, 0}) == L"1920 × 1080" && FormatDimensions({}).empty(), L"dimensions");
    CHECK(FormatDuration({0, 0, 245000}) == L"4:05" && FormatDuration({0, 0, 3765000}) == L"1:02:45", L"durations");
    CHECK(FormatDuration({0, 0, 300}) == L"0:01" && FormatDuration({}).empty(), L"very short or unknown duration");
    CHECK(CompareDimensions({4000, 3000, 0}, {1920, 1080, 0}) > 0 && CompareDimensions({100, 50, 0}, {50, 100, 0}) > 0 &&
              CompareDimensions({5, 5, 0}, {5, 5, 0}) == 0,
          L"order by number of pixels");
    CHECK(CompareDuration({0, 0, 1}, {0, 0, 2}) < 0, L"order by duration");
    CHECK(IsMediaFile(L"a.JPG") && IsMediaFile(L"b.mkv") && !IsMediaFile(L"c.ts") && !IsMediaFile(L"jpg") && !IsMediaFile(L"d."),
          L"recognized formats");
    // 24-bit bitmap of 7 x 3 pixels.
    std::string bmp(54 + 24 * 3, '\0');
    bmp[0] = 'B';
    bmp[1] = 'M';
    bmp[2] = static_cast<char>(bmp.size());
    bmp[10] = 54;
    bmp[14] = 40;
    bmp[18] = 7;
    bmp[22] = 3;
    bmp[26] = 1;
    bmp[28] = 24;
    const std::wstring file = JoinPath(base, L"image é.bmp");
    WriteBytes(file, bmp);
    const MediaInfo info = ReadMediaInfo(file);
    CHECK(info.width == 7 && info.height == 3 && info.durationMs == 0, L"dimensions read from a real file");
    WriteBytes(JoinPath(base, L"broken.mp4"), "not a video");
    CHECK(ReadMediaInfo(JoinPath(base, L"broken.mp4")).width == 0, L"damaged file: unknown");
    CHECK(IsAudioFile(L"song.MP3") && IsAudioFile(L"b.flac") && IsAudioFile(L"c.opus") && !IsAudioFile(L"d.mp4") &&
              !IsAudioFile(L"mp3") && !IsMediaFile(L"song.mp3"),
          L"music formats, not pictures");
    CHECK(HasMediaInfo(L"a.mp3") && HasMediaInfo(L"b.jpg") && HasMediaInfo(L"c.mkv") && !HasMediaInfo(L"d.txt"),
          L"files whose details are read");
    // 2.5 s of silence, PCM 8 kHz mono 8 bits: Windows reads the length of any WAV file.
    const std::uint32_t samples = 20000;
    std::string wav = "RIFF....WAVEfmt ";
    const auto put32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            wav += static_cast<char>((v >> (8 * i)) & 0xFF);
        }
    };
    const auto put16 = [&](std::uint16_t v) {
        wav += static_cast<char>(v & 0xFF);
        wav += static_cast<char>(v >> 8);
    };
    put32(16);
    put16(1);     // PCM
    put16(1);     // mono
    put32(8000);  // samples per second
    put32(8000);  // bytes per second
    put16(1);     // bytes per sample
    put16(8);     // bits per sample
    wav += "data";
    put32(samples);
    wav.append(samples, static_cast<char>(0x80));
    const std::uint32_t riff = static_cast<std::uint32_t>(wav.size() - 8);
    for (int i = 0; i < 4; ++i) {
        wav[4 + i] = static_cast<char>((riff >> (8 * i)) & 0xFF);
    }
    const std::wstring song = JoinPath(base, L"chanson é.wav");
    WriteBytes(song, wav);
    const MediaInfo sound = ReadMediaInfo(song);
    CHECK(sound.durationMs >= 2400 && sound.durationMs <= 2600 && sound.width == 0, L"length of a real music file");
    CHECK(FormatDuration(sound) == L"0:03" || FormatDuration(sound) == L"0:02", L"music length as shown");
}

// Runs the command with "input" typed in its console and returns what it printed.
std::string RunConsole(const std::wstring& base, const std::wstring& exe, std::wstring cmd, const std::wstring& dir,
                       const std::string& input) {
    const std::wstring in = JoinPath(base, L"console-in.txt");
    const std::wstring out = JoinPath(base, L"console-out.txt");
    WriteBytes(in, input);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = CreateFileW(in.c_str(), GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);
    si.hStdOutput = CreateFileW(out.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    si.hStdError = si.hStdOutput;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 30000) != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 99);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(si.hStdInput);
    CloseHandle(si.hStdOutput);
    return Get(out);
}

void TestScripts(const std::wstring& base) {
    wprintf(L"[Scripts]\n");
    std::wstring exe;
    std::wstring cmd;
    CHECK(!ScriptCommand(JoinPath(base, L"a.txt"), &exe, &cmd), L"other files are not scripts");
    CHECK(!ScriptCommand(L"C:\\100%TEMP%\\a.bat", &exe, &cmd), L"\"%\" in the path: normal Windows launch");
    for (const wchar_t* name : {L"plain", L"with space", L"a & b (c) ^d", L"it's é 日本", L"x=1,y;z!", L"&calc&"}) {
        const std::wstring dir = JoinPath(base, std::wstring(L"dir ") + name);
        Put(JoinPath(dir, L"neighbor.txt"), "NEIGHBOR-READ", kBase);
        const std::wstring bat = JoinPath(dir, std::wstring(name) + L".bat");
        WriteBytes(bat, "@echo off\r\necho BAT-RAN\r\ntype neighbor.txt\r\nexit 3\r\n");
        std::string out = ScriptCommand(bat, &exe, &cmd) ? RunConsole(base, exe, cmd, dir, "echo still-%ERRORLEVEL%-open\r\nexit\r\n") : "";
        CHECK(out.find("BAT-RAN") != std::string::npos && out.find("NEIGHBOR-READ") != std::string::npos &&
                  out.find("still-3-open") != std::string::npos,
              (std::wstring(L"batch file, console still open after \"exit\": ") + name).c_str());
    }
    const std::wstring ps1 = JoinPath(base, L"dir it's é 日本\\it's [1] & é.ps1");
    WriteBytes(ps1, "Write-Output 'PS-RAN'; Get-Content neighbor.txt; exit 3\r\n");
    const std::string out = ScriptCommand(ps1, &exe, &cmd)
                                ? RunConsole(base, exe, cmd, ParentPath(ps1), "Write-Output ('still-' + 'open')\r\nexit\r\n")
                                : "";
    const bool refused = out.find("about_Execution_Policies") != std::string::npos;  // strict policy on this machine
    CHECK(refused || (out.find("PS-RAN") != std::string::npos && out.find("NEIGHBOR-READ") != std::string::npos), L"PowerShell script");
    CHECK(out.find("still-open") != std::string::npos, L"PowerShell console still open after \"exit\"");
    CHECK(cmd.find(L"ExecutionPolicy") == std::wstring::npos, L"the execution policy is not changed");
    const std::wstring web = JoinPath(base, L"web.bat");
    WriteBytes(web, "@echo off\r\n");
    WriteBytes(web + L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
    CHECK(!ScriptCommand(web, &exe, &cmd), L"batch file from the Internet: the Windows warning is kept");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage: SyncTest.exe <empty work folder>\n");
        return 2;
    }
    OleInitialize(nullptr);
    const std::wstring base = argv[1];
    TestCompare(base);
    TestSync(base);
    TestUnsafe(base);
    TestMedia(base);
    TestScripts(base);
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
