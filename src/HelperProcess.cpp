#include "HelperProcess.h"

bool WireReader::Raw(void* p, size_t n) {
    if (n > bytes_.size() - at_) {
        return false;
    }
    if (n > 0) {
        memcpy(p, bytes_.data() + at_, n);
    }
    at_ += n;
    return true;
}

bool WireReader::Flag(bool* v) {
    std::uint32_t n = 0;
    if (!U32(&n) || n > 1) {
        return false;
    }
    *v = n == 1;
    return true;
}

bool WireReader::Text(std::wstring* s) {
    std::uint32_t n = 0;
    if (!U32(&n) || n > (bytes_.size() - at_) / sizeof(wchar_t)) {
        return false;
    }
    s->resize(n);
    return Raw(s->data(), n * sizeof(wchar_t));
}

static bool ReadAll(HANDLE pipe, void* p, DWORD n) {
    auto* b = static_cast<BYTE*>(p);
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe, b, n, &got, nullptr) || got == 0) {
            return false;
        }
        b += got;
        n -= got;
    }
    return true;
}

static bool WriteAll(HANDLE pipe, const void* p, DWORD n) {
    const auto* b = static_cast<const BYTE*>(p);
    while (n > 0) {
        DWORD put = 0;
        if (!WriteFile(pipe, b, n, &put, nullptr) || put == 0) {
            return false;
        }
        b += put;
        n -= put;
    }
    return true;
}

bool SendHelperMessage(HANDLE pipe, DWORD type, const void* data, size_t size) {
    if (size > kMaxHelperMessage) {
        return false;
    }
    const DWORD head[2] = {type, static_cast<DWORD>(size)};
    return WriteAll(pipe, head, sizeof(head)) && WriteAll(pipe, data, head[1]);
}

bool SendHelperMessage(HANDLE pipe, DWORD type, const std::vector<BYTE>& data) {
    return SendHelperMessage(pipe, type, data.data(), data.size());
}

bool ReceiveHelperMessage(HANDLE pipe, DWORD* type, std::vector<BYTE>* data, DWORD maxSize) {
    DWORD head[2]{};
    if (!ReadAll(pipe, head, sizeof(head)) || head[1] > maxSize) {
        return false;
    }
    *type = head[0];
    data->resize(head[1]);
    return ReadAll(pipe, data->data(), head[1]);
}

std::wstring ProgramPath() {
    wchar_t exe[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    return n == 0 || n >= std::size(exe) ? std::wstring() : std::wstring(exe);
}

HANDLE HandleFromArg(const wchar_t* arg, DWORD fileType) {
    const HANDLE h = reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(_wcstoui64(arg, nullptr, 16)));
    return h && GetFileType(h) == fileType ? h : nullptr;
}

std::wstring HandleArg(HANDLE h) {
    wchar_t text[24]{};
    swprintf_s(text, L"%llx", static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(h)));
    return text;
}

bool StartHelper(const std::wstring& exe, const std::wstring& args, std::vector<HANDLE> inherited,
                 const std::vector<HelperAttribute>& attributes, DWORD flags, PROCESS_INFORMATION* pi) {
    const DWORD count = static_cast<DWORD>(attributes.size() + 1);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, count, 0, &size);
    std::vector<BYTE> buffer(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    if (!InitializeProcThreadAttributeList(list, count, 0, &size)) {
        return false;
    }
    bool ok = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                        inherited.size() * sizeof(HANDLE), nullptr, nullptr) != FALSE;
    for (const auto& a : attributes) {
        ok = ok && UpdateProcThreadAttribute(list, 0, a.id, a.value, a.size, nullptr, nullptr);
    }
    if (ok) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
        si.lpAttributeList = list;
        std::wstring command = L"\"" + exe + L"\" " + args;
        // Started in the Windows folder, so that it does not keep the current folder in use.
        wchar_t windows[MAX_PATH]{};
        GetWindowsDirectoryW(windows, MAX_PATH);
        ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | flags,
                            nullptr, windows, &si.StartupInfo, pi) != FALSE;
    }
    const DWORD error = GetLastError();
    DeleteProcThreadAttributeList(list);
    SetLastError(error);
    return ok;
}
