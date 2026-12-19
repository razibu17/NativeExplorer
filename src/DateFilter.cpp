#include "DateFilter.h"

#include <cwctype>

namespace {

struct Period {
    std::uint64_t from = 0;
    std::uint64_t to = UINT64_MAX;
};

// Midnight of a local day. The conversion is the inverse of the one in FormatFileTime.
bool DayStart(int year, int month, int day, std::uint64_t* value) {
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(year);
    st.wMonth = static_cast<WORD>(month);
    st.wDay = static_cast<WORD>(day);
    FILETIME local{};
    FILETIME utc{};
    if (!SystemTimeToFileTime(&st, &local) || !LocalFileTimeToFileTime(&local, &utc)) {  // also rejects February 30
        return false;
    }
    *value = FileTimeValue(utc);
    return true;
}

constexpr std::uint64_t kDay = 24ull * 3600 * 10000000;

bool Digits(const std::wstring& s, size_t at, size_t count, int* value) {
    if (at + count > s.size()) {
        return false;
    }
    *value = 0;
    for (size_t i = at; i < at + count; ++i) {
        if (s[i] < L'0' || s[i] > L'9') {
            return false;
        }
        *value = *value * 10 + (s[i] - L'0');
    }
    return true;
}

// A day, a month or a year.
bool ParsePeriod(const std::wstring& s, std::uint64_t today, Period* p) {
    if (s == L"today" || s == L"aujourd'hui" || s == L"aujourd’hui" || s == L"aujourdhui") {
        *p = {today, today + kDay};
        return true;
    }
    if (s == L"yesterday" || s == L"hier") {
        *p = {today - kDay, today};
        return true;
    }
    int year = 0;
    int month = 0;
    int day = 0;
    if (!Digits(s, 0, 4, &year) || year < 1602 || year > 9998) {
        return false;
    }
    if (s.size() == 4) {
        return DayStart(year, 1, 1, &p->from) && DayStart(year + 1, 1, 1, &p->to);
    }
    if (s[4] != L'-' || !Digits(s, 5, 2, &month) || month < 1 || month > 12) {
        return false;
    }
    if (s.size() == 7) {
        return DayStart(year, month, 1, &p->from) &&
               DayStart(month == 12 ? year + 1 : year, month == 12 ? 1 : month + 1, 1, &p->to);
    }
    if (s.size() != 10 || s[7] != L'-' || !Digits(s, 8, 2, &day) || !DayStart(year, month, day, &p->from)) {
        return false;
    }
    p->to = p->from + kDay;
    return true;
}

}  // namespace

bool ParseDateFilter(const std::wstring& text, const FILETIME& now, std::uint64_t* from, std::uint64_t* to) {
    std::wstring s = text;
    for (auto& c : s) {
        c = static_cast<wchar_t>(towlower(c));
    }
    FILETIME local{};
    SYSTEMTIME st{};
    std::uint64_t today = 0;
    if (!FileTimeToLocalFileTime(&now, &local) || !FileTimeToSystemTime(&local, &st) ||
        !DayStart(st.wYear, st.wMonth, st.wDay, &today)) {
        return false;
    }
    Period a;
    Period b;
    const size_t dots = s.find(L"..");
    if (dots != std::wstring::npos) {
        if (!ParsePeriod(s.substr(0, dots), today, &a) || !ParsePeriod(s.substr(dots + 2), today, &b) || a.from >= b.to) {
            return false;
        }
        *from = a.from;
        *to = b.to;
        return true;
    }
    if (!s.empty() && (s[0] == L'>' || s[0] == L'<')) {
        const bool equal = s.size() > 1 && s[1] == L'=';
        if (!ParsePeriod(s.substr(equal ? 2 : 1), today, &a)) {
            return false;
        }
        *from = s[0] == L'<' ? 0 : equal ? a.from : a.to;
        *to = s[0] == L'>' ? UINT64_MAX : equal ? a.to : a.from;
        return true;
    }
    if (s.size() >= 2 && s.size() <= 6 && (s.back() == L'd' || s.back() == L'j')) {
        int days = 0;
        if (!Digits(s, 0, s.size() - 1, &days)) {
            return false;
        }
        *from = today - static_cast<std::uint64_t>(days) * kDay;
        *to = UINT64_MAX;
        return true;
    }
    if (!ParsePeriod(s, today, &a)) {
        return false;
    }
    *from = a.from;
    *to = a.to;
    return true;
}
