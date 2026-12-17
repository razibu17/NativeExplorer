#pragma once

#include "Theme.h"

class PreviewHost {
public:
    bool Create(HWND parent, HINSTANCE instance, int ctrlId);
    HWND Hwnd() const { return hwnd_; }
    void SetFont(HFONT font);
    void SetPalette(const Palette* pal);
    void Layout();
    void ShowPath(const std::wstring& path, bool isDir);
    void Clear();
    void Destroy();
    const std::wstring& CurrentPath() const { return current_; }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

private:
    void UnloadHandler();
    bool TryShellPreview(const std::wstring& path);
    bool TryImage(const std::wstring& path);
    bool TryText(const std::wstring& path);
    void Paint(HDC hdc, const RECT& rc);
    void ApplyHandlerVisuals();
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HWND parent_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HFONT font_ = nullptr;
    const Palette* pal_ = nullptr;
    IPreviewHandler* handler_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    std::wstring current_;
    std::wstring message_ = L"Sélectionnez un fichier pour l'aperçu";
};
