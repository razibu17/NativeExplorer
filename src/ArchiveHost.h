#pragma once

#include "Archive.h"
#include "HelperProcess.h"
#include "SevenZipReader.h"

#include <functional>

// Archives are read in a second process (this same program, started in a hidden mode) that has almost no
// rights: a flaw in 7z.dll, or in our own .rpa reader, must not give a hostile archive access to the computer.
//
// The reader gets the archive as an open handle, and answers through a pipe. It cannot open the user's files,
// write to them, use the network or start a program (AppContainer without capabilities, in a job object).
// The main process checks every message as if the reader were hostile: it alone chooses the paths and writes
// the files. One process per archive: nothing remains from one to the next.

inline constexpr wchar_t kArchiveHostArg[] = L"/archivehost";
// Entry point of the reader process: argv[2]… are the handles.
int RunArchiveHost(int argc, LPWSTR* argv);

// Content of a list message. False if it is invalid; adds to *entries.
bool DecodeEntries(const std::vector<BYTE>& bytes, std::vector<RawEntry>* entries);
void EncodeEntry(WireWriter& out, const RawEntry& entry);

ArchiveKind ArchiveKindOf(const std::wstring& name);
// Other parts of an archive: the reader may only ask for names that follow from that of the archive.
bool IsVolumeName(const std::wstring& archiveName, const std::wstring& wanted);

// Bytes that can be written to the volume of dir while keeping a reserve: 1 GB, or 5% of a small volume.
std::uint64_t DiskBudget(const std::wstring& dir);

// Main process side. Every function is slow: call them from a worker thread. progress.cancel ends the reader
// at once, whatever it is doing.
class ArchiveHostClient {
public:
    explicit ArchiveHostClient(ArcProgress& progress);
    ~ArchiveHostClient();  // ends the process
    ArchiveHostClient(const ArchiveHostClient&) = delete;
    ArchiveHostClient& operator=(const ArchiveHostClient&) = delete;

    // Starts the reader and lists the archive. maxEntries: 0 = all.
    ArcError Open(const std::wstring& dll, const std::wstring& archive, const std::wstring& password, size_t maxEntries);
    const std::vector<RawEntry>& Entries() const { return entries_; }
    bool Truncated() const { return truncated_; }
    const std::wstring& Type() const { return type_; }  // see ArchiveTypeText

    struct Sink {
        std::function<ArcError(std::uint32_t index)> begin;
        std::function<ArcError(const BYTE* data, DWORD size)> write;  // never more than the known size of the entry
    };
    // Once, after Open. indices: files only, in ascending order.
    ArcError Extract(const std::vector<std::uint32_t>& indices, const Sink& sink);

private:
    struct Process;
    ArcError Stopped();  // the reader is gone, or sent something invalid
    bool AnswerVolume(const std::vector<BYTE>& request);
    bool ReadProgress(const std::vector<BYTE>& message);

    ArcProgress& progress_;
    std::unique_ptr<Process> p_;
    std::wstring archive_;
    ArchiveKind kind_ = ArchiveKind::Zip;
    std::vector<RawEntry> entries_;
    bool truncated_ = false;
    std::wstring type_;
};

// When the application exits: removes the local copy of the program and the registration of the sandbox.
void CleanArchiveHost();

#ifdef FILEOPS_TEST
// Test programs only: makes the reader misbehave (see TestReader in ArchiveHost.cpp).
extern std::uint32_t g_testReader;
extern std::wstring g_testReaderText;
extern bool g_testReaderCopy;  // always start the reader from the local copy of the program
extern std::uint64_t g_testDiskBudget;  // ~0 = real
// What a hostile archive would attempt. One bit for each success; text: "<user file>|<process id>|<TCP port>".
DWORD TryEverything(const std::wstring& text);
#endif
