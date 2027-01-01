# Native Explorer

**Version 0.7.2**

A fast, native file manager for Windows that partly replaces Windows Explorer.
It is written in plain Win32 / C++20 with no framework and no runtime dependencies. If 7-Zip, WinRAR or Notepad++ is installed, it can use them.
The user interface is available in **English (US)** and **French**; see [Language](#language).

![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-blue)
![Language](https://img.shields.io/badge/C%2B%2B-20-blue)

---

## Contents

1. [Download](#download)
2. [Features](#features)
3. [File operations and data safety](#file-operations-and-data-safety)
4. [Drive selector](#drive-selector)
5. [Search and filter syntax](#search-and-filter-syntax)
6. [Undo (Ctrl+Z)](#undo-ctrlz)
7. [Folder sizes and free space](#folder-sizes-and-free-space)
8. [Archives](#archives)
   - [Compare and synchronize folders](#compare-and-synchronize-folders)
9. [Language](#language)
10. [Keyboard shortcuts](#keyboard-shortcuts)
11. [Building](#building)
12. [Running](#running)
13. [Tests](#tests)
14. [Project structure](#project-structure)
15. [Settings](#settings)
16. [Security notes](#security-notes)
17. [Known limitations and roadmap](#known-limitations-and-roadmap)
18. [Releasing](#releasing)
19. [License](#license)

---

## Download

Ready-to-run builds are on the repository's **Releases** page. Each release has:
- `NativeExplorer-vX.Y-x64.exe`: the application (single file, no installer);
- `NativeExplorer-vX.Y-x64.zip`: the same executable with `LICENSE.txt`, `README.md` and `THIRD-PARTY-NOTICES.md`;
- `SHA256SUMS.txt` and `SHA512SUMS.txt`: checksums of both files, also listed in the release notes.

They are built by GitHub Actions from the tagged source (see [Releasing](#releasing)). To check a download in PowerShell:

```powershell
Get-FileHash .\NativeExplorer-v0.7.2-x64.exe -Algorithm SHA256   # compare with SHA256SUMS.txt
Get-FileHash .\NativeExplorer-v0.7.2-x64.exe -Algorithm SHA512   # compare with SHA512SUMS.txt
```

The executable is not code-signed, so Windows SmartScreen may warn on first start. The checksums prove that the file is the one GitHub built, not who published it.

---

## Features

| Area | What you get |
|---|---|
| **Tabs** | Up to 32 tabs per pane. Tabs are restored at the next start. Middle-click a folder to open it in a new tab. Ctrl+Shift+T reopens the last closed tabs (up to 20 of the session), with their history. |
| **Dual pane** | Two independent panes (F9), each with its own tabs and drive selector. F6 / Shift+F6 copy or move to the other pane. Swap panes, open the same folder in the other pane, [compare and synchronize folders](#compare-and-synchronize-folders). |
| **Drive selector** | A dropdown at the left of each pane's tab row lists every drive with its icon, label and free space. Alt+F1 / Alt+F2 open it. |
| **Folder tree** | Favorites and "This PC". Right-click a folder and choose *Add to favorites* to pin it below the personal folders; right-click a pinned folder to move or remove it. One that is not available (network, USB drive) stays in the list. The tree follows the current folder and updates when a USB drive is plugged in or removed. Folders created, renamed, moved or deleted, here or by another program, appear or disappear in the tree, whose open branches stay open. Drag files onto a folder of the tree to move or copy them there; hovering a closed folder opens it, and the tree scrolls near its edges. |
| **Type to select** | In the list and the Photos view, type the first letters of a name to select it. Type the same letter again for the next name that starts with it. |
| **Views** | Photos; extra large (256 px), large (192 px), medium (96 px) and small icons (32 px), all with thumbnails; list; details. Ctrl+mouse wheel changes the size in steps, then the view. Folders show the first pictures they contain (local drives only). |
| **Photos view** | Ctrl+Shift+0. Pictures and videos side by side in rows, in their own shape and never cropped, in the order of the list. Ctrl+mouse wheel changes their height. Videos carry a play sign and their length in the top left corner. Folders and other files appear as tiles. Selection, copy, rename, drag and drop and the context menu work as in the other views. |
| **View per folder** | The view, sort order and optional columns you choose are remembered for that folder only (the 500 most recent ones). *View → Use this view for all folders*, *Forget folder views*, or turn off *Remember the view of each folder*. |
| **Address bar** | Click a parent folder to open it, or the arrow after it to list its subfolders. Click the empty part, or press Ctrl+L, to type a path. The button at the right lists the last 20 folders, and can clear them. |
| **Large preview** | Space shows the selected file in a large window; the arrow keys go to the next one, Space or Esc closes it. Photos are shown the right way up. |
| **Animated WebP and GIF** | They play in the preview pane, in the large preview, and in the Photos view for the picture under the mouse or the selected one. The file is not locked while it plays. Nothing plays if *Animation effects* are turned off in the Windows settings. WebP needs the free *WebP Image Extensions* of the Microsoft Store, already present on most computers. |
| **Videos** | They play in the preview pane and in the large preview, without the sound at first, with play/pause (or a click on the picture), position, time and sound. The sound stays on or off, as you chose, until the program closes. In the Photos view, the video under the mouse or the selected one plays without sound. The file can be renamed, moved or deleted while it plays. Only one preview plays at a time, and nothing plays in a hidden or minimized window. If *Animation effects* are turned off in the Windows settings, a video starts only when you ask. |
| **Batch rename** | F2 with several items selected: find and replace (with regular expressions if needed), name pattern with `<name>`, `<n>`, `<n:3>` and `<date>`, upper or lower case. The new names are shown before anything changes, and conflicts are marked. One Ctrl+Z undoes the whole batch. |
| **Media columns** | *Dimensions* (pictures and videos) and *Length* (videos and music: MP3, M4A, AAC, FLAC, WAV, WMA, Ogg, Opus…) in the details view, with sorting. They appear when the folder contains such files (a folder of music gets *Length* only); right-click the column headers to always or never show them. A music format shows its length when Windows can read it. |
| **More columns** | *Date created* and *Attributes* (R read-only, H hidden, S system, A archive, C compressed, E encrypted, L link, O offline), with sorting. Off by default: right-click the column headers. |
| **Scripts** | Opening a `.bat`, `.cmd` or `.ps1` file runs it in its own folder, in a console that **stays open** so that its messages can be read. See [Security notes](#security-notes). |
| **Missing folders** | When the current folder is deleted, or its drive removed, the tab opens the nearest existing parent (or the home folder). Back returns to it once it exists again. |
| **Preview pane** | Alt+P. Shows images, text and source files, plus the Shell preview handlers (PDF, Office…), which run **out of process**. |
| **Search** | Live filter of the current folder, or recursive search in the background. Wildcards, `;`-separated lists, **regular expressions**, `file:` / `dir:` prefixes, `ext:`, `size:` and `date:` filters. |
| **Background navigation** | Opening a folder, Back/Forward, restored tabs, shortcuts and the tree are checked and loaded on background threads. An unreachable network share never freezes the window. |
| **Fast lists** | The names appear at once; the icons of programs and shortcuts, and the thumbnails, follow in the background for the rows on screen. A refresh that finds nothing new leaves the list alone. On solid-state drives, a recursive search reads several folders at the same time. |
| **Background file operations** | Copy, move, delete and paste never freeze the window. They use Windows' own progress and conflict dialogs. |
| **Delete** | Del moves to the **Recycle Bin**, with Windows' confirmation if it is enabled. Shift+Del deletes permanently. |
| **Undo** | Ctrl+Z undoes the last copy, move, rename, Recycle Bin deletion, extraction or compression. |
| **Archives** | With 7-Zip installed, `.zip`, `.7z`, `.rar`, `.gz`, `.tgz` and `.tar` files open like folders. Extract all or part of them, create `.zip` and `.7z`. Commands of 7-Zip and WinRAR are offered too. Ren'Py archives (`.rpa`) open and extract without 7-Zip. See [Archives](#archives). |
| **Edit** | *Edit with Notepad++* and *Edit with Notepad* in the context menu. F4 uses Notepad++ when it is installed, otherwise Notepad. |
| **File hashes** | SHA-256 and SHA-512 of one or more files, computed in the background in a separate window (*SHA-256 / SHA-512…* in the context menu). Results can be copied in `sha256sum` format. |
| **Folder sizes** | Computed on demand in the background (Ctrl+Shift+S, or "Calculate size" in the context menu). |
| **Free space** | Shown in the status bar for the current drive, and in the drive dropdown. |
| **Shell integration** | The full Windows context menu ("Send to", "New", shell extensions…), in a separate process so that a faulty extension cannot freeze or close the window, drag and drop with other applications, Properties, Explorer command-line syntax (`/select,`, `/e,`, `/root,`). |
| **Themes** | System, light or dark, including a dark menu bar, dark scroll bars and dark list headers. |
| **Text size** | 90 to 175% of the Windows text size, applied instantly (**Aa** button of the toolbar, *View → Text size*, Ctrl+Plus, Ctrl+Minus, Ctrl+0). Menus and Windows dialogs keep the Windows size. |
| **Language** | English (US) or French. Follows the Windows display language by default; *View → Language* switches it instantly, without a restart. |
| **Help** | The **?** menu at the top right lists keyboard shortcuts, search syntax, an About box and the version number. F1 shows the shortcuts. |

---

## File operations and data safety

All copy, move, delete and paste operations go through `IFileOperation`, the same copy engine as Windows Explorer. Since this version they run **on a background thread** (`src/FileOps.cpp`):

- **The window stays responsive.** While files are copied or moved you can keep browsing, searching, switching tabs or starting other operations. The status bar shows "N operations in progress".
- **You still get Windows' standard dialogs** for progress, pause, cancel, name conflicts (replace / skip / keep both) and elevation.
- **Nothing is ever overwritten silently.** `FOF_NOCONFIRMATION` is never used, so conflicts always go to you.
- **Operations are never cut short.**
  - Closing the window while an operation is running asks whether to close it *when the operations finish*. If you say yes, the window hides and the process exits only after the last operation completes. Killing a copy halfway would leave partial files.
  - While an operation runs, the app registers a shutdown block reason, so Windows warns you before logging off or shutting down.
- **Cut/paste is safe.** After a cut/paste the clipboard is cleared **only if it still holds the same content**. If you copied something else during a long move, it is not wiped.
- **Search results across folders.** A context menu on results from several folders shows Native Explorer's own menu (Open, Cut, Copy, Delete, Copy path, Properties), which acts on **all** selected items. The Windows menu can only handle items from one folder and would silently act on a subset.
- **Context-menu actions behave like the shortcuts.** "Copy", "Cut", "Paste" and "Delete" from the Windows context menu go through the same background, undoable code path as the keyboard shortcuts.
- **Drag and drop** is handed to the Windows Shell drop target, which also copies on its own thread and implements the "optimized move" protocol correctly.
- **Navigation never freezes the window.** Every path is checked on a background thread before the window changes. That covers the folder you open, the address bar, Back/Forward, restored tabs, `.lnk` shortcuts and drive roots. Expanding a node in the tree also loads its subfolders in the background, with "Loading…" shown meanwhile. An unreachable server takes about 20 seconds to time out, and during that time you can keep working. When the check finishes, a missing folder shows a message in the status bar, and a restored tab whose folder has gone is closed.
- **No "Insert a disk" popups.** The process runs with `SEM_FAILCRITICALERRORS`, so touching an empty card reader or DVD drive simply fails instead of showing a system dialog.

---

## Drive selector

Each pane has a drive dropdown at the left of its tab row.

- **Closed**, it shows the icon and letter of the drive the pane is currently on. On a UNC path (`\\server\share`) it shows `\\`.
- **Open**, it lists every drive: icon, label (`Windows (C:)`, `\\nas\photo (W:)`) and free space (`285.20 GB free of 476.00 GB`). A drive without media shows "no media".
- **Picking a drive** opens its root in that pane.
  - With the dropdown closed, the arrow keys also work; navigation waits 300 ms so you can scroll through several drives.
  - A drive that is not ready shows a status-bar message instead of an error dialog.
- **Network drives are never queried for free space or icons.** An unreachable server would otherwise freeze the list.
- **The list refreshes** when the dropdown opens, which catches newly mapped network drives, and automatically when a USB stick or memory card is plugged in or removed. The tree's "This PC" node updates at the same time.
- **Keyboard:** Alt+F1 opens the left pane's dropdown and Alt+F2 the right pane's. Alt+F2 switches dual-pane mode on if needed.

---

## Search and filter syntax

The search box (Ctrl+F) filters the current folder as you type.
- With **"Subfolders"** turned on (Ctrl+Shift+F), the search walks the whole tree below the current folder in the background. It shows up to 50,000 results, with a "Folder" column, and never follows junctions or symbolic links.
- Esc stops a running search, then clears the box.

### Normal mode (wildcards)

| Query | Matches |
|---|---|
| `report` | names *containing* "report". A query without wildcards is treated as `*report*`. |
| `*.pdf` | names ending in `.pdf` |
| `photo??.jpg` | `?` matches exactly one character |
| `*.jpg;*.png;*.heic` | any of several patterns, separated by `;` |

Matching is case-insensitive.

### Files only / folders only

Start the query with a type prefix. It works in both normal and regex mode, in the folder filter and in the recursive search.

| Query | Matches |
|---|---|
| `file:report` | **files** whose name contains "report" (folders are excluded) |
| `dir:photo*` | **folders** whose name starts with "photo" |
| `dir:` | every folder (`file:` alone: every file) |
| `file:*.jpg;*.png` | the prefix applies to the whole `;` list |
| `file:\.(mp4\|mkv)$` | in regex mode: video files only |

The French aliases `fichier:` and `dossier:` work too. Prefixes are case-insensitive, and spaces after the colon are ignored.

### Extension, size and date

These options can go **anywhere** in the query, separated by spaces. You can combine them with each other, with a name pattern and with `file:`. `ext:` and `size:` keep only files; `date:` also finds folders.

| Option | Matches |
|---|---|
| `ext:pdf` | files with the `.pdf` extension (case-insensitive) |
| `ext:jpg,png,heic` | any of several extensions (`,` or `;`; `.jpg` and `*.jpg` are accepted too) |
| `size:>100MB` | larger than 100 MB. Also `<`, `>=`, `<=` |
| `size:1MB-1GB` | between 1 MB and 1 GB (inclusive) |
| `size:5MB` | from 5 MB up to, but not including, 6 MB. A value in bytes (`size:512`) is exact |
| `size:empty` | empty files (0 bytes) |
| `date:today`, `date:yesterday` | modified today, yesterday |
| `date:7d` | modified in the last 7 days (since midnight, 7 days ago) |
| `date:2026`, `date:2026-12`, `date:2026-12-19` | modified in that year, month or day |
| `date:2026-12-01..2026-12-15` | between two dates, both included (days, months, years or words) |
| `date:>2026-01-31` | after that day. Also `<`, `>=`, `<=` |

- **French aliases:** `taille:` works as well as `size:`, and `vide` as well as `empty`. Dates accept `aujourd'hui`, `hier` and `7j`.
- **Units:** `B`, `KB`, `MB`, `GB`, `TB`, or the French `o`/`Ko`/`Mo`/`Go`/`To`, with `k`/`m`/`g`/`t` as short forms. They are case-insensitive and base 1024, like the Size column. Decimals can use a point or a comma (`size:>1.5GB`).
- **Errors:** an invalid value is reported in the status bar.

**Examples**
- `report ext:pdf size:>1MB`: PDFs whose name contains "report" and that are larger than 1 MB
- `dir: date:today`: folders changed today
- `ext:mp4,mkv size:>1GB`: videos larger than 1 GB (with "Subfolders", across the whole tree)
- `rapport ext:pdf taille:>1Mo`: the same kind of query with the French aliases
- `^IMG_ ext:jpg` in regex mode: JPEG files whose name starts with "IMG_"

### Regex mode

Turn it on with the **`.*`** button next to "Subfolders", or with Ctrl+Shift+R. The setting is remembered.
- Patterns are ECMAScript regular expressions (the `std::wregex` dialect), **case-insensitive**, searched *anywhere* in the file name. Use `^` and `$` to anchor them.

| Regex | Matches |
|---|---|
| `^IMG_\d{4}\.jpe?g$` | `IMG_0001.jpg`, `img_1234.jpeg` |
| `\.(mp4\|mkv\|avi)$` | video files |
| `^(?!.*\.tmp$)` | everything **except** `.tmp` files |
| `\d{4}-\d{2}-\d{2}` | names containing a date such as `2026-12-17` |
| `^[^.]+$` | names without an extension |

- An invalid regex is reported in the status bar (for example "Invalid regular expression: …"), and no search is started.
- Search tabs show regex queries as `🔍 /pattern/`.

---

## Undo (Ctrl+Z)

The last 20 operations can be undone. The *Edit* menu shows what Ctrl+Z will undo, for example "Undo move of 3 items".

| Operation | How it is undone |
|---|---|
| Copy / paste | The copies are moved **to the Recycle Bin**, after a confirmation. Nothing is permanently deleted. |
| Move / cut-paste | The items are moved back to their original folder under their original names. A name conflict there shows the usual Windows dialog. |
| Rename, batch rename | The items are renamed back, all at once for a batch. |
| Extract / compress | The extracted items, or the new archive, are moved **to the Recycle Bin**, after a confirmation. |
| Delete to Recycle Bin | The items are restored from the Recycle Bin to where they were. The folder is recreated if it no longer exists. |
| Permanent delete (Shift+Del) | **Not undoable.** |

Two design choices make undo reliable:
- **Only verified results are recorded.** An item is recorded only if the copy engine reports it was really processed **and** the file system confirms it after the operation: the source is gone and the destination exists.
- **Some items are never recorded:** items you chose to *skip* in a conflict, and folders that were *merged* into an existing folder. Undoing those could otherwise touch files that were there before.

Undo operations run in the background too.

---

## Folder sizes and free space

- **Ctrl+Shift+S** (*View → Calculate folder sizes*) computes the size of every folder in the current view.
- **"Calculate size"** in the context menu does the same for the selected folders.
- While a size is being computed, the Size column shows `…`. A size such as `≥ 1.20 GB` means some subfolders could not be read (access denied).
- Sizes are kept when the folder is refreshed, and are cancelled when you navigate away.
- When folders are selected, the status bar's selection total includes their computed sizes.
- The status bar's right side shows the free space of the current volume ("Free: … of …"). It is computed in the background together with the folder listing.

---

## Archives

Native Explorer reads and writes archives with the `7z.dll` of an **installed 7-Zip** (64-bit, https://www.7-zip.org). It does not ship this file. The commands of 7-Zip and WinRAR appear when these programs are installed.

| Installed | Browse in the tab | Extract | Create |
|---|---|---|---|
| 7-Zip | yes | built in, or with 7-Zip | `.zip` and `.7z` built in, or the 7-Zip dialog |
| WinRAR only | no | with WinRAR | `.rar` and `.zip`, or the WinRAR dialog |
| both | yes | all of the above | all of the above |
| neither | no | no | no |

**Ren'Py archives** (`.rpa`, from games made with the Ren'Py engine) are the exception: Native Explorer reads them by itself, whatever is installed. Types RPA-2.0 and RPA-3.0 can be browsed and extracted, but not created. The status bar shows the type of the archive. The other types (RPA-1.0, RPA-3.2, RPA-4.0, ZiX…) are identified and reported as not supported. If the index of an archive tries to run code, which only a hostile archive should do, a warning says so and the archive is not opened.

**Browsing.** Double-click an archive to open it like a folder. Its content has an ordinary address, such as `C:\Downloads\photos.zip\2026`, so tabs, history, sorting, views and the name filter work.
- An archive is **read-only** here: rename, delete, paste, drag and drop, preview and recursive search are not available inside it. Right-click to extract, or press F6 to extract the selection to the other pane.
- **Pictures** show their thumbnails in the icon views and the Photos view, as in a folder. They are read from the archive in its own order, in the background, and decoded in a sandbox. Entries over 32 MB, pictures of encrypted archives, and videos keep their icons. Animations do not play inside an archive.
- Opening a file extracts a read-only copy to a temporary folder, removed when the application exits. Save your changes elsewhere.
- Up to 200,000 entries are shown. Without 7-Zip, archives other than `.rpa` open with their usual application.

**Archives you do not trust.** Native Explorer reads archives in a separate process that has no access to your files or to the network (see [Security notes](#security-notes)). For an archive of unknown origin, prefer the built-in commands: those of 7-Zip and WinRAR start these programs with your rights.

**Extracting** (*Archive* submenu of the context menu): *Extract here*, *Extract to "name\"*, *Extract to the other pane* and *Extract to…*.
- Files first go to a hidden temporary folder in the destination, then are moved into place. Windows asks about every name conflict, so **nothing is overwritten silently**. A cancelled or failed extraction leaves nothing behind.
- Password-protected archives are supported, including those with encrypted names. Passwords are never saved.
- `.tar.gz` and `.tgz` are unpacked completely, in one step.
- Multi-part `.rar` archives: open the first part.
- An extraction that would fill the disk is refused or stopped: 1 GB stays free, or 5% of a small volume.

**Keeping 7-Zip and WinRAR up to date.** The first time you use an archive, Native Explorer asks whether it may check once a week that these programs, if installed, are the latest versions. If you accept, it tells you when a newer version exists and can open the official website. It never downloads or installs anything. Without a network connection the check is skipped. *? → Check for 7-Zip and WinRAR updates weekly* changes this choice; turning it on checks at once. The latest WinRAR version is read from the winget catalog, which can be a few days late; translated versions of WinRAR can come out later than the English one.

**Compressing:** the new archive is named after the selected item, or after the folder when several items are selected, and never replaces an existing file. If a file cannot be read, no archive is created, rather than an incomplete one. Junctions and links to folders are left out.

---

## Compare and synchronize folders

Both commands need two panes (F9), each showing an ordinary folder.

**Compare folders** (Shift+F2) selects, in each pane, the files that are missing on the other side, newer than there, or of the same date with another size. Subfolders are not compared. F6 then copies the selection of the active pane.

**Synchronize folders** (Ctrl+Shift+Y) compares both folders, with their subfolders, and lists the differences with a proposed action:

| Situation | Default | With *Mirror* |
|---|---|---|
| File on the left only | copy to the right | copy to the right |
| File on the right only | copy to the left | **delete on the right** |
| Newer on the left | replace on the right | replace on the right |
| Newer on the right | replace on the left | replace on the right, with a warning |
| Same date, different size (or content) | nothing | nothing |

Click the *Action* column, or press Space, to change the action of a file or of the whole selection. *Compare content* reads the files of the same size instead of trusting their dates. Nothing is changed before you press *Synchronize…* and confirm the summary.

- Dates less than 2 seconds apart are equal (precision of FAT and exFAT drives).
- Junctions and symbolic links are never followed or replaced. Hidden system files (`desktop.ini`, `$RECYCLE.BIN`…) are ignored. Online-only files are compared by date and size, never downloaded for the comparison.
- A folder that cannot be read completely is left out: its files are never taken for missing ones.
- A file that changed after the comparison is skipped and reported.
- Windows asks before replacing files, as for any copy. Deletions come last, only if every copy succeeded, and go to the Recycle Bin.
- Ctrl+Z undoes the deletions, then the new copies. It **cannot** bring back replaced files.
- Empty folders are neither created nor deleted.

---

## Language

The interface is available in **English (US)** and **French**.

- **Default:** French when the Windows display language is French, English otherwise.
- **Switching:** *View → Language* (*Affichage → Langue*) offers *Automatic (Windows language)*, *Français* and *English (US)*. The change applies immediately to menus, toolbar tooltips, column headers, the tree, the status bar, dialogs and help; no restart is needed. The choice is saved.
- **Sizes** follow the language: `3.4 KB` in English, `3,4 Ko` in French.
- **Search keywords** are accepted in both languages whatever the interface language (`file:`/`fichier:`, `dir:`/`dossier:`, `size:`/`taille:`, `empty`/`vide`, `today`/`aujourd'hui`, `MB`/`Mo`…).
- **What stays in the Windows language:** everything Windows itself draws or names, such as the Shell context menu, copy progress and conflict dialogs, file type names ("File folder"), drive names ("Local Disk") and system error messages.
- **For developers:** every interface string is in `src/Strings.inc`, one entry per string with its English text and its French translation (`NE_STR(Id, L"English", L"Français")`). The test suite checks that both texts exist and use the same `printf` specifiers.

---

## Keyboard shortcuts

Press **F1** in the app to see the same list.

| Navigation | |
|---|---|
| Alt+Left / Alt+Right | Back / forward |
| Alt+Up, Backspace | Parent folder |
| Ctrl+L, Alt+D | Address bar |
| Alt+F1 / Alt+F2 | Drive list, left / right pane |
| F5 | Refresh |

| Tabs and panes | |
|---|---|
| Ctrl+T / Ctrl+W (Ctrl+F4) | New tab / close tab |
| Ctrl+Shift+T | Reopen the last closed tab |
| Ctrl+Tab / Ctrl+Shift+Tab | Next / previous tab |
| F9 | Dual pane |
| Tab | Switch pane |
| Ctrl+U | Swap panes |
| Ctrl+Shift+O | Open the same folder in the other pane |
| Shift+F2 | Compare folders |
| Ctrl+Shift+Y | Synchronize folders |
| Ctrl+Shift+E | Folder tree |
| Alt+P | Preview pane |

| Files | |
|---|---|
| Ctrl+C / Ctrl+X / Ctrl+V | Copy / cut / paste |
| Ctrl+Z | Undo |
| F6 / Shift+F6 | Copy / move to the other pane (F6 inside an archive: extract) |
| F2 | Rename. As in Explorer, the name is selected without its extension. With several items selected: batch rename. |
| Space | Large preview (arrows: next item; Space or Esc: close). Ctrl+Space selects. |
| F4 | Edit the selected file(s) with Notepad++, or Notepad |
| Del / Shift+Del | Recycle Bin / permanent delete |
| Ctrl+Shift+N | New folder |
| Ctrl+Shift+C | Copy path(s) |
| Ctrl+Shift+S | Compute folder sizes |
| Alt+Enter | Properties |
| Ctrl+A | Select all |

| Search and view | |
|---|---|
| Ctrl+F, Ctrl+E | Filter / search box |
| Ctrl+Shift+F | Search in subfolders |
| Ctrl+Shift+R | Regex mode |
| Esc | Stop or clear the search |
| Ctrl+H | Show hidden files |
| Ctrl+Shift+0 | Photos view |
| Ctrl+Shift+1 … 6 | Extra large, large, medium and small icons, list, details |
| Ctrl+wheel | Size of the icons or photos, then view |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0 | Larger / smaller / normal text (also on the numeric keypad) |

---

## Building

**Requirements**
- Visual Studio 2026 (v18) with the *Desktop development with C++* workload. The project uses toolset `v145` and C++20.
- Windows 10 or 11 SDK.

**In Visual Studio:** open `NativeExplorer.sln`, choose `Release | x64`, then Build.

**From the command line:**

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -find "MSBuild\**\Bin\MSBuild.exe"
& $msbuild NativeExplorer.sln /p:Configuration=Release /p:Platform=x64 /m
```

The output goes to `bin\Release\NativeExplorer.exe` (or `bin\Debug\`). It is a single executable with no installer and no DLLs.

> If the first build fails with `RC2135 … embed.manifest`, the `obj\` folder holds stale intermediates from another location. Run a **Rebuild**, or delete `obj\`.

---

## Running

```
NativeExplorer.exe                 # reopens the tabs from the last session
NativeExplorer.exe D:\Photos       # opens a folder
NativeExplorer.exe /select,D:\a.txt  # opens the parent folder and selects the file (Explorer syntax)
```

---

## Tests

The `tests` folder holds nine automated test suites. `FileOpsTest.cpp` runs the **real** file-operation code against real files:
- copy, same-folder copy (automatic "- Copy" rename; Windows names it in its own language), move, Recycle Bin, and every undo path
- SHA-256 checks of every file before and after each step
- name matching (wildcards, `;` lists, regex, invalid regex, type prefixes, `ext:` and `size:` options)
- the interface string table (both languages present, matching format specifiers, size formatting)
- folder-size computation and cancellation
- SHA-256 / SHA-512 against published test vectors, cancellation, argument quoting, 7-Zip and WinRAR version check without network access (`ToolsTest.cpp`)
- sort order compared with the Windows function that Explorer uses, detection of a refresh without change, search on one and several threads (same results, limit, cancellation, links not followed), `date:` option (`ListTest.cpp`)
- archives (`ArchiveTest.cpp`): every format with accented, Japanese, Korean and emoji names, passwords, hostile entry names, damaged files, Internet mark, undo. `.rpa` archives made with Python, damaged or hostile ones, and unsupported types. The sandbox seen from the inside (files, registry, programs, memory and network must be refused), readers that misbehave, disk space. Pictures inside `.rpa`, `.zip` and solid `.7z` archives: read, decoded and reduced; damaged and oversized ones; readers and decoders that misbehave; the decoder's sandbox seen from the inside. All but the `.rpa` and sandbox parts needs 7-Zip; the WinRAR checks are skipped, with a message, if it is missing
- folder comparison and synchronization, mirror and undo, unreadable folders, junctions, files that change in between, media columns, scripts run from folders with unusual names (`SyncTest.cpp`)
- batch rename: rules, conflicts, swaps and chains of names, folders with their content, cancellation, undo (`RenameTest.cpp`)
- views per folder, address bar, placement of the Photos view, pictures and their orientation, damaged context-menu messages (`ViewTest.cpp`)
- animated WebP and GIF: combined images, durations, repeats, damaged and oversized files, playback (`AnimationTest.cpp`). The WebP checks are skipped, with a message, if Windows has no WebP decoder
- videos: images, colors, speed, late images, turned videos, play, pause, position, sound on and off, files renamed or deleted while they play, damaged files, quick changes (`VideoTest.cpp`). The checks are skipped, with a message, if Windows has no media player or no video encoder
- the "move into the same folder" and "copy a folder into itself" guards

```powershell
powershell -ExecutionPolicy Bypass -File tests\run-tests.ps1
# also test copy/move between volumes (creates and removes a temporary folder there):
powershell -ExecutionPolicy Bypass -File tests\run-tests.ps1 -OtherVolume E:\
```

- **Recycle Bin confirmations:** the test build is compiled with `FILEOPS_TEST`, which turns off the Recycle Bin confirmation so the run needs no interaction. **The application itself always asks.**
- **Leftover files:** the Recycle Bin tests leave a few small test files in the Recycle Bin.
- **Elevation on other volumes:** on a volume whose Recycle Bin requires elevation, the two recycle checks fail with `0x80270002` (`COPYENGINE_E_REQUIRES_ELEVATION`). In the app, Windows shows its elevation prompt instead.

---

## Project structure

```
NativeExplorer.sln / .vcxproj
src/
  main.cpp            entry point, message loop, accelerators, critical-error mode
  ExplorerWindow.*    main window: panes, tabs, list views, tree, search, drives, undo, status bar
  FileOps.*           background copy/move/delete/undo (IFileOperation + progress sink)
  ShellOps.*          Shell helpers: icons, context menu, clipboard, enumeration, search,
                      name matching (wildcards/regex), drive query, folder size
  DragDrop.*          drop target (delegates to the Shell) and drag source
  Preview.*           preview pane (images via WIC, text, out-of-process preview handlers)
  Thumbnails.*        background thumbnail loader, also for pictures inside archives
  IconLoader.*        background loader of the icons that belong to a single file
  WorkQueue.h         worker threads shared by these two loaders, most recent request first
  Sorting.*           columns and sort order, detection of an unchanged listing
  DateFilter.*        "date:" search option
  TabStrip.*          custom-drawn tab strip
  Lang.*, Strings.inc interface language (English / French) and the string table
  ExplorerPanes.cpp   main window commands on both panes: swap, same folder, compare, synchronize
  ExplorerFavorites.cpp  pinned favorites of the tree
  FolderSync.*        folder comparison and synchronization plan (no window)
  SyncWindow.*        synchronization window
  MediaInfo.*         dimensions and length of pictures and videos (Windows property system)
  ExplorerViews.cpp   main window: views, view of each folder, Photos view, large preview
  ExplorerAddress.cpp main window: address bar and recent folders
  ExplorerMenu.cpp    main window: context menus
  MenuHost.*          Windows context menu in a second process (this program, started in a hidden mode)
  FolderViews.*       views remembered per folder
  Breadcrumb.*        clickable address bar
  PhotoLayout.*       placement of the pictures in rows (no window)
  PhotoView.*         Photos view, drawn over the list, which keeps the items and the selection
  QuickView.*         large preview window
  PictureLoader.*     background decoding of pictures
  Animation.*         reads and plays animated WebP and GIF files
  VideoSource.*       opens videos and reads their images (Media Foundation)
  VideoPlayer.*       plays a video with its sound, for the previews
  SilentVideo.*       leaves out a sound that Windows cannot decode
  RenamePlan.*        new names and conflicts of a batch rename (no window)
  RenameWindow.*      batch rename window
  ExplorerTools.cpp   main window commands that use other programs or secondary windows
  Tools.*             finds and starts 7-Zip, WinRAR, Notepad++ and Notepad
  Archive.*           lists, extracts and creates archives (the only file that uses bit7z)
  ArchiveHost.*       sandboxed processes that read archives and decode their pictures, and the checks of what they send
  SevenZipReader.*    reads archives with 7z.dll, in the sandboxed process
  HelperProcess.*     messages and start of the two helper processes
  RpaArchive.*        reads the index of Ren'Py archives (.rpa): zlib and pickle, without any library
  ArchiveJobs.*       background extraction and compression, progress and password windows
  UpdateCheck.*       weekly check for a newer 7-Zip or WinRAR
  Hash.*              SHA-256 / SHA-512 (Windows CNG) and the results window
  Dialogs.*           helpers shared by the secondary windows
  Theme.*             light/dark palettes, dark-mode helpers, dark menu bar
  app.rc, resource.h  menus (English and French), accelerators, icon, IDs, version (APP_VERSION_* in resource.h)
  app.manifest        PerMonitorV2 DPI, long paths, Common Controls 6
tests/
  FileOpsTest.cpp     automated file-operation test suite
  ToolsTest.cpp       hashes, argument quoting, starting an editor
  ArchiveTest.cpp     archives
  RpaFuzz.cpp         fuzzer for the reader of .rpa archives (run by hand)
  HostFuzz.cpp        fuzzer for the messages of the archive reader (run by hand)
  ListTest.cpp        sorting, refresh, recursive search, date filter
  SyncTest.cpp        folder synchronization, media columns, scripts
  RenameTest.cpp      batch rename
  ViewTest.cpp        folder views, address bar, Photos view, pictures, menu messages
  AnimationTest.cpp   animated WebP and GIF
  VideoTest.cpp       videos
  run-tests.ps1       builds and runs the nine suites
tools/
  make-icon.ps1       draws the program icon (src/app.ico) at each size Windows uses
third_party/
  bit7z/              bit7z 4.1.0 source code (MPL-2.0)
  7zip/               interface headers of 7-Zip (LGPL)
```

Background work never touches the UI from another thread. Directory listing, search, icons, thumbnails, folder sizes, the drive list and file operations all run on worker threads and post their results to the window (`WM_APP + n` messages, see `resource.h`). Results that arrive after you have navigated away are discarded using per-tab generation counters and tab ids.

---

## Settings

Settings are stored per user in `HKEY_CURRENT_USER\Software\NativeExplorer`:
- theme, language, dual pane, tree, preview, hidden files, recursive search, regex mode
- default view, views of the folders where you changed something, the last 20 folders opened
- pinned favorites, text size and splitter positions
- open tabs and window placement
- weekly version check: your choice, the dates of the last check and the last versions announced

Delete the key to reset everything.

---

## Security notes

- **Binary mitigations:** DEP (NX), ASLR with high-entropy addresses, Control Flow Guard (`/guard:cf`), CET shadow-stack compatibility (`/CETCOMPAT`), `/GS` and `/sdl`. Check them with `dumpbin /headers /loadconfig NativeExplorer.exe`.
- **DLL loading (no DLL planting):** DLLs are searched in System32 only, never in the executable's folder (for example `Downloads`) or the current directory.
  - The first thing the process does is call `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)`, `SetDllDirectory("")` and safe `SearchPath` mode.
  - The system DLLs that are not KnownDLLs (`comctl32`, `dwmapi`, `uxtheme`, `mpr`, `bcrypt`, `winhttp`, `version`, `propsys`) are **delay-loaded**, so they load after that call, from System32 (comctl32 v6 from WinSxS).
  - The image is linked with `/DEPENDENTLOADFLAG:0x800`, so the loader resolves its remaining static imports from System32.
- **Image-load policy:** the process refuses DLLs from network shares and DLLs written by low-integrity processes, and prefers System32 images (`ProcessImageLoadPolicy`). It also terminates on heap corruption.
- **Deliberately not enabled:** Arbitrary Code Guard, the extension-point disable policy, strict handle checks and signed-images-only. They would break legitimate third-party shell extensions that Windows loads into the menu process or the window (context-menu handlers, .NET-based extensions, accessibility tools). Spectre-mitigated libraries (`/Qspectre`) are not used.
- **Context menu:** the menu extensions of other programs are loaded in a second process (the same executable, started by its full path with `/menuhost`), which talks to the window through private pipes. Message sizes and contents are checked. If it crashes or does not answer within 8 seconds, it is stopped and Native Explorer shows its own menu. It runs with your rights: this protects against faulty extensions, not malicious ones.
- **Pictures of folders:** Windows makes them, so they are asked for only on local drives, and not for folders that contain files from the Internet other than common image formats, or files that are only in the cloud.
- **Pictures and animations** are decoded by Windows (WIC), which Microsoft keeps up to date; no decoder is included in the program. Animations above 100 MB, or with more than 50 million pixels per image, are not played. `.webp` and `.gif` files never use a preview handler of another program.
- **Videos** are decoded by Windows too (Media Foundation), **inside** Native Explorer and not in a separate process: a flaw in one of these decoders would affect the program, so keep Windows and the Microsoft Store extensions up to date. Videos from the Internet are played in the usual formats only (mp4, m4v, mov, avi, mkv, webm, wmv, mpg, mpeg). A video that is only in the cloud is never downloaded by a preview.
- **Privacy:** the recent folders and the views per folder are stored in the registry, in your user profile. Both can be cleared from the menus.
- **Preview handlers** run out of process (`CLSCTX_LOCAL_SERVER`), as in Explorer.
- **Mark-of-the-Web:** files extracted from an archive that comes from the Internet get the same mark. Files that come from the Internet (ZoneId ≥ 3) get no third-party preview handler, and only thumbnails for common image formats. Their dimensions and length are read for common image and video formats only.
- **Icons of shortcuts:** a shortcut can name an icon on any server, and Windows then sends that server your account name and a hash of your password as soon as the icon is displayed. Shortcuts that come from the Internet or name a server (`\\server\…`) therefore keep the generic icon, even if the server is yours. Folder pictures chosen by a `desktop.ini` are checked in the same way.
- **External programs** (7-Zip, WinRAR, Notepad++, Notepad) are located through `HKEY_LOCAL_MACHINE`, `Program Files` and System32 only, never through `PATH` or per-user settings, and started by absolute path without a command interpreter.
- **Archives are read in a sandbox:** a second process (the same executable, started with `/archivehost`), one per operation, that ends with it.
  - It is an AppContainer of the stricter kind (LPAC) without any capability, in a job object: it cannot open or change your files or the registry, use the network or start a program. All it can write to is its own private folder, which is removed at exit. Dynamic code, extension points and DLLs from the network are blocked too.
  - It only receives the archive as an open read-only handle, and one temporary file for `.tar.gz`. Other parts of a multi-part archive are given on request, only if their name follows from that of the archive.
  - It sends back a list and bytes. The window's process checks every message as if the reader were hostile, chooses every path and writes every file. `tests/HostFuzz.cpp` attacks these checks with random data.
  - If the sandbox cannot start, the archive is not opened: it is never read outside of it. Windows refuses to start a sandbox from some places, such as a network share: a copy of the program in the temporary folder is then used, and removed at exit. Starting from a USB drive has not been tested.
  - **Pictures inside archives** are read by that sandbox into memory (never onto the disk), up to 32 MB each, then decoded by a third process (`/picturehost`). Windows' decoders need COM and parts of the registry, which the stricter sandbox refuses; this one is an ordinary AppContainer, like the apps of the Microsoft Store, without any capability, in a job object, with the same mitigations. It can read parts of the registry, but cannot open your files, write to the registry, use the network or start a program. It gets one picture at a time and sends back only its pixels, at most 2048 × 2048 and 4 megapixels. The window's process checks their size before it draws them. A decoder that stays silent for 10 seconds is stopped, and one that keeps failing is not started again for that archive.
  - **What it does not cover:** the creation of archives (7-Zip then reads your own files, inside Native Explorer), the commands of 7-Zip and WinRAR, what you do with the extracted files, and flaws of Windows itself.
- **`7z.dll`** is loaded by absolute path from the folder of the installed 7-Zip, only when an archive is used. **Keep 7-Zip up to date** all the same.
- **Internet access:** the only connections that the program makes by itself are those of the weekly version check, off until you accept it. It sends one HTTPS request to `github.com/ip7z/7zip` for 7-Zip and one to the winget catalog on `api.github.com` for WinRAR, each only if the program is installed, without cookies, credentials or any information about you or your files. GitHub sees your IP address. Only version numbers are read from the answers.
- **bit7z** is compiled into the program, so it is only updated with a new version of Native Explorer. A weekly GitHub Actions job (`.github/workflows/check-bit7z.yml`) compares it with the latest release and the published security advisories, and opens an issue when an update is needed.
- **Hostile archives:** entries with `..`, an absolute path, a drive letter, invisible characters that reverse the text (to disguise an extension) or a name that Windows cannot hold are left out and reported, as are symbolic and hard links. When 7-Zip or WinRAR does the extraction, their own protections apply.
- **Opening a file from an archive:** pictures, sounds, videos and plain documents open at once. For any other type (programs, scripts, shortcuts, unknown types…), Native Explorer asks first, and the default answer is No.
- **Ren'Py archives:** their index is a Python *pickle*, a format that can run any code when Python loads it. Native Explorer has its own reader, which only understands dictionaries, lists, tuples, strings and integers, refuses everything else and never executes anything. Sizes are limited, every position is checked against the size of the file, and archives whose entries share the same bytes to fill the disk are refused. `tests/RpaFuzz.cpp` attacks this reader with random data.
- **Scripts:** opening a `.ps1` file runs it, while Windows opens it in an editor by default. The PowerShell execution policy of Windows applies and is never bypassed. `.bat` and `.cmd` files that come from the Internet, or whose path contains `%`, go through the normal Windows launch instead: the Windows security warning is kept, but the console can then close by itself.
- **"Open terminal here"** never puts the folder path on a command line. The path is passed only as the working directory, and the executables are started by absolute path.
- **Renaming** rejects names containing path separators or reserved characters, so a rename can never move a file somewhere else.

---

## Known limitations and roadmap

**Known limitations**
- Drag-and-drop operations are performed by the Windows Shell and are not recorded for Ctrl+Z.
- A permanent delete (Shift+Del) cannot be undone. That is by design.
- An animated file whose first image is fully transparent has a black thumbnail.
- Which videos play depends on Windows and its extensions (WebM, VP9, AV1, HEVC, MPEG-2). The "N" editions of Windows need the *Media Feature Pack*. In the Photos view, videos larger than 4K keep their still thumbnail.
- Recent versions of Windows have no decoder for Dolby (AC-3, E-AC-3) and DTS sound: such videos, often `.mkv`, play without sound, with a note under the picture.
- While a video plays, the folder it is in cannot be renamed or moved: select another item first.
- The large preview is not available inside archives, and the Photos view does not play animations or videos there.
- Ren'Py archives (`.rpa`): types RPA-2.0 and RPA-3.0 only, and they cannot be created. The format stores no dates.
- Archives cannot be modified in place, and archives that 7-Zip or WinRAR creates from its own dialog are not recorded for Ctrl+Z.

**Ideas for future versions**
- "Copy with verification": compare SHA-256 hashes after copying, for backups.
- Remember the last folder per drive and per pane.
- Column widths saved per folder.
- Search inside files.
- Raise the warning level to `/W4` + `/analyze`, and add unit tests for the path helpers in `Common.h`.

---

## Releasing

Releases are built and published by GitHub Actions (`.github/workflows/release.yml`):

1. Set the new version in `src/resource.h` (`APP_VERSION_MAJOR`, `APP_VERSION_MINOR`, `APP_VERSION_PATCH`, `APP_VERSION_STR`, `APP_VERSION_WSTR`) and at the top of this README, then commit.
2. Tag and push: `git tag -a v0.7.2 -m "Native Explorer 0.7.2"` then `git push origin main v0.7.2`.

The workflow then:
- checks that the tag matches `APP_VERSION_STR` (it stops otherwise);
- builds `Release|x64` on a Windows runner and runs the test suite;
- packages the exe and the zip, computes SHA256 and SHA512 (`.github/scripts/package.ps1`);
- creates the GitHub release with the files and the checksums in its notes.

To (re)build the release of an existing tag: `gh workflow run release.yml -f tag=v0.3`. Re-running it replaces the files of that release.

A CodeQL security analysis (`.github/workflows/codeql.yml`) builds the program on each push to `main`, on each pull request and every week. Its alerts appear in the Security tab of the repository; code under `third_party/` is left out.

---

## License

Native Explorer is released under the [MIT License](LICENSE). It contains bit7z (MPL-2.0) and uses interface headers of 7-Zip (LGPL): see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
