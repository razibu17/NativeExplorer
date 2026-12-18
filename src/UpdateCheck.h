#pragma once

#include "Common.h"

// Weekly check that the installed 7-Zip and WinRAR are the latest versions. This is the only Internet access that the
// application makes by itself, and it is off until the user accepts it. Nothing is downloaded or installed.

// Version numbers are packed (major << 16 | minor), so that they compare as integers. 0 = unknown.
constexpr DWORD PackVersion(DWORD major, DWORD minor) {
    return major << 16 | minor;
}
std::wstring VersionText(DWORD version);  // "26.06"

// From the version resource. testName: environment variable that replaces it in Debug builds.
DWORD InstalledVersion(const std::wstring& file, const wchar_t* testName = nullptr);

// Ask GitHub for the latest version. They block for a few seconds at most: worker thread only. 0 on any failure.
DWORD LatestSevenZip();  // official repository of 7-Zip
DWORD LatestWinRar();    // winget catalog of Microsoft: WinRAR has no repository

// Version in the address of a release page of the official repository. 0 if it is anything else.
DWORD ParseReleaseTag(const std::wstring& location);

// Highest version among the folder names of a GitHub folder listing (JSON). 0 if there is none.
DWORD ParseCatalog(const std::string& json);

// Times are in seconds. One check every 7 days, and 24 hours between attempts that fail.
bool IsCheckDue(DWORD now, DWORD lastSuccess, DWORD lastAttempt);
