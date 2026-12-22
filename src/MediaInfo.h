#pragma once

#include "Common.h"

// Size and length of a picture, video or music file. 0 = unknown.
struct MediaInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t durationMs = 0;
};

// True if the extension is one of the picture or video formats the media columns apply to.
bool IsMediaFile(const std::wstring& name);
// The usual formats among them: also read when the file comes from the Internet.
bool IsCommonMediaFile(const std::wstring& name);
bool IsVideoFile(const std::wstring& name);
// Music formats: only their length is shown (they are not pictures for the Photos view).
bool IsAudioFile(const std::wstring& name);
// Pictures, videos and music: the files ReadMediaInfo reads.
bool HasMediaInfo(const std::wstring& name);

// Reads the values through the Windows property system. Can be slow: call it from a worker thread with COM.
MediaInfo ReadMediaInfo(const std::wstring& path);

std::wstring FormatDimensions(const MediaInfo& info);  // "1920 × 1080", or empty
std::wstring FormatDuration(const MediaInfo& info);    // "4:05" or "1:02:45", or empty

std::wstring FormatSeconds(unsigned long long seconds);  // "0:07"

// Orders for the two columns: < 0, 0 or > 0. The caller puts files without a value last.
int CompareDimensions(const MediaInfo& a, const MediaInfo& b);
int CompareDuration(const MediaInfo& a, const MediaInfo& b);
