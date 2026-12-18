#pragma once

#include "Common.h"

// Weekly check that the installed 7-Zip is the latest version. This is the only Internet access that the
// application makes by itself, and it is off until the user accepts it. Nothing is downloaded or installed.

// Version numbers are packed (major << 16 | minor), so that they compare as integers. 0 = unknown.
constexpr DWORD PackVersion(DWORD major, DWORD minor) {
    return major << 16 | minor;
}
std::wstring VersionText(DWORD version);  // "26.06"

DWORD InstalledVersion(const std::wstring& file);  // from the version resource

// Asks github.com for the latest 7-Zip release. Blocks for a few seconds at most: worker thread only.
// 0 on any failure.
DWORD LatestSevenZip();

// Version in the address of a release page of the official repository. 0 if it is anything else.
DWORD ParseReleaseTag(const std::wstring& location);

// Times are in seconds. One check every 7 days, and 24 hours between attempts that fail.
bool IsCheckDue(DWORD now, DWORD lastSuccess, DWORD lastAttempt);
