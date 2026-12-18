// Helpers shared by the test programs.
#pragma once

#include "Common.h"

#include <cstdio>

inline int g_fail = 0;
#define CHECK(c, msg)                                                   \
    do {                                                                \
        if (c) {                                                        \
            wprintf(L"  ok   %s\n", msg);                               \
        } else {                                                        \
            wprintf(L"  FAIL %s  (line %d)\n", msg, __LINE__);          \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

inline bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline void WriteBytes(const std::wstring& path, const std::string& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD w = 0;
    WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &w, nullptr);
    CloseHandle(f);
}
