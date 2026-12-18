#pragma once

#include "Common.h"

#include <functional>

struct Palette;

// SHA-256 and SHA-512 of a file, computed together in a single read (Windows CNG).
struct FileHashes {
    std::wstring path;
    std::wstring sha256;  // lowercase hexadecimal
    std::wstring sha512;
    DWORD error = ERROR_SUCCESS;  // ERROR_CANCELLED when interrupted
};
// onRead receives the number of bytes just read.
FileHashes HashFile(const std::wstring& path, const std::atomic<bool>& cancel,
                    const std::function<void(DWORD)>& onRead = {});

// Opens a window that hashes the files in the background and shows the results.
void ShowHashWindow(HWND owner, HINSTANCE instance, std::vector<std::wstring> files, HFONT font, const Palette& pal);
