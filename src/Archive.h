#pragma once

#include "Common.h"

// Archives. Reading: in a sandboxed process (see ArchiveHost.h), with the 7z.dll of an installed 7-Zip, or without
// it for .rpa (see RpaArchive.h). Creation: with bit7z, that only Archive.cpp includes. Every function here can be slow: call them from a worker thread.

// .zip .7z .rar .gz .tgz .tar .rpa (by name only: .docx, .jar… keep their usual application).
bool IsArchiveName(const std::wstring& name);
// False for .rpa: read without 7-Zip, and that neither 7-Zip nor WinRAR can open.
bool NeedsSevenZip(const std::wstring& name);
// "photos.zip" -> "photos", "src.tar.gz" -> "src"
std::wstring ArchiveStem(const std::wstring& name);

// A location inside an archive is written as a virtual path: C:\dir\a.zip\sub.
// Splits it at the first component that is an existing archive file. False for ordinary paths.
bool SplitArchivePath(const std::wstring& path, std::wstring* archive, std::wstring* inner);

// Path of an archive entry in the form used here: backslashes, no "." component. False if it is
// unsafe ("..", absolute, drive letter), cannot exist on Windows, or holds characters that change the direction
// of the text ("photo" + U+202E + "gpj.exe" is displayed as "photoexe.jpg").
bool SafeEntryPath(const std::wstring& raw, std::wstring* safe);

// Pictures, sounds, videos and plain documents. Anything else could run a program when it is opened: a list of
// dangerous types would never be complete.
bool IsHarmlessToOpen(const std::wstring& name);

enum class ArcStatus { Ok, Cancelled, NoEngine, Password, Damaged, Failed, Unsupported, ReaderStopped, NoSandbox, RunsCode };
struct ArcError {
    ArcStatus status = ArcStatus::Ok;
    DWORD code = 0;     // Failed, NoSandbox: Windows error
    std::wstring file;  // file concerned, if known
    std::wstring type;  // see ArchiveTypeText
    bool Ok() const { return status == ArcStatus::Ok; }
    std::wstring Text() const;  // in the GUI language
};

// "Ren'Py archive: RPA-3.0", in the GUI language. Empty if type is empty: only .rpa archives have one.
std::wstring ArchiveTypeText(const std::wstring& type);

struct ArcProgress {
    std::atomic<std::uint64_t> total{0};
    std::atomic<std::uint64_t> done{0};
    std::atomic<bool> cancel{false};
};

struct ArchiveEntry {
    std::wstring path;  // safe, relative to the root of the archive
    bool isDir = false;
    std::uint64_t size = 0;
    FILETIME modified{};
    DWORD attributes = 0;
};
constexpr size_t kMaxArchiveEntries = 200000;
struct ArchiveList {
    std::vector<ArchiveEntry> entries;
    size_t skipped = 0;      // unsafe names
    bool truncated = false;  // more than kMaxArchiveEntries
    std::wstring type;       // see ArchiveTypeText
};

// The last lists are kept in memory until the date or size of the archive changes.
std::shared_ptr<const ArchiveList> ListArchive(const std::wstring& dll, const std::wstring& archive,
                                               const std::wstring& password, ArcProgress& progress, ArcError* error);
// Items directly inside a folder of the archive ("" = root). False if the folder does not exist.
bool ArchiveFolder(const ArchiveList& list, const std::wstring& inner, const std::wstring& virtualPath, bool showHidden,
                   std::vector<FileItem>* items);

// Extracts into destDir, an existing folder created by the caller for this purpose.
//   items: entries to extract, with everything below them; empty = all
//   base:  folder of the archive that becomes destDir ("" = root)
// Unsafe names, links and duplicates are not extracted; *skipped counts them. Some space always remains free on the
// volume (see DiskBudget), whatever sizes the archive announces.
ArcError ExtractArchive(const std::wstring& dll, const std::wstring& archive, const std::vector<std::wstring>& items,
                        const std::wstring& base, const std::wstring& destDir, const std::wstring& password,
                        ArcProgress& progress, size_t* skipped);

enum class ArcFormat { Zip, SevenZip };
// Creates a new archive. Stops at the first file that cannot be read: an archive is complete or absent.
// Junctions and symbolic links to folders are not followed.
ArcError CreateArchive(const std::wstring& dll, ArcFormat format, const std::vector<std::wstring>& sources,
                       const std::wstring& output, ArcProgress& progress);

// Copies the "from the Internet" mark of a file to every file below a folder.
void CopyInternetMark(const std::wstring& from, const std::wstring& dir);

// Private temporary folder of this process. Removed by CleanArchiveTemp when the application exits.
std::wstring NewArchiveTempDir();
void CleanArchiveTemp();
