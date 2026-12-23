#pragma once

#include "Common.h"

#include <functional>

// Reads archives with 7z.dll, from handles only: it never opens a file by its name. Used in the sandboxed
// process (see ArchiveHost.h), because 7z.dll parses files that can come from anywhere.

enum class ArchiveKind : std::uint32_t { Zip, SevenZip, Rar, Tar, GZip, TarGz, Rpa };

enum class ReadStatus : std::uint32_t { Ok, NoEngine, Password, Damaged, Failed, Unsupported, RunsCode };
struct ReadResult {
    ReadStatus status = ReadStatus::Ok;
    DWORD code = 0;  // Failed: Windows error
    bool Ok() const { return status == ReadStatus::Ok; }
};

struct RawEntry {
    std::wstring path;  // as stored in the archive: not checked
    bool isDir = false;
    bool link = false;  // symbolic or hard link, or something else that is not a file
    bool sizeKnown = false;  // size is a limit, not an estimate
    std::uint64_t size = 0;
    std::uint64_t modified = 0;  // FILETIME; 0 = not stored
    std::uint32_t attributes = 0;
};

class SevenZipReader {
public:
    struct Source {
        HANDLE file = nullptr;                                      // stays open, not closed here
        std::wstring name;                                          // name of the archive, without its folder
        std::wstring password;
        std::function<HANDLE(const std::wstring& name)> openVolume;  // other part of the archive, closed here; or null
    };
    struct Output {
        std::function<bool(std::uint32_t index)> begin;             // false = stop
        std::function<bool(const void* data, DWORD size)> write;    // belongs to the last entry begun
        std::function<bool(std::uint64_t done, std::uint64_t total)> progress;  // from any thread
    };

    SevenZipReader();
    ~SevenZipReader();
    SevenZipReader(const SevenZipReader&) = delete;
    SevenZipReader& operator=(const SevenZipReader&) = delete;

    ReadResult Load(const std::wstring& dll);
    ReadResult Open(ArchiveKind kind, Source source);  // not TarGz nor Rpa
    void Close();
    std::uint32_t Count() const;
    RawEntry Entry(std::uint32_t index) const;
    // indices: in ascending order. Folders are not reported.
    ReadResult Extract(const std::vector<std::uint32_t>& indices, const Output& output);

private:
    struct State;
    std::unique_ptr<State> s_;
};
