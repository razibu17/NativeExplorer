#pragma once

#include "VideoSource.h"

struct IMFMediaEngineEx;

// Plays a video with its sound, in a child window of its own. Used by one UI thread; the files are opened
// and closed on a worker thread.
class VideoPlayer {
public:
    enum class Change { None, Ready, Failed, Other };

    VideoPlayer();
    ~VideoPlayer();
    // The parent calls OnMessage when it receives the message.
    // withoutSound: leaves it out at once, instead of only when Windows cannot decode it (for the tests).
    bool Open(HWND parent, HINSTANCE instance, UINT message, const std::wstring& path, bool withoutSound = false);
    void Close();
    void End();  // also ends the thread
    Change OnMessage(WPARAM wParam, LPARAM lParam);

    bool Active() const { return window_ != nullptr; }  // opening, or open
    bool Ready() const { return ready_; }               // size and length known, can play
    bool NoSound() const { return silent_; }            // Windows cannot decode the sound: plays without it
    VideoState State() const { return state_; }         // why it failed
    SIZE Size() const { return size_; }                 // natural size, upright
    void Place(const RECT& place, COLORREF background);

    void Play(bool play);
    void Mute(bool mute);
    bool Muted() const;
    double Length() const { return length_; }  // in seconds; 0: unknown
    double Position() const;
    void Seek(double seconds, bool exact);

private:
    struct Job {
        std::uint64_t id = 0;
        std::wstring path;  // empty: only closes the previous video
        HWND window = nullptr;
        bool silent = false;  // leaves the sound out
    };
    struct Shared;

    bool Start(bool silent);

    HWND parent_ = nullptr;
    HWND window_ = nullptr;
    HINSTANCE instance_ = nullptr;
    std::wstring path_;
    bool silent_ = false;
    std::uint64_t id_ = 0;
    ComPtr<IMFMediaEngineEx> engine_;
    std::shared_ptr<Shared> shared_;
    bool ready_ = false;
    bool playing_ = false;
    VideoState state_ = VideoState::Ok;
    SIZE size_{};
    double length_ = 0;
    double wanted_ = -1;  // place to go to once the current move is finished
    bool exact_ = false;
    WorkQueue<Job> queue_;
};
