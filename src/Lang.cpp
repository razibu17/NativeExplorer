#include "Lang.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace {

struct Entry {
    const wchar_t* en;
    const wchar_t* fr;
};

const Entry kTable[] = {
#define NE_STR(id, en, fr) {en, fr},
#include "Strings.inc"
#undef NE_STR
};
static_assert(std::size(kTable) == static_cast<size_t>(S::Count), "string table out of sync");

std::atomic<int> g_lang{static_cast<int>(Lang::En)};

}  // namespace

void SetLanguage(Lang lang) {
    g_lang.store(static_cast<int>(lang));
}

Lang CurrentLang() {
    return static_cast<Lang>(g_lang.load());
}

Lang SystemLang() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH ? Lang::Fr : Lang::En;
}

Lang ResolveLang(LangSetting setting) {
    switch (setting) {
    case LangSetting::Fr:
        return Lang::Fr;
    case LangSetting::En:
        return Lang::En;
    default:
        return SystemLang();
    }
}

const wchar_t* T(S id) {
    const auto i = static_cast<size_t>(id);
    if (i >= std::size(kTable)) {
        return L"";
    }
    return CurrentLang() == Lang::Fr ? kTable[i].fr : kTable[i].en;
}

std::wstring Fmt(S id, ...) {
    va_list args;
    va_start(args, id);
    va_list copy;
    va_copy(copy, args);
    const int n = _vscwprintf(T(id), copy);
    va_end(copy);
    std::wstring out;
    if (n > 0) {
        out.resize(static_cast<size_t>(n) + 1);
        vswprintf_s(out.data(), out.size(), T(id), args);
        out.resize(static_cast<size_t>(n));
    }
    va_end(args);
    return out;
}
