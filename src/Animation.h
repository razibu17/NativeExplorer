#pragma once

#include "Common.h"
#include "WorkQueue.h"

#include <deque>

// Animated WebP and GIF files, and videos without their sound (see VideoSource.h). The images are decoded by
// Windows, one after the other.

bool MayBeAnimated(const std::wstring& path);  // by extension: .webp or .gif
bool AnimationsEnabled();                      // "Animation effects" in the Windows settings

struct AnimationImage {
    HBITMAP bitmap = nullptr;  // premultiplied 32-bit DIB
    bool opaque = false;
    unsigned ms = 0;    // time on screen
    bool last = false;  // last image of the last repeat
};

// A GIF image only holds what changes: it is drawn over the previous ones.
class GifCanvas {
public:
    enum Disposal { Keep = 1, Clear = 2, Restore = 3 };  // what happens to an image before the next one

    void Start(int width, int height);
    // pixels: BGRA, transparent where the alpha is 0. The part outside the canvas is ignored.
    void Draw(const std::uint32_t* pixels, int x, int y, int width, int height, int disposal);
    const std::vector<std::uint32_t>& Pixels() const { return pixels_; }

private:
    int width_ = 0;
    int height_ = 0;
    std::vector<std::uint32_t> pixels_;
    std::vector<std::uint32_t> saved_;
    RECT last_{};
    int disposal_ = 0;
};

class AnimationReader {
public:
    AnimationReader();
    ~AnimationReader();
    // maxSide: the images are reduced to this. Returns false if there is nothing to play: still picture,
    // damaged or too large file. The file can be renamed or deleted while it plays.
    bool Open(const std::wstring& path, unsigned maxSide);
    void Close();
    int Count() const;
    int Repeats() const;  // 0: forever
    // After the last image, starts again if there are repeats left. False at the end or on an error.
    bool Next(AnimationImage* image);

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

// Plays an animation in a window: decodes two images ahead on a worker thread. Used by one UI thread.
class AnimationPlayer {
public:
    AnimationPlayer() = default;
    ~AnimationPlayer();
    // The window calls OnImage when it receives the message, and OnTimer for the timer.
    void Play(HWND hwnd, UINT message, UINT_PTR timer, const std::wstring& path, unsigned maxSide);
    void Pause(bool pause) { paused_ = pause; }  // stays on the current image
    void Stop();  // nothing to display any more
    void End();   // also ends the thread
    bool OnImage(LPARAM lParam);  // true: another image is to be drawn
    bool OnTimer();
    HBITMAP Bitmap() const { return current_.bitmap; }  // nullptr until the first image
    bool Opaque() const { return current_.opaque; }

private:
    struct Job {
        std::uint64_t id = 0;  // 0: close the file
        std::wstring path;     // empty: next image
        unsigned maxSide = 0;
    };
    struct Result;

    bool Advance();

    HWND hwnd_ = nullptr;
    UINT message_ = 0;
    UINT_PTR timer_ = 0;
    std::uint64_t id_ = 0;
    AnimationImage current_;
    std::deque<AnimationImage> ready_;
    int asked_ = 0;
    bool paused_ = false;
    bool late_ = false;   // the next image is displayed as soon as it arrives
    bool ended_ = false;  // nothing more to ask for
    double due_ = 0;      // end of the current image, in ms
    WorkQueue<Job> queue_;
};
