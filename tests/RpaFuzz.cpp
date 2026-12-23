// Fuzzer for the reader of Ren'Py archives (src/RpaArchive.cpp): random data must be refused cleanly.
// Not part of run-tests.ps1. From an "x64 Native Tools" prompt, in an empty folder:
//   cl /std:c++20 /EHsc /utf-8 /O2 /Zi /MT /fsanitize=address /fsanitize=fuzzer /I<repo>\src <repo>\tests\RpaFuzz.cpp shell32.lib
//   RpaFuzz.exe -max_total_time=60 -rss_limit_mb=2048 corpus
#include "../src/RpaArchive.cpp"  // for the parts that are not in the header

#include <cstdlib>

// The first byte chooses the part: zlib, or the index with several keys.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, size_t size) {
    if (size == 0) {
        return 0;
    }
    const std::string in(reinterpret_cast<const char*>(data) + 1, size - 1);
    if (data[0] & 1) {
        std::string out;
        constexpr size_t kMax = 100000;
        InflateZlib(in, kMax, &out);
        if (out.size() > kMax) {
            abort();
        }
        return 0;
    }
    constexpr std::uint64_t kFileSize = 100000;
    Pickle pickle(in);
    Pickle::Ref root = 0;
    std::vector<RpaEntry> entries;
    if (pickle.Load(&root) && Interpret(pickle, root, data[0] & 2 ? 0x42424242 : 0, kFileSize, &entries)) {
        for (const auto& e : entries) {
            for (const auto& s : e.segments) {
                if (s.offset > kFileSize || s.length > kFileSize - s.offset) {
                    abort();
                }
            }
        }
    }
    return 0;
}
