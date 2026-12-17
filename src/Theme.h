#pragma once

#include "Common.h"

enum class ThemeMode { System = 0, Light = 1, Dark = 2 };

struct Palette {
    bool dark = false;
    COLORREF window;      // fond des listes / arbre
    COLORREF chrome;      // fond de la fenêtre (barre d'outils, onglets inactifs, statut)
    COLORREF text;
    COLORREF subtext;
    COLORREF border;
    COLORREF hover;
    COLORREF pressed;
    COLORREF accent;
    COLORREF accentText;
    COLORREF edit;        // fond des zones de saisie
};

namespace theme {

void Init();                              // charge les API de mode sombre (si disponibles)
bool SystemPrefersDark();
bool Resolve(ThemeMode mode);             // true => sombre
const Palette& Get(bool dark);

void SetAppDark(bool dark);               // menus contextuels / popups
void AllowDarkForWindow(HWND hwnd, bool dark);
void ApplyTitleBar(HWND hwnd, bool dark);
void ApplyControl(HWND ctrl, bool dark, const wchar_t* lightClass, const wchar_t* darkClass);

// Dessine la barre de menus en sombre (messages UAH non documentés). Retourne true si traité.
bool HandleMenuBar(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, const Palette& pal, HFONT font,
                   LRESULT* result);

// Cache de pinceaux pleins (pas besoin de les libérer).
HBRUSH Brush(COLORREF color);

}  // namespace theme
