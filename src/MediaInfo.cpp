#include "MediaInfo.h"

#include "ShellOps.h"

#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>

#pragma comment(lib, "propsys.lib")

namespace {

bool HasExtension(const std::wstring& name, const wchar_t* const* list, size_t count) {
    const wchar_t* ext = PathFindExtensionW(name.c_str());
    return *ext && std::any_of(list, list + count, [&](const wchar_t* e) { return _wcsicmp(ext + 1, e) == 0; });
}

// Formats read even for files from the Internet: the same pictures as in the preview pane, and the usual
// videos. Anything else needs a local file (see README, Security notes).
constexpr const wchar_t* kCommon[] = {L"jpg", L"jpeg", L"jpe", L"jfif", L"png",  L"gif", L"bmp",  L"webp", L"tif",
                                      L"tiff", L"ico", L"mp4", L"m4v",  L"mov",  L"avi", L"mkv",  L"webm", L"wmv",
                                      L"mpg", L"mpeg"};
// ".ts" is left out: it is mostly TypeScript.
constexpr const wchar_t* kOther[] = {L"dib", L"heic", L"heif", L"avif", L"jxl", L"jxr", L"wdp",  L"dng", L"cr2",
                                     L"cr3", L"nef",  L"arw",  L"orf",  L"rw2", L"raf", L"asf",  L"m2ts", L"mts",
                                     L"3gp", L"3g2",  L"flv",  L"vob",  L"ogv", L"mxf"};

// Music: the usual formats are read even for files from the Internet, the others need a local file.
constexpr const wchar_t* kCommonAudio[] = {L"mp3", L"m4a", L"aac", L"flac", L"wav", L"wma"};
constexpr const wchar_t* kOtherAudio[] = {L"m4b", L"ogg", L"oga", L"opus", L"aif", L"aiff", L"mka"};

constexpr const wchar_t* kVideos[] = {L"mp4", L"m4v", L"mov",  L"avi", L"mkv", L"webm", L"wmv", L"mpg", L"mpeg",
                                      L"asf", L"m2ts", L"mts", L"3gp", L"3g2", L"flv",  L"vob", L"ogv", L"mxf"};

std::uint64_t Number(IPropertyStore* store, const PROPERTYKEY& key) {
    PROPVARIANT v;
    PropVariantInit(&v);
    ULONGLONG n = 0;
    if (FAILED(store->GetValue(key, &v)) || FAILED(PropVariantToUInt64(v, &n))) {
        n = 0;
    }
    PropVariantClear(&v);
    return n;
}

}  // namespace

bool IsMediaFile(const std::wstring& name) {
    return HasExtension(name, kCommon, std::size(kCommon)) || HasExtension(name, kOther, std::size(kOther));
}

bool IsCommonMediaFile(const std::wstring& name) {
    return HasExtension(name, kCommon, std::size(kCommon));
}

bool IsVideoFile(const std::wstring& name) {
    return HasExtension(name, kVideos, std::size(kVideos));
}

bool IsAudioFile(const std::wstring& name) {
    return HasExtension(name, kCommonAudio, std::size(kCommonAudio)) || HasExtension(name, kOtherAudio, std::size(kOtherAudio));
}

bool HasMediaInfo(const std::wstring& name) {
    return IsMediaFile(name) || IsAudioFile(name);
}

MediaInfo ReadMediaInfo(const std::wstring& path) {
    MediaInfo m;
    const bool common = IsCommonMediaFile(path) || HasExtension(path, kCommonAudio, std::size(kCommonAudio));
    if (!HasMediaInfo(path) || (!common && IsFromInternetZone(path))) {
        return m;
    }
    ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(store.Put()))) || !store) {
        return m;
    }
    std::uint64_t w = Number(store.Get(), PKEY_Image_HorizontalSize);
    std::uint64_t h = Number(store.Get(), PKEY_Image_VerticalSize);
    bool turned = false;
    if (!w || !h) {  // for pictures, Windows already takes the EXIF orientation into account
        w = Number(store.Get(), PKEY_Video_FrameWidth);
        h = Number(store.Get(), PKEY_Video_FrameHeight);
        const std::uint64_t degrees = Number(store.Get(), PKEY_Video_Orientation);
        turned = degrees == 90 || degrees == 270;
        m.durationMs = Number(store.Get(), PKEY_Media_Duration) / 10000;  // stored in 100 ns units
    }
    if (w && h && w <= UINT32_MAX && h <= UINT32_MAX) {
        m.width = static_cast<std::uint32_t>(turned ? h : w);
        m.height = static_cast<std::uint32_t>(turned ? w : h);
    }
    return m;
}

std::wstring FormatDimensions(const MediaInfo& info) {
    if (!info.width || !info.height) {
        return {};
    }
    return std::to_wstring(info.width) + L" × " + std::to_wstring(info.height);
}

std::wstring FormatDuration(const MediaInfo& info) {
    return info.durationMs ? FormatSeconds(std::max<std::uint64_t>(1, (info.durationMs + 500) / 1000)) : std::wstring();
}

std::wstring FormatSeconds(unsigned long long s) {
    wchar_t buf[48];
    if (s >= 3600) {
        swprintf_s(buf, L"%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
    } else {
        swprintf_s(buf, L"%llu:%02llu", s / 60, s % 60);
    }
    return buf;
}

int CompareDimensions(const MediaInfo& a, const MediaInfo& b) {
    const std::uint64_t pa = static_cast<std::uint64_t>(a.width) * a.height;
    const std::uint64_t pb = static_cast<std::uint64_t>(b.width) * b.height;
    if (pa != pb) {
        return pa < pb ? -1 : 1;
    }
    return (a.width > b.width) - (a.width < b.width);
}

int CompareDuration(const MediaInfo& a, const MediaInfo& b) {
    return (a.durationMs > b.durationMs) - (a.durationMs < b.durationMs);
}
