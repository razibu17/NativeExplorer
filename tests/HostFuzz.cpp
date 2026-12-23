// Fuzzer for the messages of the archive reader (src/ArchiveHost.cpp): the main process must refuse invalid ones
// cleanly, since a hostile archive may have taken control of the reader.
// Not part of run-tests.ps1. From an "x64 Native Tools" prompt, in an empty folder (<src> = <repo>\src):
//   cl /std:c++20 /EHsc /utf-8 /O2 /Zi /MT /fsanitize=address /fsanitize=fuzzer /I<src> /I<repo>\third_party\7zip\CPP
//      <repo>\tests\HostFuzz.cpp <src>\HelperProcess.cpp <src>\SevenZipReader.cpp <src>\RpaArchive.cpp <src>\ShellOps.cpp
//      <src>\DateFilter.cpp <src>\Sorting.cpp <src>\MediaInfo.cpp <src>\Lang.cpp user32.lib gdi32.lib shell32.lib shlwapi.lib
//      ole32.lib oleaut32.lib uuid.lib comctl32.lib uxtheme.lib advapi32.lib mpr.lib propsys.lib windowscodecs.lib dwmapi.lib
//   HostFuzz.exe -max_total_time=60 -rss_limit_mb=2048 corpus
// If it stops making progress, look at its threads: an antivirus that hooks the process can deadlock with ASan.
#include "../src/ArchiveHost.cpp"  // for the parts that are not in the header

#include <cstdlib>

std::wstring NewArchiveTempDir() {
    return {};
}

// The first byte chooses the message.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, size_t size) {
    if (size == 0) {
        return 0;
    }
    const std::vector<BYTE> bytes(data + 1, data + size);
    if (data[0] % 3 == 0) {
        std::vector<RawEntry> entries;
        const bool valid = DecodeEntries(bytes, &entries);
        WireWriter again;
        for (const auto& e : entries) {
            if (e.path.size() > kMaxEntryText) {
                abort();
            }
            EncodeEntry(again, e);
        }
        if (valid && again.bytes != bytes) {
            abort();
        }
    } else if (data[0] % 3 == 1) {
        ArcError e;
        if (DecodeResult(bytes, &e) && !IsTypeName(e.type)) {
            abort();
        }
    } else {
        WireReader in(bytes);
        std::wstring name;
        if (in.Text(&name) && IsVolumeName(L"a.part1.rar", name) && name.find_first_of(L"\\/:") != std::wstring::npos) {
            abort();
        }
    }
    return 0;
}
