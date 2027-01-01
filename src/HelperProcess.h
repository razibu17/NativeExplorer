#pragma once

#include "Common.h"

// What the helper processes have in common: this same program, started in a hidden mode, that talks to the
// main process through pipes that only it inherits. See MenuHost.h and ArchiveHost.h.

// --- Wire format. Reading returns false for truncated or otherwise invalid data ----------------------
class WireWriter {
public:
    void U32(std::uint32_t v) { Raw(&v, sizeof(v)); }
    void U64(std::uint64_t v) { Raw(&v, sizeof(v)); }
    void Text(const std::wstring& s) {
        U32(static_cast<std::uint32_t>(s.size()));
        Raw(s.data(), s.size() * sizeof(wchar_t));
    }
    std::vector<BYTE> bytes;

private:
    void Raw(const void* p, size_t n) {
        const auto* b = static_cast<const BYTE*>(p);
        bytes.insert(bytes.end(), b, b + n);
    }
};

class WireReader {
public:
    explicit WireReader(const std::vector<BYTE>& bytes) : bytes_(bytes) {}
    bool U32(std::uint32_t* v) { return Raw(v, sizeof(*v)); }
    bool U64(std::uint64_t* v) { return Raw(v, sizeof(*v)); }
    bool Flag(bool* v);
    bool Text(std::wstring* s);
    bool AtEnd() const { return at_ == bytes_.size(); }
    size_t Used() const { return at_; }  // bytes read so far: raw data can follow

private:
    bool Raw(void* p, size_t n);
    const std::vector<BYTE>& bytes_;
    size_t at_ = 0;
};

// --- Messages: a type, then the size of the data, then the data --------------------------------------
constexpr DWORD kMaxHelperMessage = 64u << 20;
bool SendHelperMessage(HANDLE pipe, DWORD type, const void* data, size_t size);
bool SendHelperMessage(HANDLE pipe, DWORD type, const std::vector<BYTE>& data = {});
bool ReceiveHelperMessage(HANDLE pipe, DWORD* type, std::vector<BYTE>* data, DWORD maxSize = kMaxHelperMessage);

// --- Start -------------------------------------------------------------------------------------------
std::wstring ProgramPath();  // of this program; empty on failure
// A handle written in hexadecimal on the command line; null if it is not of this type (FILE_TYPE_PIPE…).
HANDLE HandleFromArg(const wchar_t* arg, DWORD fileType);
std::wstring HandleArg(HANDLE h);

// Attribute of PROC_THREAD_ATTRIBUTE_LIST; the value must live until StartHelper returns.
struct HelperAttribute {
    DWORD_PTR id = 0;
    void* value = nullptr;
    size_t size = 0;
};
// Starts exe with only these handles inherited, whatever else is inheritable in this process.
// False: see GetLastError.
bool StartHelper(const std::wstring& exe, const std::wstring& args, std::vector<HANDLE> inherited,
                 const std::vector<HelperAttribute>& attributes, DWORD flags, PROCESS_INFORMATION* pi);
