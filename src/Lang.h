#pragma once

// User interface language. Only the GUI is translated: English is the reference language,
// French is available as a translation. The strings themselves are in Strings.inc.

#include <string>

enum class Lang { En = 0, Fr = 1 };

// Language setting as stored in the registry ("Language" value).
enum class LangSetting { Auto = 0, Fr = 1, En = 2 };

enum class S : int {
#define NE_STR(id, en, fr) id,
#include "Strings.inc"
#undef NE_STR
    Count
};

void SetLanguage(Lang lang);
Lang CurrentLang();
// French when the Windows display language is French, English otherwise.
Lang SystemLang();
Lang ResolveLang(LangSetting setting);

// Text of a string in the current language. Thread-safe (worker threads build messages too).
const wchar_t* T(S id);
// swprintf-style formatting of a string from the table.
std::wstring Fmt(S id, ...);
