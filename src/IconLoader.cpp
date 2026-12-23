#include "IconLoader.h"

#include "ShellOps.h"
#include "resource.h"

namespace {

void Post(HWND hwnd, const std::wstring& key, int icon, bool dropped) {
    auto result = std::make_unique<IconResult>();
    result->key = key;
    result->icon = icon;
    result->dropped = dropped;
    if (PostMessageW(hwnd, WM_ICON_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
        result.release();
    }
}

}  // namespace

bool IconLoader::Start(HWND notify) {
    hwnd_ = notify;
    // Two threads: a file on a network share that does not answer must not hold back the others.
    return queue_.Start(2, [notify](const IconRequest& r) {
        if (IconMayContactServer(r.path)) {
            Post(notify, r.key, -1, false);  // keeps the icon of the file type
            return;
        }
        SHFILEINFOW sfi{};
        const bool ok = SHGetFileInfoW(r.path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON) != 0;
        Post(notify, r.key, ok ? sfi.iIcon : -1, false);
    });
}

void IconLoader::Request(IconRequest request) {
    if (const auto dropped = queue_.Push(std::move(request))) {
        Post(hwnd_, dropped->key, -1, true);
    }
}
