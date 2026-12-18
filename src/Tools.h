#pragma once

#include "Common.h"

// External programs this application can work with. Empty path = not installed.
// They are found through HKLM, Program Files and System32 only. HKCU and PATH are never used:
// any program running as the user can change them.
struct ExternalTools {
    std::wstring sevenZipDll;  // 64-bit 7z.dll (reads, extracts and creates archives)
    std::wstring sevenZipGui;  // 7zG.exe
    std::wstring winRar;       // WinRAR.exe
    std::wstring notepadPlus;  // notepad++.exe
    std::wstring notepad;      // System32\notepad.exe
};
ExternalTools DetectTools();  // cheap: a few registry values and file attributes

// Quotes one argument so that CommandLineToArgvW and the C runtime read it back unchanged.
std::wstring QuoteArg(const std::wstring& arg);

// Starts a program by its absolute path, without a shell. The caller closes *process.
bool StartProgram(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& workDir,
                  HANDLE* process = nullptr);

// Opens the files in an editor, with as few processes as the program allows.
bool OpenInEditor(const std::wstring& exe, const std::vector<std::wstring>& files, bool oneFilePerProcess);

// New file or folder with an unpredictable name in the user's temporary folder.
std::wstring NewTempPath(const wchar_t* suffix);

// Temporary UTF-8 list file (one path per line) for 7-Zip and WinRAR. Empty on failure.
std::wstring WriteListFile(const std::vector<std::wstring>& paths);
