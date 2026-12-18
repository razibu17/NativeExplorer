// Test bench: hashes, external program helpers.
// Usage: ToolsTest.exe <empty work folder>     (built and run by tests/run-tests.ps1)
#include "Hash.h"
#include "ShellOps.h"
#include "TestUtil.h"
#include "Tools.h"
#include "UpdateCheck.h"

#include <clocale>
#include <iterator>
#include <share.h>

static void TestHashes(const std::wstring& base) {
    wprintf(L"[Hashes]\n");
    std::atomic<bool> cancel{false};
    const std::wstring file = JoinPath(base, L"héllo 日本.bin");
    auto check = [&](const std::string& data, const wchar_t* h256, const wchar_t* h512, const wchar_t* what) {
        WriteBytes(file, data);
        const FileHashes r = HashFile(file, cancel);
        CHECK(r.error == 0 && r.sha256 == h256 && r.sha512 == h512, what);
    };
    // Published test vectors (FIPS 180, NIST).
    check("", L"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          L"cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
          L"47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
          L"empty file");
    check("abc", L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          L"ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
          L"2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
          L"\"abc\"");
    check(std::string(1000000, 'a'), L"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
          L"e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
          L"de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b",
          L"one million \"a\"");
    WriteBytes(file, std::string(5 * 1024 * 1024, 'x'));
    std::uint64_t seen = 0;
    HashFile(file, cancel, [&](DWORD n) { seen += n; });
    CHECK(seen == 5 * 1024 * 1024, L"progress adds up to the file size");
    const FileHashes stopped = HashFile(file, cancel, [&](DWORD) { cancel = true; });
    CHECK(stopped.error == ERROR_CANCELLED && stopped.sha256.empty(), L"cancelled: no partial hash is returned");
    cancel = false;
    CHECK(HashFile(JoinPath(base, L"missing"), cancel).error == ERROR_FILE_NOT_FOUND, L"missing file reported");
    DeleteFileW(file.c_str());
}

static void TestQuoting() {
    wprintf(L"[Argument quoting]\n");
    const std::vector<std::wstring> args = {L"plain", L"C:\\a b\\c.txt", L"C:\\ends with\\", L"C:\\no-space\\", L"",
                                            L"say \"hi\"", L"\\\\srv\\a b\\\\", L"a\\\\\"b", L"tab\there", L"é 日本 & %PATH% ^ |"};
    std::wstring cmd = L"x.exe";
    for (const auto& a : args) {
        cmd += L" " + QuoteArg(a);
    }
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmd.c_str(), &argc);
    bool same = argv && argc == static_cast<int>(args.size()) + 1;
    for (int i = 1; same && i < argc; ++i) {
        same = args[static_cast<size_t>(i) - 1] == argv[i];
    }
    LocalFree(argv);
    CHECK(same, L"every argument is read back unchanged");
}

static void TestTools() {
    wprintf(L"[External programs]\n");
    const ExternalTools t = DetectTools();
    CHECK(Exists(t.notepad), L"Notepad found in System32");
    wprintf(L"  info 7z.dll: %s\n  info WinRAR: %s\n  info Notepad++: %s\n", t.sevenZipDll.empty() ? L"no" : L"yes",
            t.winRar.empty() ? L"no" : L"yes", t.notepadPlus.empty() ? L"no" : L"yes");
    SetEnvironmentVariableW(L"NE_HIDE_TOOLS", L"7zip,winrar,npp");
    const ExternalTools none = DetectTools();
    CHECK(none.sevenZipDll.empty() && none.sevenZipGui.empty() && none.winRar.empty() && none.notepadPlus.empty(),
          L"test switch hides the programs");
    SetEnvironmentVariableW(L"NE_HIDE_TOOLS", nullptr);
}

// This program also plays the editor: started with NE_ECHO set, it appends its arguments to that file.
static void TestEditor(const std::wstring& base) {
    wprintf(L"[Starting an editor]\n");
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring echo = JoinPath(base, L"echo.txt");
    SetEnvironmentVariableW(L"NE_ECHO", echo.c_str());
    const std::vector<std::wstring> files = {JoinPath(base, L"a b.txt"), JoinPath(base, L"日本 é.txt"),
                                             JoinPath(base, L"-option like.txt")};
    auto run = [&](const std::vector<std::wstring>& list, bool one, int processes) {
        DeleteFileW(echo.c_str());
        bool ok = OpenInEditor(self, list, one);
        std::vector<std::wstring> seen;
        for (int i = 0; i < 100; ++i) {
            seen.clear();
            // Shared: an exclusive open would make the writers fail.
            if (FILE* f = _wfsopen(echo.c_str(), L"r, ccs=UTF-16LE", _SH_DENYNO)) {
                static wchar_t line[4096];
                while (fgetws(line, 4096, f)) {
                    seen.push_back(std::wstring(line, wcscspn(line, L"\n")));
                }
                fclose(f);
            }
            if (seen.size() == list.size() + static_cast<size_t>(processes)) {
                break;
            }
            Sleep(50);
        }
        const auto starts = std::count(seen.begin(), seen.end(), L"#");
        std::vector<std::wstring> paths;
        std::copy_if(seen.begin(), seen.end(), std::back_inserter(paths), [](const auto& s) { return s != L"#"; });
        auto sorted = list;
        std::sort(sorted.begin(), sorted.end());
        std::sort(paths.begin(), paths.end());
        return ok && starts == processes && paths == sorted;
    };
    CHECK(run(files, false, 1), L"several files in one process, names intact");
    CHECK(run(files, true, 3), L"one process per file");
    std::vector<std::wstring> many;
    for (int i = 0; i < 400; ++i) {
        many.push_back(L"C:\\" + std::wstring(150, L'x') + std::to_wstring(i));
    }
    CHECK(run(many, false, 3), L"long list split over several processes");
    CHECK(!OpenInEditor(JoinPath(base, L"missing.exe"), files, false), L"missing editor reported");
    SetEnvironmentVariableW(L"NE_ECHO", nullptr);
}

static int EchoArguments(const wchar_t* file, int argc, wchar_t** argv) {
    std::wstring data = L"#\n";
    for (int i = 1; i < argc; ++i) {
        data += std::wstring(argv[i]) + L"\n";
    }
    HANDLE h = CreateFileW(file, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    DWORD w = 0;
    WriteFile(h, data.data(), static_cast<DWORD>(data.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(h);
    return 0;
}

static void TestUpdateCheck() {  // no network access here
    wprintf(L"[7-Zip and WinRAR version check]\n");
    const std::wstring base = L"https://github.com/ip7z/7zip/releases/tag/";
    CHECK(ParseReleaseTag(base + L"26.06") == PackVersion(26, 6), L"release address read");
    bool refused = true;
    for (const std::wstring& bad :
         {std::wstring(), base, base + L"26", base + L"26.", base + L".06", base + L"26.06/", base + L"26.06 beta",
          base + L"v26.06", base + L"-1.06", base + L"99999.01", base + L"26.99999999999", base + L"26.06?x=1",
          std::wstring(L"http://github.com/ip7z/7zip/releases/tag/26.06"),
          std::wstring(L"https://github.com.example.org/ip7z/7zip/releases/tag/26.06"),
          std::wstring(L"https://github.com/other/7zip/releases/tag/26.06"), std::wstring(L"26.06")}) {
        refused = refused && ParseReleaseTag(bad) == 0;
    }
    CHECK(refused, L"any other address refused");
    CHECK(PackVersion(9, 20) < PackVersion(26, 6) && ParseReleaseTag(base + L"26.6") == PackVersion(26, 6) &&
              PackVersion(26, 10) > PackVersion(26, 6),
          L"versions compared as numbers");
    CHECK(VersionText(PackVersion(26, 6)) == L"26.06" && VersionText(PackVersion(9, 20)) == L"9.20", L"version text");
    // Shape of the answer of api.github.com: other fields, other names, any order.
    CHECK(ParseCatalog(R"([{"name":"7.9.0","path":"a/7.99.0"},{"name":"7.30.0","size":0},{"name": "7.23.0"},{"name":"Beta"},)"
                       R"({"name":"7.40.0.1"},{"name":"v8.0.0"},{"name":null}])") == PackVersion(7, 30),
          L"catalog: highest version");
    CHECK(ParseCatalog("") == 0 && ParseCatalog(R"({"message":"rate limit"})") == 0 && ParseCatalog(R"([{"name":"7.3)") == 0,
          L"catalog: no version in any other answer");
    constexpr DWORD day = 24 * 60 * 60;
    constexpr DWORD now = 1'800'000'000;
    CHECK(IsCheckDue(now, 0, 0), L"due when never done");
    CHECK(!IsCheckDue(now, now - 6 * day, now - 6 * day) && IsCheckDue(now, now - 7 * day, now - 7 * day),
          L"once every 7 days");
    CHECK(!IsCheckDue(now, now - 30 * day, now - day + 1) && IsCheckDue(now, now - 30 * day, now - day),
          L"24 hours after a failure");
    CHECK(IsCheckDue(now, now + day, now + day), L"clock set back: due");
    const std::wstring dll = DetectTools().sevenZipDll;
    CHECK(dll.empty() || InstalledVersion(dll) >= PackVersion(9, 0), L"version of the installed 7-Zip");
    const std::wstring rar = DetectTools().winRar;
    CHECK(rar.empty() || InstalledVersion(rar) >= PackVersion(5, 0), L"version of the installed WinRAR");
    CHECK(InstalledVersion(L"C:\\missing.dll") == 0, L"missing file: no version");
}

int wmain(int argc, wchar_t** argv) {
    wchar_t echo[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"NE_ECHO", echo, MAX_PATH)) {
        return EchoArguments(echo, argc, argv);
    }
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        wprintf(L"Usage: ToolsTest.exe <empty work folder>\n");
        return 2;
    }
    OleInitialize(nullptr);
    const std::wstring base = argv[1];
    TestHashes(base);
    TestQuoting();
    TestTools();
    TestUpdateCheck();
    TestEditor(base);
    wprintf(L"\n%s (%d failure(s))\n", g_fail ? L"FAILED" : L"PASSED", g_fail);
    OleUninitialize();
    return g_fail ? 1 : 0;
}
