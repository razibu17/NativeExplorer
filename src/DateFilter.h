#pragma once

#include "Common.h"

// Value of the "date:" search option -> dates from *from (included) to *to (excluded), as FILETIME values:
//   today, yesterday (or aujourd'hui, hier), 7d (or 7j: since midnight, 7 days ago),
//   2026, 2026-12, 2026-12-19, a range with "..", and >, >=, <, <= before a date or a word.
// The days are those of the Date modified column. now: current time (UTC).
bool ParseDateFilter(const std::wstring& text, const FILETIME& now, std::uint64_t* from, std::uint64_t* to);

inline std::uint64_t FileTimeValue(const FILETIME& t) {
    return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}
