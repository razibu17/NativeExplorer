#pragma once

#include "Common.h"

// Column ids (also the sort criteria). The display order is kColumns in ExplorerWindow.cpp.
inline constexpr int kColName = 0;
inline constexpr int kColDate = 1;
inline constexpr int kColType = 2;
inline constexpr int kColSize = 3;
inline constexpr int kColLocation = 4;
inline constexpr int kColDimensions = 5;
inline constexpr int kColDuration = 6;
inline constexpr int kColCreated = 7;
inline constexpr int kColAttributes = 8;

// Bytes whose order is the order of the names in Explorer ("file2" before "file10", any case):
// the same as StrCmpLogicalW, but comparing two keys is much faster than comparing two names.
std::string NameSortKey(const std::wstring& name);
void FillSortKeys(std::vector<FileItem>& items);  // the missing ones only

// Folders first whatever the direction, then the column, then the name. Needs the sort keys.
void SortRows(std::vector<const FileItem*>& rows, int column, bool ascending);

// "RHS…", like the Attributes column of Explorer.
std::wstring FormatAttributes(DWORD attributes);

// True if a refresh brought nothing new: same files, same dates, sizes and attributes, in the same order.
bool SameListing(const std::vector<FileItem>& a, const std::vector<FileItem>& b);
