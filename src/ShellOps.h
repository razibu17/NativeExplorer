#pragma once

#include "Common.h"

#include <functional>
#include <memory>

// Listes d'images système : SHIL_SMALL (16), SHIL_LARGE (32), SHIL_EXTRALARGE (48).
HIMAGELIST GetShellImageList(int shil);
int GetFileIconIndex(const std::wstring& path, bool isDir, DWORD attributes);
int GetRealIconIndex(const std::wstring& path);  // lit le vrai fichier (lecteurs, dossiers spéciaux)
std::wstring GetTypeName(const std::wstring& path, bool isDir, DWORD attributes);
void FillShellInfo(FileItem& item);  // icône + type, avec cache par extension (thread-safe)

bool OpenPath(const std::wstring& path, bool isDir);
bool ShowProperties(HWND hwnd, const std::wstring& path);

struct ContextMenuResult {
    bool invoked = false;     // une commande du Shell a été exécutée
    // Verbe interne à traiter par l'appelant : "rename", "copy", "cut", "paste" ou "delete"
    // (ces opérations passent par nos propres fonctions, asynchrones et annulables).
    std::wstring verb;
    bool shift = false;       // Maj enfoncée au moment du choix (suppression définitive)
    UINT extraCommand = 0;    // identifiant d'une entrée ajoutée par l'appelant
};
struct ContextMenuExtra {
    UINT id;                  // doit être >= 0x8000 (hors plage du Shell)
    std::wstring text;
};
ContextMenuResult ShowShellContextMenu(HWND hwnd, const std::vector<std::wstring>& paths, const POINT& screenPt,
                                       const std::wstring& folderPath, bool background,
                                       const std::vector<ContextMenuExtra>& extras = {});
// À appeler depuis la WndProc : transmet les messages de menu aux IContextMenu2/3 (sous-menus "Envoyer vers", "Nouveau"…).
bool HandleContextMenuMessage(UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result);

bool RenameItem(HWND hwnd, const std::wstring& path, const std::wstring& newName);
bool CreateNewFolder(const std::wstring& parent, std::wstring* createdPath);
bool CopyPathsToClipboard(HWND hwnd, const std::vector<std::wstring>& paths, bool cut);
bool CopyTextToClipboard(HWND hwnd, const std::wstring& text);
// Lit les fichiers du presse-papiers (CF_HDROP) et l'effet souhaité (couper => déplacer).
// *sequence reçoit GetClipboardSequenceNumber() au moment de la lecture.
bool ReadClipboardFiles(HWND hwnd, std::vector<std::wstring>* paths, bool* move, DWORD* sequence);
void OpenTerminalHere(const std::wstring& dir);

std::wstring KnownFolder(REFKNOWNFOLDERID id);
std::vector<std::wstring> EnumDrives();

struct DriveInfo {
    std::wstring root;        // "C:\\"
    std::wstring label;       // "Windows (C:)"
    int icon = 0;             // index dans la liste d'images système
    UINT type = DRIVE_UNKNOWN;
    std::uint64_t freeBytes = 0;
    std::uint64_t totalBytes = 0;
    bool hasSpace = false;    // freeBytes/totalBytes valides
    bool ready = true;        // faux : lecteur amovible sans support
};
// Peut être lent (lecteur optique qui démarre) : à appeler depuis un thread de travail.
// Les lecteurs réseau ne sont jamais interrogés (un serveur injoignable bloquerait).
std::vector<DriveInfo> QueryDrives();

// Taille d'une arborescence (ne suit pas les jonctions). incomplete = sous-dossiers illisibles.
void ComputeDirSize(const std::wstring& root, const std::atomic<bool>& cancel, std::uint64_t* bytes,
                    std::uint64_t* files, bool* incomplete);
std::vector<FileItem> EnumerateDirectory(const std::wstring& path, bool showHidden, DWORD* error = nullptr);

struct SearchStats {
    std::uint64_t scannedDirs = 0;
    std::uint64_t found = 0;
    bool truncated = false;
};
// Filtre sur les noms :
//  - mode normal : jokers * et ?, plusieurs motifs séparés par ';' ("*.jpg;*.png").
//    Un motif sans joker est cherché n'importe où dans le nom ("rapport" => "*rapport*").
//  - mode regex : expression régulière ECMAScript, insensible à la casse, cherchée dans le nom.
// Thread-safe en lecture : une instance peut être partagée entre threads.
class NameMatcher {
public:
    NameMatcher(const std::wstring& query, bool regex);
    ~NameMatcher();
    NameMatcher(const NameMatcher&) = delete;
    NameMatcher& operator=(const NameMatcher&) = delete;
    bool Valid() const { return error_.empty(); }
    const std::wstring& Error() const { return error_; }
    bool Empty() const { return empty_; }
    // isDir : préfixes « file: » / « dir: ». size : option « taille: ». Les options « ext: » et
    // « taille: » ne retiennent que des fichiers.
    bool Match(const wchar_t* name, bool isDir = false, std::uint64_t size = 0) const;

    enum class Kind { Any, Files, Dirs };
    Kind TypeFilter() const { return kind_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Kind kind_ = Kind::Any;
    std::wstring error_;
    bool empty_ = true;
};

// Recherche récursive (itérative, ne suit pas les jonctions/liens symboliques pour éviter les boucles).
void SearchTree(const std::wstring& root, const NameMatcher& matcher, bool showHidden, const std::atomic<bool>& cancel,
                size_t maxResults, const std::function<void(std::vector<FileItem>&&)>& emit, SearchStats* stats);

HGLOBAL CreateHDrop(const std::vector<std::wstring>& paths);
std::vector<std::wstring> PathsFromHDrop(HDROP drop);

// Objet de données Shell pour le glisser-déposer (gère des éléments de dossiers différents).
HRESULT CreateDataObjectForPaths(HWND hwnd, const std::vector<std::wstring>& paths, IDataObject** out);
HRESULT BindToFolder(const std::wstring& folderPath, IShellFolder** folder);

// Marque de provenance Internet (Mark-of-the-Web, ZoneId >= 3).
bool IsFromInternetZone(const std::wstring& path);
