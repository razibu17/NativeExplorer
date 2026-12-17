#pragma once

#include "Common.h"

struct ThumbRequest {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring path;
    std::wstring key;
    int size = 0;
    bool cacheOnly = false;  // fichiers cloud non présents localement : pas de téléchargement
};

// Résultat posté avec WM_THUMB_DONE (lParam). Le destinataire libère l'objet et le bitmap.
struct ThumbResult {
    int pane = 0;
    std::uint32_t epoch = 0;
    std::wstring key;
    HBITMAP bitmap = nullptr;  // DIB 32 bits prémultipliée size x size, ou nullptr si pas de vignette
    bool dropped = false;      // requête abandonnée (file pleine) : à redemander plus tard
};

// Génère les vignettes sur un thread dédié. Les extracteurs de vignettes du Shell
// s'exécutent isolés hors processus (comportement par défaut de Windows).
class ThumbnailLoader {
public:
    ThumbnailLoader();
    ~ThumbnailLoader();
    ThumbnailLoader(const ThumbnailLoader&) = delete;
    ThumbnailLoader& operator=(const ThumbnailLoader&) = delete;

    bool Start(HWND notify);
    void Stop();
    void Request(ThumbRequest request);
    void Cancel(int pane);

private:
    struct State;
    std::shared_ptr<State> state_;
    HANDLE thread_ = nullptr;
};
