#include "RenamePlan.h"

#include <map>
#include <regex>

namespace {

std::wstring MapText(const std::wstring& s, DWORD flags) {
    if (s.empty()) {
        return s;
    }
    const int n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, flags, s.c_str(), static_cast<int>(s.size()), nullptr, 0,
                                nullptr, nullptr, 0);
    std::wstring out(static_cast<size_t>(std::max(n, 0)), L'\0');
    if (n <= 0 || LCMapStringEx(LOCALE_NAME_USER_DEFAULT, flags, s.c_str(), static_cast<int>(s.size()), out.data(), n,
                                nullptr, nullptr, 0) != n) {
        return s;
    }
    return out;
}

std::wstring ReplaceText(const std::wstring& s, const std::wstring& find, const std::wstring& with, bool matchCase) {
    std::wstring out;
    size_t at = 0;
    while (at < s.size()) {
        const int hit = FindStringOrdinal(FIND_FROMSTART, s.c_str() + at, static_cast<int>(s.size() - at), find.c_str(),
                                          static_cast<int>(find.size()), !matchCase);
        if (hit < 0) {
            break;
        }
        out.append(s, at, static_cast<size_t>(hit));
        out += with;
        at += static_cast<size_t>(hit) + find.size();
    }
    out.append(s, at, std::wstring::npos);
    return out;
}

std::wstring NumberText(std::uint64_t n, size_t digits) {
    std::wstring s = std::to_wstring(n);
    return s.size() < digits ? std::wstring(digits - s.size(), L'0') + s : s;
}

std::wstring DateText(const FILETIME& ft) {
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) {
        return {};
    }
    wchar_t buf[32]{};
    swprintf_s(buf, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

// An unknown <word> is left as it is: "<" is not valid in a name, so the entry is reported.
std::wstring Expand(const std::wstring& pattern, const std::wstring& name, std::uint64_t number, const FILETIME& date) {
    std::wstring out;
    for (size_t i = 0; i < pattern.size();) {
        const size_t end = pattern[i] == L'<' ? pattern.find(L'>', i) : std::wstring::npos;
        if (end != std::wstring::npos) {
            const std::wstring word = MapText(pattern.substr(i + 1, end - i - 1), LCMAP_LOWERCASE);
            bool known = true;
            if (word == L"name") {
                out += name;
            } else if (word == L"n") {
                out += NumberText(number, 1);
            } else if (word.size() == 3 && word.compare(0, 2, L"n:") == 0 && word[2] >= L'1' && word[2] <= L'9') {
                out += NumberText(number, static_cast<size_t>(word[2] - L'0'));
            } else if (word == L"date") {
                out += DateText(date);
            } else {
                known = false;
            }
            if (known) {
                i = end + 1;
                continue;
            }
        }
        out += pattern[i++];
    }
    return out;
}

std::wstring FolderKey(const std::wstring& path) {
    return RenameKey(StripTrailingSlash(ParentPath(path)));
}

}  // namespace

std::wstring RenameKey(const std::wstring& text) {
    std::wstring s = text;
    // Same rule as the file system: each character on its own, no linguistic equivalence.
    CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

bool BuildNewNames(std::vector<RenameEntry>& entries, const RenameRules& rules, std::wstring* error) {
    std::wregex expression;
    const bool useRegex = rules.regex && !rules.find.empty();
    if (useRegex) {
        try {
            auto flags = std::regex_constants::ECMAScript;
            if (!rules.matchCase) {
                flags |= std::regex_constants::icase;
            }
            expression.assign(rules.find, flags);
        } catch (const std::regex_error& e) {
            const std::string what = e.what();
            *error = Fmt(S::ErrRegexFmt, std::wstring(what.begin(), what.end()).c_str());
            return false;
        }
    }
    std::vector<std::wstring> names;
    std::uint64_t number = rules.start;
    for (const auto& entry : entries) {
        const std::wstring old = FileNameOf(entry.path);
        size_t dot = entry.isDir || rules.extension ? std::wstring::npos : old.find_last_of(L'.');
        if (dot == 0) {
            dot = std::wstring::npos;  // ".gitignore" has no extension
        }
        std::wstring stem = old.substr(0, dot);
        const std::wstring ext = dot == std::wstring::npos ? std::wstring() : old.substr(dot);
        if (useRegex) {
            try {
                stem = std::regex_replace(stem, expression, rules.replace);
            } catch (const std::regex_error& e) {  // too complex for this name
                const std::string what = e.what();
                *error = Fmt(S::ErrRegexFmt, std::wstring(what.begin(), what.end()).c_str());
                return false;
            }
        } else if (!rules.find.empty()) {
            stem = ReplaceText(stem, rules.find, rules.replace, rules.matchCase);
        }
        stem = Expand(rules.pattern, stem, number++, entry.modified);
        switch (rules.letters) {
        case RenameCase::Lower:
            stem = MapText(stem, LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING);
            break;
        case RenameCase::Upper:
            stem = MapText(stem, LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING);
            break;
        case RenameCase::Title:
            stem = MapText(stem, LCMAP_TITLECASE);
            break;
        default:
            break;
        }
        names.push_back(stem + ext);
        if (stem.empty() && !ext.empty()) {
            names.back().clear();  // only an extension left: reported as invalid
        }
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        entries[i].newName = std::move(names[i]);
    }
    return true;
}

void CheckNewNames(std::vector<RenameEntry>& entries, const FolderNames& existing) {
    std::unordered_map<std::wstring, int> wanted;   // final path -> number of entries
    std::unordered_set<std::wstring> leaving;       // paths that the batch frees
    auto target = [](const RenameEntry& e) { return FolderKey(e.path) + L'\\' + RenameKey(e.newName); };
    for (auto& e : entries) {
        const std::wstring old = FileNameOf(e.path);
        e.state = e.newName == old                  ? RenameState::Same
                  : !IsValidFileName(e.newName) ? RenameState::Invalid
                                                    : RenameState::Ok;
        if (e.state != RenameState::Invalid) {
            ++wanted[target(e)];
        }
        if (e.state == RenameState::Ok) {
            leaving.insert(RenameKey(StripTrailingSlash(e.path)));
        }
    }
    for (auto& e : entries) {
        if (e.state != RenameState::Ok) {
            continue;
        }
        const std::wstring path = target(e);
        if (wanted[path] > 1) {
            e.state = RenameState::Duplicate;
            continue;
        }
        const auto folder = existing.find(FolderKey(e.path));
        if (folder != existing.end() && folder->second.count(RenameKey(e.newName)) > 0 && leaving.count(path) == 0) {
            e.state = RenameState::Taken;
        }
    }
}

std::vector<std::vector<RenameStep>> PlanRenames(const std::vector<RenameTarget>& targets) {
    // The deepest folders first: renaming a folder changes the path of everything inside it.
    std::map<size_t, std::vector<size_t>, std::greater<>> byDepth;
    for (size_t i = 0; i < targets.size(); ++i) {
        const std::wstring p = StripTrailingSlash(targets[i].path);
        byDepth[static_cast<size_t>(std::count(p.begin(), p.end(), L'\\'))].push_back(i);
    }
    std::vector<std::vector<RenameStep>> groups;
    for (const auto& [depth, items] : byDepth) {
        std::unordered_map<std::wstring, size_t> holder;  // current path -> item
        for (size_t i : items) {
            holder[RenameKey(StripTrailingSlash(targets[i].path))] = i;
        }
        // Each item waits for at most one other: the one that holds the name it wants.
        auto blocker = [&](size_t i) -> std::optional<size_t> {
            const auto it = holder.find(FolderKey(targets[i].path) + L'\\' + RenameKey(targets[i].newName));
            if (it == holder.end() || it->second == i) {
                return std::nullopt;
            }
            return it->second;
        };
        std::vector<RenameStep> first;
        std::vector<RenameStep> then;
        std::vector<RenameStep> last;
        std::unordered_map<size_t, int> state;  // 1: being visited, 2: done
        for (size_t start : items) {
            std::vector<size_t> chain;
            std::optional<size_t> i = start;
            while (i && state[*i] == 0) {
                state[*i] = 1;
                chain.push_back(*i);
                i = blocker(*i);
            }
            const std::optional<size_t> cycle = i && state[*i] == 1 ? i : std::nullopt;
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                state[*it] = 2;
                if (cycle && *it == *cycle) {
                    const std::wstring temp = std::wstring(kTemporaryPrefix) + std::to_wstring(GetTickCount64()) + L"-" +
                                              std::to_wstring(*it) + L".tmp";
                    first.push_back({*it, temp, true, false});
                    last.push_back({*it, targets[*it].newName, false, true});
                } else {
                    then.push_back({*it, targets[*it].newName, false, false});
                }
            }
        }
        for (auto* group : {&first, &then, &last}) {
            if (!group->empty()) {
                groups.push_back(std::move(*group));
            }
        }
    }
    return groups;
}
