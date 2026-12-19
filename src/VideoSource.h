#pragma once

#include "Animation.h"

struct IMFByteStream;

// Videos are decoded by Media Foundation, the player built into Windows.

enum class VideoState {
    Ok,
    NoPlayer,    // Media Foundation is missing ("N" editions of Windows)
    Online,      // only in the cloud: playing it would download it
    NotAllowed,  // unusual format, from the Internet
    Failed,
};

// Keeps Media Foundation started on behalf of one thread or object.
class MediaFoundation {
public:
    MediaFoundation() = default;
    ~MediaFoundation() { Stop(); }
    MediaFoundation(const MediaFoundation&) = delete;
    MediaFoundation& operator=(const MediaFoundation&) = delete;
    bool Start();
    void Stop();

private:
    bool started_ = false;
};

// Opens a video without preventing it from being renamed, moved or deleted. Can be slow (network share): call
// it from a worker thread, with Media Foundation started.
VideoState OpenVideo(const std::wstring& path, ComPtr<IMFByteStream>* stream);

// The images of a video, without the sound, one after the other and forever. Used by AnimationReader.
class VideoFrames {
public:
    VideoFrames();
    ~VideoFrames();
    // Images reduced to maxSide. False if it cannot be played, or is larger than 4K.
    bool Open(const std::wstring& path, unsigned maxSide);
    // Gives at most about 30 images per second, and skips those that are already late.
    bool Next(AnimationImage* image);

private:
    struct Data;
    std::unique_ptr<Data> data_;
};
