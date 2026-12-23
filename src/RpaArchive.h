#pragma once

#include "Common.h"

// Reader for the archives of the Ren'Py game engine (.rpa). No other program or library is needed.
// An .rpa file is a header line, the files one after the other without compression, and an index: a Python
// dictionary, serialized with "pickle" and compressed with zlib.
//
// Safety: a pickle can run any code when Python loads it. Here only dictionaries, lists, tuples, strings and
// integers are understood; everything else is refused and nothing is ever executed.

struct RpaType {
    std::wstring name;       // "RPA-3.0"; "?" = not recognized
    bool supported = false;  // RPA-2.0 and RPA-3.0
};
// From the first bytes only: also works for a damaged archive. hasIndexFile: there is an .rpi file
// of the same name next to it, as for RPA-1.0.
RpaType IdentifyRpa(HANDLE file, bool hasIndexFile);

// The content of an entry is that of its segments, one after the other.
struct RpaSegment {
    std::shared_ptr<const std::string> prefix;  // bytes that come before those of the file; can be null
    std::uint64_t offset = 0;
    std::uint64_t length = 0;  // without the prefix
};
struct RpaEntry {
    std::string name;  // UTF-8, as stored: not checked
    std::vector<RpaSegment> segments;
    std::uint64_t size = 0;
};

// Index of a supported archive. Every segment is inside the file.
// False: *error is the Windows error, or 0 if the archive is refused: *runsCode tells if its index asks Python to
// run code, otherwise it is damaged. Can throw std::bad_alloc.
bool ReadRpaIndex(HANDLE file, std::vector<RpaEntry>* entries, DWORD* error, bool* runsCode);

// Reads at a position. Fewer bytes than asked is a failure (ERROR_HANDLE_EOF).
bool ReadFileAt(HANDLE file, std::uint64_t offset, void* data, DWORD size);

// Decompresses zlib data; bytes after its end are ignored. False: damaged, or larger than maxSize.
bool InflateZlib(const std::string& in, size_t maxSize, std::string* out);
