#pragma once

#include "Common.h"

struct IMFByteStream;
struct IMFMediaEngineExtension;
struct IMFMediaSource;

// Media Foundation plays nothing at all when it has no decoder for the sound (Dolby, DTS…). This presents a
// video without its sound. Fails if there is no sound to remove. Can be slow: for a worker thread.
// source: to be shut down when finished; extension: gives it to the media engine, whatever the address.
bool OpenWithoutSound(IMFByteStream* stream, const std::wstring& path, ComPtr<IMFMediaSource>* source,
                      ComPtr<IMFMediaEngineExtension>* extension);
