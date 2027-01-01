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

// Pictures inside archives are decoded by Windows' decoders (WIC), which the reader's sandbox cannot use: they need
// COM and the registry. They run in a third process, in a sandbox of their own: an ordinary AppContainer, like the
// apps of the Microsoft Store, without capabilities, in a job object. It gets the bytes of one picture at a time
// and answers with its pixels only; it cannot open the user's files, use the network or start a program.
inline constexpr wchar_t kPictureHostArg[] = L"/picturehost";
int RunPictureHost(int argc, LPWSTR* argv);

inline constexpr UINT kMaxPictureBox = 2048;                    // pixels per side of a decoded picture
inline constexpr UINT kMaxPicturePixels = 1u << 20;             // of a decoded picture: 4 MB
inline constexpr std::uint64_t kMaxPictureBytes = 32ull << 20;  // an entry larger than this is not decoded
inline constexpr DWORD kPictureSilenceMs = 10000;               // a reader or decoder silent this long is stopped
inline constexpr DWORD kPictureBatchMs = 60000;                 // as is a reader that takes this long for one request

struct DecodedPicture {
    UINT width = 0;
    UINT height = 0;
    std::vector<BYTE> pixels;  // straight (not premultiplied) BGRA rows, top-down; checked: width x height x 4
};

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

    // The content of small entries (pictures: at most kMaxPictureBytes each), in memory. As often as needed after
    // Open, not after Extract. indices: files only, in ascending order. done is called for the entries that could be
    // read, in that order; the others are left out. The reader is stopped if it stays silent for kPictureSilenceMs
    // (done excepted), or if one request lasts over kPictureBatchMs.
    ArcError Fetch(const std::vector<std::uint32_t>& indices,
                   const std::function<void(std::uint32_t index, std::vector<BYTE>& bytes)>& done);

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

// Main process side of the picture decoder. Decode is slow: call it from a worker thread. progress.cancel ends the
// decoder at once. A decoder that stops is started again for the next picture, a few times at most.
class PictureHostClient {
public:
    explicit PictureHostClient(ArcProgress& progress);
    ~PictureHostClient();  // ends the process
    PictureHostClient(const PictureHostClient&) = delete;
    PictureHostClient& operator=(const PictureHostClient&) = delete;

    // Reduced to fit maxWidth x maxHeight (see kMaxPictureBox and kMaxPicturePixels). extension: from the name of the
    // picture. False if it cannot be read.
    bool Decode(const std::vector<BYTE>& bytes, const std::wstring& extension, UINT maxWidth, UINT maxHeight,
                DecodedPicture* out);

private:
    struct Process;
    bool Start();

    ArcProgress& progress_;
    std::unique_ptr<Process> p_;
    int starts_ = 0;
};

// When the application exits: removes the local copy of the program and the registration of the sandbox.
void CleanArchiveHost();

#ifdef FILEOPS_TEST
// Test programs only: makes the reader misbehave (see TestReader in ArchiveHost.cpp).
extern std::uint32_t g_testReader;
extern std::wstring g_testReaderText;
extern bool g_testReaderCopy;  // always start the reader from the local copy of the program
extern std::uint64_t g_testDiskBudget;  // ~0 = real
extern DWORD g_testPictureSilenceMs;
extern DWORD g_testPictureBatchMs;
extern std::uint32_t g_testDecoder;  // makes the picture decoder misbehave (see TestDecoder in ArchiveHost.cpp)
// What a hostile archive would attempt. One bit for each success; text: "<user file>|<process id>|<TCP port>".
DWORD TryEverything(const std::wstring& text);
#endif
