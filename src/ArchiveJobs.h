#pragma once

#include "Archive.h"
#include "Theme.h"
#include "Tools.h"

#include <functional>

// Extraction and creation of archives on a worker thread, built in (7z.dll) or with the programs of
// 7-Zip and WinRAR.
//
// Safety: files are extracted into a new hidden staging folder of the destination, then moved into
// place by FileOpManager: Windows asks about every conflict and nothing is overwritten silently.
// New archives are written under a temporary name and renamed at the end.

enum class ArcTool { BuiltIn, SevenZip, WinRar };
enum class ArcJobKind {
    Extract,
    Open,          // one file of an archive, to a private temporary folder
    Create,
    CreateDialog,  // the external program asks for the name and the options
};

struct ArcJobRequest {
    ArcJobKind kind = ArcJobKind::Extract;
    ArcTool tool = ArcTool::BuiltIn;
    ExternalTools programs;
    // Extract, Open
    std::vector<std::wstring> archives;
    std::vector<std::wstring> items;  // entries of the archive; empty = all
    std::wstring base;                // folder of the archive the items are in
    bool ownFolder = false;           // into a folder named after each archive
    std::wstring destDir;             // Extract, Create
    // Create
    std::vector<std::wstring> sources;
    std::wstring baseName;            // name without extension
    std::wstring extension;           // ".zip", ".7z", ".rar"
};

struct ArcJobResult {
    ArcJobRequest request;
    std::wstring stagingDir;             // Extract: to be moved then removed by the caller
    std::vector<std::wstring> extracted; // Extract: items of the staging folder to move to destDir
    std::wstring created;                // Create: the new archive. Open: the extracted file
    std::wstring message;                // errors and warnings to show; empty if there is nothing to say
    bool cancelled = false;
};

// Asks the user for a password. False = cancelled.
using AskPassword = std::function<bool(const std::wstring& archive, bool wrong, std::wstring* password)>;

// Runs the job on the calling thread. onFile: file now being processed.
std::unique_ptr<ArcJobResult> RunArchiveJob(ArcJobRequest request, ArcProgress& progress, const AskPassword& ask,
                                            const std::function<void(const std::wstring&)>& onFile);

// Runs it in the background, with a progress window if it lasts. owner receives WM_ARCHIVE_DONE, with an
// ArcJobResult* in lParam that it must delete.
bool StartArchiveJob(HWND owner, HINSTANCE instance, ArcJobRequest request, const Palette& pal);

// Modal password prompt. The caller clears the password after use (see ClearSecret).
bool PromptPassword(HWND owner, HINSTANCE instance, const std::wstring& archive, bool wrong, const Palette& pal,
                    std::wstring* password);
void ClearSecret(std::wstring& secret);
