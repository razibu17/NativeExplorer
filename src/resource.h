#pragma once

// Application version (shown in the "?" menu and the About box).
#define APP_VERSION_MAJOR       0
#define APP_VERSION_MINOR       7
#define APP_VERSION_PATCH       2
#define APP_VERSION_STR         "0.7.2"
#define APP_VERSION_WSTR        L"0.7.2"

#define IDI_APP                 1
#define IDR_ACCEL               2
#define IDR_MAINMENU            3

#define IDC_TREE                1001
#define IDC_LIST                1002
#define IDC_ADDRESS             1003
#define IDC_FILTER              1004
#define IDC_STATUS              1005
#define IDC_LIST_RIGHT          1006
#define IDC_SEARCH              1007
#define IDC_CHK_RECURSIVE       1008
#define IDC_TABS                1009
#define IDC_BTN_BACK            1010
#define IDC_BTN_FWD             1011
#define IDC_BTN_UP              1012
#define IDC_BTN_REFRESH         1013
#define IDC_PREVIEW             1014
#define IDC_TABS_RIGHT          1015
#define IDC_BTN_VIEW            1016
#define IDC_BTN_DUAL            1017
#define IDC_BTN_PREVIEW         1018
#define IDC_BTN_TREE            1019
#define IDC_BTN_TEXT            1025
#define IDC_DRIVES              1020
#define IDC_DRIVES_RIGHT        1021
#define IDC_CRUMBS              1022
#define IDC_PHOTOS              1023
#define IDC_PHOTOS_RIGHT        1024
#define IDC_CHK_REGEX           1023

#define IDM_NEW_FOLDER          2001
#define IDM_OPEN_TERMINAL       2002
#define IDM_EXIT                2003
#define IDM_TOGGLE_HIDDEN       2101
#define IDM_REFRESH             2102
#define IDM_VIEW_LARGE          2110
#define IDM_VIEW_MEDIUM         2111
#define IDM_VIEW_SMALL          2112
#define IDM_VIEW_LIST           2113
#define IDM_VIEW_DETAILS        2114
#define IDM_THEME_SYSTEM        2120
#define IDM_THEME_LIGHT         2121
#define IDM_THEME_DARK          2122
#define IDM_GO_BACK             2201
#define IDM_GO_FORWARD          2202
#define IDM_GO_UP               2203
#define IDM_FOCUS_ADDRESS       2204
#define IDM_FOCUS_FILTER        2205
#define IDM_SELECT_ALL          2206
#define IDM_DELETE              2207
#define IDM_RENAME              2208
#define IDM_COPY                2209
#define IDM_CUT                 2210
#define IDM_PASTE               2211
#define IDM_PROPERTIES          2212
#define IDM_COPY_PATH           2213
#define IDM_FOCUS_SEARCH        2214
#define IDM_TOGGLE_DUAL         2215
#define IDM_TOGGLE_PREVIEW      2216
#define IDM_NEW_TAB             2217
#define IDM_CLOSE_TAB           2218
#define IDM_NEXT_TAB            2219
#define IDM_PREV_TAB            2220
#define IDM_SEARCH              2221
#define IDM_DELETE_PERMANENT    2222
#define IDM_SWITCH_PANE         2223
#define IDM_COPY_OTHER          2224
#define IDM_MOVE_OTHER          2225
#define IDM_ESCAPE              2226
#define IDM_TOGGLE_TREE         2227
#define IDM_UNDO                2228
#define IDM_DRIVE_LEFT          2229
#define IDM_DRIVE_RIGHT         2230
#define IDM_FOLDER_SIZES        2231
#define IDM_TOGGLE_REGEX        2232
#define IDM_HELP_SHORTCUTS      2233
#define IDM_HELP_SEARCH         2234
#define IDM_HELP_ABOUT          2235
#define IDM_HELP_VERSION        2236
#define IDM_LANG_AUTO           2237
#define IDM_LANG_FR             2238
#define IDM_LANG_EN             2239
// Text size entries: same order as kTextSizes in ExplorerWindow.cpp.
#define IDM_TEXT_FIRST          2240
#define IDM_TEXT_90             2240
#define IDM_TEXT_100            2241
#define IDM_TEXT_115            2242
#define IDM_TEXT_130            2243
#define IDM_TEXT_150            2244
#define IDM_TEXT_175            2245
#define IDM_TEXT_LAST           2245
#define IDM_TEXT_LARGER         2246
#define IDM_TEXT_SMALLER        2247
#define IDM_EDIT_FILE           2248
#define IDM_HASH                2249
#define IDM_CHECK_ARCHIVERS     2250
#define IDM_SWAP_PANES          2251
#define IDM_SAME_FOLDER         2252
#define IDM_COMPARE_PANES       2253
#define IDM_SYNC_PANES          2254
// Media columns: automatic, always, never (same order as ColumnShow in ExplorerWindow.h).
#define IDM_COL_DIM_AUTO        2255
#define IDM_COL_DIM_SHOW        2256
#define IDM_COL_DIM_HIDE        2257
#define IDM_COL_DUR_AUTO        2258
#define IDM_COL_DUR_SHOW        2259
#define IDM_COL_DUR_HIDE        2260
#define IDM_COL_CREATED         2261
#define IDM_COL_ATTRIBUTES      2262
#define IDM_REOPEN_TAB          2263
#define IDM_VIEW_XLARGE         2264
#define IDM_VIEW_PHOTOS         2265
#define IDM_REMEMBER_VIEWS      2266
#define IDM_VIEW_FOR_ALL        2267
#define IDM_FORGET_VIEWS        2268
#define IDM_QUICK_VIEW          2269
#define IDR_MAINMENU_FR         4

// Dialogs (texts are set by the code, in the GUI language)
#define IDD_ARCHIVE_JOB         300
#define IDD_PASSWORD            301
#define IDC_JOB_TEXT            310
#define IDC_JOB_BAR             311
#define IDC_PWD_TEXT            312
#define IDC_PWD_WRONG           313
#define IDC_PWD_EDIT            314

#define WM_ENUM_DONE            (WM_APP + 1)
#define WM_SEARCH_CHUNK         (WM_APP + 2)
#define WM_SEARCH_DONE          (WM_APP + 3)
#define WM_SHELL_CHANGE         (WM_APP + 4)
#define WM_THUMB_DONE           (WM_APP + 5)
#define WM_FILEOP_DONE          (WM_APP + 6)
#define WM_DIRSIZE_DONE         (WM_APP + 7)
#define WM_DRIVES_DONE          (WM_APP + 8)
#define WM_NAV_RESOLVED         (WM_APP + 9)
#define WM_TREE_CHILDREN        (WM_APP + 10)
#define WM_ARCHIVE_DONE         (WM_APP + 11)
#define WM_ARCHIVER_CHECK       (WM_APP + 12)
#define WM_SYNC_START           (WM_APP + 13)
#define WM_SYNC_DONE            (WM_APP + 14)
#define WM_MEDIA_INFO           (WM_APP + 15)
#define WM_ICON_DONE            (WM_APP + 16)
#define WM_MENU_HOST            (WM_APP + 17)
#define WM_ADDRESS_FOLDERS      (WM_APP + 18)
#define WM_QUICK_VIEW_FOCUS     (WM_APP + 19)
#define WM_QUICK_VIEW_CLOSED    (WM_APP + 20)
