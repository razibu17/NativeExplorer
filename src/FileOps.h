#pragma once

#include "Common.h"

// Opérations sur les fichiers (copie, déplacement, suppression, annulation) exécutées sur un
// thread de travail : la fenêtre reste utilisable pendant l'opération. Le dialogue de progression
// standard de Windows (pause, annulation, conflits de noms) est conservé.
//
// Sécurité : aucune opération ne s'exécute avec FOF_NOCONFIRMATION ; les conflits sont toujours
// soumis à l'utilisateur. Une opération en cours n'est jamais interrompue par la fermeture de
// l'application (voir ExplorerWindow : WM_CLOSE / WM_QUERYENDSESSION).

enum class FileOpKind {
    Copy,      // sources -> destDir
    Move,      // sources -> destDir
    Recycle,   // sources -> Corbeille
    Delete,    // sources supprimées définitivement (confirmation du Shell)
    MoveBack,  // items : src -> destDir/newName (annulation d'un déplacement ou d'un renommage)
    Restore,   // items : élément de la Corbeille (pidl) -> destDir/newName (annulation d'une mise à la corbeille)
};

struct FileOpItem {
    std::wstring src;          // chemin de l'élément (MoveBack)
    std::wstring destDir;      // dossier d'origine à restaurer
    std::wstring newName;      // nom d'origine
    std::vector<BYTE> pidl;    // IDList absolue de l'élément dans la Corbeille (Restore)
};

enum class UndoType { None, RecycleCreated, MoveBack, Restore };

struct UndoRecord {
    UndoType type = UndoType::None;
    std::vector<FileOpItem> items;  // RecycleCreated : items[i].src = élément créé par la copie
    std::wstring label;             // "la copie de 3 élément(s)"…
};

struct FileOpRequest {
    FileOpKind kind = FileOpKind::Copy;
    std::vector<std::wstring> sources;
    std::wstring destDir;
    std::vector<FileOpItem> items;
    DWORD clipboardSeq = 0;  // couper/coller : vider le presse-papiers seulement s'il n'a pas changé
    bool isUndo = false;
};

struct FileOpResult {
    std::uint64_t id = 0;
    FileOpRequest request;
    HRESULT hr = S_OK;
    bool aborted = false;
    bool nothingToDo = false;
    UndoRecord undo;
    std::vector<std::wstring> removed;   // éléments qui ont quitté leur emplacement (déplacés/supprimés)
    std::vector<std::wstring> affected;  // dossiers dont le contenu a changé
};

// Retire les sources sans effet (déplacer vers son propre dossier, dossier dans lui-même).
std::vector<std::wstring> FilterSources(FileOpKind kind, const std::vector<std::wstring>& sources,
                                        const std::wstring& destDir);

class FileOpManager {
public:
    // Démarre l'opération sur un thread de travail. Le résultat (FileOpResult*) est posté à
    // notify avec WM_FILEOP_DONE ; le destinataire en devient propriétaire.
    bool Start(HWND notify, FileOpRequest request);
    // À appeler par le thread UI à la réception de WM_FILEOP_DONE.
    void Finished() {
        if (running_ > 0) {
            --running_;
        }
    }
    int Running() const { return running_; }

private:
    int running_ = 0;
    std::uint64_t nextId_ = 1;
};
