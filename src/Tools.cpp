#include "Tools.h"

#include "ShellOps.h"

namespace {

// Text value of a key under HKLM, in the 64-bit or 32-bit registry view.
std::wstring MachineValue(const wchar_t* key, const wchar_t* name, DWORD view) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ | view, nullptr, buf, &size) != ERROR_SUCCESS) {
        return {};
    }
    std::wstring s = buf;
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

// Absolute path on a local drive, existing file.
bool IsUsable(const std::wstring& file) {
    if (file.size() < 4 || file[1] != L':' || file[2] != L'\\') {
        return false;
    }
    const DWORD attr = GetFileAttributesW(file.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool IsX64Image(const std::wstring& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    DWORD got = 0;
    bool ok = false;
    if (ReadFile(h, &dos, sizeof(dos), &got, nullptr) && got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(h, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
        struct {
            DWORD signature;
            IMAGE_FILE_HEADER file;
        } pe{};
        ok = ReadFile(h, &pe, sizeof(pe), &got, nullptr) && got == sizeof(pe) &&
             pe.signature == IMAGE_NT_SIGNATURE && pe.file.Machine == IMAGE_FILE_MACHINE_AMD64;
    }
    CloseHandle(h);
    return ok;
}

std::wstring ProgramFilesDir(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        s = p;
    }
    CoTaskMemFree(p);
    return s;
}

// Test builds only: NE_HIDE_TOOLS=7zip,winrar,npp makes these programs look uninstalled.
bool Hidden([[maybe_unused]] const wchar_t* name) {
#if defined(_DEBUG) || defined(FILEOPS_TEST)
    wchar_t buf[64]{};
    return GetEnvironmentVariableW(L"NE_HIDE_TOOLS", buf, static_cast<DWORD>(std::size(buf))) && wcsstr(buf, name);
#else
    return false;
#endif
}

}  // namespace

ExternalTools DetectTools() {
    ExternalTools t;
    constexpr DWORD kViews[] = {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY};

    if (!Hidden(L"7zip")) {
        for (DWORD view : kViews) {
            for (const wchar_t* name : {L"Path64", L"Path"}) {
                const std::wstring dir = MachineValue(L"SOFTWARE\\7-Zip", name, view);
                if (dir.empty()) {
                    continue;
                }
                const std::wstring dll = JoinPath(dir, L"7z.dll");
                const std::wstring gui = JoinPath(dir, L"7zG.exe");
                if (t.sevenZipDll.empty() && IsUsable(dll) && IsX64Image(dll)) {
                    t.sevenZipDll = dll;
                }
                if (t.sevenZipGui.empty() && IsUsable(gui)) {
                    t.sevenZipGui = gui;
                }
            }
        }
    }
    if (!Hidden(L"winrar")) {
        std::vector<std::wstring> candidates;
        for (DWORD view : kViews) {
            candidates.push_back(
                MachineValue(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\WinRAR.exe", nullptr, view));
        }
        candidates.push_back(JoinPath(ProgramFilesDir(FOLDERID_ProgramFiles), L"WinRAR\\WinRAR.exe"));
        candidates.push_back(JoinPath(ProgramFilesDir(FOLDERID_ProgramFilesX86), L"WinRAR\\WinRAR.exe"));
        for (const auto& c : candidates) {
            if (t.winRar.empty() && IsUsable(c) && _wcsicmp(FileNameOf(c).c_str(), L"WinRAR.exe") == 0) {
                t.winRar = c;
            }
        }
    }
    if (!Hidden(L"npp")) {
        for (DWORD view : kViews) {
            const std::wstring dir = MachineValue(L"SOFTWARE\\Notepad++", nullptr, view);
            const std::wstring exe = JoinPath(dir, L"notepad++.exe");
            if (t.notepadPlus.empty() && !dir.empty() && IsUsable(exe)) {
                t.notepadPlus = exe;
            }
        }
    }
    wchar_t sys[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n > 0 && n < MAX_PATH && IsUsable(JoinPath(sys, L"notepad.exe"))) {
        t.notepad = JoinPath(sys, L"notepad.exe");
    }
    return t;
}

std::wstring QuoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        // Backslashes are literal unless a quote follows: then they must be doubled.
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

namespace {

bool StartCommandLine(const std::wstring& exe, std::wstring cmd, const std::wstring& workDir, DWORD flags, HANDLE* process) {
    if (exe.empty() || cmd.size() > 32000) {
        return false;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        return false;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    if (process) {
        *process = pi.hProcess;
    } else {
        CloseHandle(pi.hProcess);
    }
    return true;
}

}  // namespace

bool StartProgram(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& workDir,
                  HANDLE* process) {
    std::wstring cmd = L"\"" + exe + L"\"";
    for (const auto& a : args) {
        cmd += L' ';
        cmd += QuoteArg(a);
    }
    return StartCommandLine(exe, std::move(cmd), workDir, 0, process);
}

bool ScriptCommand(const std::wstring& path, std::wstring* exe, std::wstring* commandLine) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    const bool batch = _wcsicmp(ext, L".bat") == 0 || _wcsicmp(ext, L".cmd") == 0;
    const bool powerShell = _wcsicmp(ext, L".ps1") == 0;
    wchar_t sys[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if ((!batch && !powerShell) || n == 0 || n >= MAX_PATH || path.find(L'"') != std::wstring::npos) {
        return false;
    }
    if (powerShell) {
        // The execution policy of Windows applies: it is never changed here.
        *exe = JoinPath(sys, L"WindowsPowerShell\\v1.0\\powershell.exe");
        *commandLine = L"\"" + *exe + L"\" -NoExit -File " + QuoteArg(path);
        return IsUsable(*exe);
    }
    if (path.find(L'%') != std::wstring::npos || IsFromInternetZone(path)) {
        return false;
    }
    // Two levels: the inner cmd runs the script, the outer one stays open whatever the script does.
    // Inner command line: cmd /s /c ""path"" (/s removes the outer quotes). For the outer cmd the path is then
    // outside quotes, so its special characters are escaped with "^".
    *exe = JoinPath(sys, L"cmd.exe");
    std::wstring escaped;
    for (wchar_t c : path) {
        if (wcschr(L"&|<>()^", c)) {
            escaped += L'^';
        }
        escaped += c;
    }
    *commandLine = L"\"" + *exe + L"\" /s /k \"\"" + *exe + L"\" /s /c \"\"" + escaped + L"\"\"\"";
    return IsUsable(*exe);
}

bool RunScript(const std::wstring& path) {
    std::wstring exe;
    std::wstring cmd;
    return ScriptCommand(path, &exe, &cmd) && StartCommandLine(exe, cmd, ParentPath(path), CREATE_NEW_CONSOLE, nullptr);
}

bool OpenInEditor(const std::wstring& exe, const std::vector<std::wstring>& files, bool oneFilePerProcess) {
    bool ok = !files.empty();
    std::vector<std::wstring> batch;
    size_t length = 0;
    auto flush = [&] {
        if (!batch.empty()) {
            ok = StartProgram(exe, batch, ParentPath(batch.front())) && ok;
            batch.clear();
            length = 0;
        }
    };
    for (const auto& f : files) {
        if (oneFilePerProcess || length + f.size() > 30000) {
            flush();
        }
        batch.push_back(f);
        length += f.size() + 3;
    }
    flush();
    return ok;
}

std::wstring NewTempPath(const wchar_t* suffix) {
    wchar_t dir[MAX_PATH + 1]{};
    const DWORD n = GetTempPathW(static_cast<DWORD>(std::size(dir)), dir);
    GUID id{};
    wchar_t text[40]{};
    if (n == 0 || n >= std::size(dir) || FAILED(CoCreateGuid(&id)) ||
        !StringFromGUID2(id, text, static_cast<int>(std::size(text)))) {
        return {};
    }
    return JoinPath(dir, L"NativeExplorer-" + std::wstring(text).substr(1, 36) + suffix);
}

std::wstring WriteListFile(const std::vector<std::wstring>& paths) {
    const std::wstring file = NewTempPath(L".txt");
    std::string data;
    for (const auto& p : paths) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, p.c_str(), static_cast<int>(p.size()), nullptr, 0, nullptr, nullptr);
        const size_t at = data.size();
        data.resize(at + static_cast<size_t>(n));
        WideCharToMultiByte(CP_UTF8, 0, p.c_str(), static_cast<int>(p.size()), data.data() + at, n, nullptr, nullptr);
        data += "\r\n";
    }
    HANDLE h = file.empty() ? INVALID_HANDLE_VALUE
                            : CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    DWORD written = 0;
    const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(file.c_str());
        return {};
    }
    return file;
}
