#pragma once

#include "Animation.h"
#include "PictureLoader.h"
#include "Theme.h"
#include "VideoPlayer.h"

class PreviewHost {
public:
    bool Create(HWND parent, HINSTANCE instance, int ctrlId);
    HWND Hwnd() const { return hwnd_; }
    void SetFont(HFONT font, HFONT iconFont);  // iconFont: nullptr if Windows has no icon font
    void SetPalette(const Palette* pal);
    void Layout();
    void ShowPath(const std::wstring& path, bool isDir);
    void Clear();
    void Suspend(bool suspend);  // nothing plays while another preview does
    void SetMaxSide(unsigned pixels) { maxSide_ = pixels; }  // pictures are reduced to this, to limit the memory
    void Destroy();
    const std::wstring& CurrentPath() const { return current_; }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

private:
    enum class Part { None, Picture, Play, Bar, Sound };

    void UnloadHandler();
    void ShowFile(const std::wstring& path, bool videoTried);
    bool TryVideo(const std::wstring& path);
    void OnVideo(WPARAM wParam, LPARAM lParam);
    void UpdateVideo();  // plays or pauses, and refreshes the position
    void PlaceVideo();
    RECT ControlsRect() const;
    RECT NoticeRect() const;  // above the controls; empty if there is nothing to say
    RECT PartRect(Part part) const;
    Part PartAt(POINT pt) const;
    void PaintControls(HDC hdc);
    void DragPosition(int x, bool exact);
    bool OnMouse(UINT msg, POINT pt);
    bool TryShellPreview(const std::wstring& path);
    bool TryImage(const std::wstring& path);
    void OnPicture(LPARAM lParam);
    bool TryText(const std::wstring& path);
    void Paint(HDC hdc, const RECT& rc);
    void ApplyHandlerVisuals();
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HWND parent_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HFONT font_ = nullptr;
    HFONT iconFont_ = nullptr;
    const Palette* pal_ = nullptr;
    IPreviewHandler* handler_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    bool opaque_ = false;
    PictureLoader pictures_;
    AnimationPlayer animation_;  // once it has started, replaces bitmap_
    VideoPlayer video_;
    bool stopped_ = false;    // by the user
    bool suspended_ = false;
    bool dragging_ = false;   // the position
    double dragged_ = 0;      // in seconds
    Part hot_ = Part::None;
    static inline bool soundOn_ = false;  // chosen by the user, for all previews until the program closes
    std::uint64_t pictureId_ = 0;
    unsigned maxSide_ = 2048;
    bool loading_ = false;
    std::wstring current_;
    std::wstring message_ = T(S::PreviewSelect);
};
