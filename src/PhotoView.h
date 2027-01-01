#pragma once

#include "Animation.h"
#include "PhotoLayout.h"
#include "Theme.h"
#include "Thumbnails.h"

#include <set>
#include <unordered_map>

// One item, as the owner describes it.
struct PhotoItem {
    std::wstring name;
    std::wstring key;        // changes with the content of the file
    bool media = false;      // picture or video: shown alone. Otherwise: a tile with icon and name
    bool isDir = false;
    bool thumbnail = false;  // ask for one
    bool cloud = false;      // not on this computer: only a thumbnail that Windows already has
    bool noPlay = false;     // inside an archive: the picture only, no animation or video
    bool dimmed = false;     // hidden file
    bool target = false;     // files are being dragged over this folder
    float ratio = 0;         // width / height, 0 = not known yet
    bool video = false;      // marked with a play sign, and its length when known
    std::uint64_t durationMs = 0;
};

// The existing list keeps the items, the selection and the keyboard focus. The view is placed over it.
class PhotoOwner {
public:
    virtual PhotoItem PhotoAt(int pane, int index) = 0;
    virtual std::wstring PhotoPath(int pane, int index) = 0;
    virtual std::wstring PhotoArchive(int pane) = 0;  // archive shown, if any: its pictures are read from it
    virtual int PhotoIcon(int pane, int index) = 0;  // in the system image list
    virtual void PhotoClicked(int pane) = 0;  // the pane becomes the active one
    virtual void PhotoOpen(int pane) = 0;     // double-click
    virtual void PhotoOpenTab(int pane, int index) = 0;
    virtual void PhotoDrag(int pane) = 0;
    virtual void PhotoZoom(int pane, int delta) = 0;
    virtual void PhotoHover(int pane, int index) = 0;
    virtual void PhotoRenamed(int pane, int index, const std::wstring& name) = 0;

protected:
    ~PhotoOwner() = default;
};

class PhotoView {
public:
    bool Create(HWND parent, HINSTANCE instance, int id, int pane, HWND list, PhotoOwner* owner, ThumbnailLoader* loader);
    HWND Hwnd() const { return hwnd_; }
    bool Shown() const { return shown_; }
    bool Editing() const { return edit_ != nullptr; }
    // Reload, but not before the end of a rename or of a selection with the mouse.
    void ReloadSoon();
    void Show(bool show);
    void SetPalette(const Palette* pal);
    void SetFont(HFONT font, int lineHeight);
    void SetRowHeight(int pixels);

    void Reset();   // another folder: back to the top
    void Reload();  // the items changed; the part displayed stays in place
    void Invalidate() { InvalidateRect(hwnd_, nullptr, FALSE); }
    void EnsureVisible(int index);
    int Hit(POINT client) const;
    RECT ItemRect(int index) const;  // client coordinates
    void EditName(int index);
    void ForgetPending();               // its requests were cancelled
    void OnThumb(ThumbResult& result);  // takes the bitmap
    bool OnKey(WPARAM key);             // movement keys received by the list
    void OnWheel(int delta);

private:
    struct Thumb {
        HBITMAP source = nullptr;  // premultiplied
        SIZE size{};
        HBITMAP scaled = nullptr;  // at the size displayed, on the background color
        SIZE scaledSize{};
        int asked = 0;             // height requested
        bool pending = false;
        bool none = false;         // Windows has no thumbnail for this file
        std::uint64_t used = 0;
    };
    enum class Mouse { None, Item, Band };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout(bool keepPlace);
    void Learn(int index, const std::wstring& key, float ratio);
    void Paint(HDC hdc, const RECT& rc, const RECT& dirty);
    void PaintItem(HDC hdc, int index, const RECT& cell, const PhotoItem& item, bool listFocused);
    void PaintAnimation(HDC hdc, const RECT& place);
    void PaintTile(HDC hdc, int index, const RECT& cell, const PhotoItem& item, const Thumb* thumb);
    void PaintName(HDC hdc, const RECT& cell, const std::wstring& name);
    void PaintVideoMark(HDC hdc, const RECT& picture, std::uint64_t durationMs);
    HBITMAP ScaledFor(HDC hdc, Thumb& thumb, SIZE size);
    Thumb& ThumbFor(int index, const PhotoItem& item, int height);
    void DropScaled(Thumb& thumb);
    void DropThumb(Thumb& thumb);
    void LimitMemory();
    void ScrollTo(int y);
    void MoveTo(int index, bool extend, bool focusOnly);
    void SelectOnly(int index);
    void ButtonDown(POINT pt, bool right, WPARAM keys);
    void ButtonUp(POINT pt, bool right);
    void MouseMove(POINT pt);
    void UpdateBand(POINT pt);
    void StopMouse();
    void SetHot(int index);
    void UpdateHot();  // after the items moved under the mouse
    void CloseEdit(bool commit);
    int PlayCandidate() const;
    void UpdatePlay();  // the picture under the mouse, or the only one selected, plays
    void StopPlay();
    int Scale(int v) const { return DpiScale(hwnd_, v); }

    HWND hwnd_ = nullptr;
    HWND list_ = nullptr;
    HWND edit_ = nullptr;
    int editIndex_ = -1;
    int pane_ = 0;
    PhotoOwner* owner_ = nullptr;
    ThumbnailLoader* loader_ = nullptr;
    const Palette* pal_ = nullptr;
    HFONT font_ = nullptr;
    int textH_ = 16;
    int rowHeight_ = 220;
    bool shown_ = false;

    PhotoLayout layout_;
    std::vector<float> ratios_;
    std::unordered_map<std::wstring, float> learned_;  // shapes seen in thumbnails
    std::wstring topKey_;  // first item displayed, to find the place again; empty at the top
    int scroll_ = 0;
    bool relayout_ = false;
    bool reload_ = false;

    std::unordered_map<std::wstring, Thumb> thumbs_;
    std::unordered_map<std::wstring, int> asked_;  // key -> index of the pending requests
    std::uint32_t epoch_ = 0;
    size_t bytes_ = 0;
    std::uint64_t clock_ = 0;

    AnimationPlayer player_;
    std::wstring playKey_;  // item that plays, or is about to; empty: none
    int playIndex_ = -1;

    int hot_ = -1;
    bool tracking_ = false;
    Mouse mouse_ = Mouse::None;
    bool rightButton_ = false;
    POINT down_{};  // content coordinates
    int downIndex_ = -1;
    bool selectOnUp_ = false;
    RECT band_{};
    std::set<int> bandItems_;
    int wheel_ = 0;
};
