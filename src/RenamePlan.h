#pragma once

#include "Common.h"

#include <optional>
#include <unordered_map>
#include <unordered_set>

// Batch rename: computes the new names and the order of the operations. Nothing here touches the disk.

enum class RenameCase { Keep = 0, Lower = 1, Upper = 2, Title = 3 };

struct RenameRules {
    std::wstring find;
    std::wstring replace;
    bool regex = false;
    bool matchCase = false;
    // <name>: name after "find and replace"; <n>: number; <n:3>: number with at least 3 digits;
    // <date>: date modified (2026-12-31).
    std::wstring pattern = L"<name>";
    std::uint64_t start = 1;
    RenameCase letters = RenameCase::Keep;
    bool extension = false;  // the rules also apply to the extension
};

enum class RenameState { Same, Ok, Invalid, Duplicate, Taken };

struct RenameEntry {
    std::wstring path;
    bool isDir = false;
    FILETIME modified{};
    std::wstring newName;
    RenameState state = RenameState::Same;
};

// Names that already exist, by folder. Both are compared ignoring case: see RenameKey.
using FolderNames = std::unordered_map<std::wstring, std::unordered_set<std::wstring>>;
std::wstring RenameKey(const std::wstring& text);

// Returns false, with the reason, if the regular expression is invalid (the entries are then unchanged).
bool BuildNewNames(std::vector<RenameEntry>& entries, const RenameRules& rules, std::wstring* error);
void CheckNewNames(std::vector<RenameEntry>& entries, const FolderNames& existing);

inline constexpr wchar_t kTemporaryPrefix[] = L"~ne-rename-";

struct RenameTarget {
    std::wstring path;
    std::wstring newName;
};
struct RenameStep {
    size_t item = 0;       // index in the targets
    std::wstring newName;  // a temporary name if it must make room first
    bool temporary = false;
    bool fromTemporary = false;
};
// Steps in a valid order: content before its folder, a name is freed before it is reused, and cycles
// (a -> b, b -> a) go through a temporary name. Steps of the same group can be handed over together.
std::vector<std::vector<RenameStep>> PlanRenames(const std::vector<RenameTarget>& targets);
