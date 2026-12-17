#pragma once

#include "Common.h"

struct IFileDropHost {
    virtual ~IFileDropHost() = default;
    virtual HWND Window() const = 0;
    // Dossier de destination sous le point écran (sous-dossier survolé ou dossier du panneau).
    // Met aussi en surbrillance l'élément survolé. Chaîne vide => dépôt refusé.
    virtual std::wstring DropDirectory(int pane, POINT screenPt) = 0;
    virtual void DropLeave(int pane) = 0;
    virtual void DropCompleted(int pane) = 0;
};

// Cible de dépôt qui délègue au IDropTarget du dossier Shell visé : le Shell gère lui-même
// copier/déplacer/lien, Ctrl/Maj, le menu du clic droit, les fichiers virtuels, etc.
IDropTarget* CreateFileDropTarget(IFileDropHost* host, int pane);

// Lance un glisser depuis la liste (image de glisser fournie par la ListView).
HRESULT DoFileDragDrop(HWND sourceList, const std::vector<std::wstring>& paths, POINT screenPt, DWORD* effect);
