#pragma once

#include "ShellOps.h"

#include <optional>

// The Windows context menu runs in a second process (this same program, started in a hidden mode):
// the menu extensions of other programs are loaded there, so a faulty one cannot freeze or crash
// the main window. The two processes talk through pipes that only the helper inherits.

struct MenuRequest {
    POINT pt{};
    bool background = false;  // menu of the folder itself
    bool extended = false;    // Shift was held at the click
    bool dark = false;
    std::uint64_t app = 0;    // main window
    std::wstring folder;
    std::vector<std::wstring> paths;
    std::vector<ContextMenuExtra> extras;
};

// Wire format. Decoding returns false for a truncated, oversized or otherwise invalid message.
std::vector<BYTE> EncodeMenuRequest(const MenuRequest& request);
bool DecodeMenuRequest(const std::vector<BYTE>& bytes, MenuRequest* request);
std::vector<BYTE> EncodeMenuResult(const ContextMenuResult& result);
bool DecodeMenuResult(const std::vector<BYTE>& bytes, ContextMenuResult* result);

inline constexpr wchar_t kMenuHostArg[] = L"/menuhost";
// Entry point of the helper process: argv[2] and argv[3] are the pipe handles.
int RunMenuHost(HINSTANCE instance, int argc, LPWSTR* argv);

// Main window side. Everything here is called by the UI thread.
class MenuHost {
public:
    ~MenuHost();
    // Starts the helper ahead of time (does nothing if there is one).
    void Prepare(HWND notify);
    // The answer comes with WM_MENU_HOST. Returns false if the menu cannot be asked for.
    bool Show(HWND notify, MenuRequest request);
    // True until the menu is on screen: the caller sets a timer and calls GiveUp when it fires.
    bool Waiting() const { return state_ == State::Building; }
    // True from the request to the answer.
    bool Busy() const { return state_ == State::Building || state_ == State::Open; }
    // The helper does not answer: it is stopped. Nothing was run yet.
    void GiveUp();
    DWORD ProcessId() const { return pid_; }

    struct Event {
        bool answered = false;        // result is valid
        bool failed = false;          // the helper died before the user chose
        ContextMenuResult result;
    };
    // Handles WM_MENU_HOST.
    Event OnMessage(LPARAM lParam);

private:
    enum class State { None, Starting, Ready, Building, Open, Running };
    struct Link;  // shared with the thread that talks to one helper
    struct Message;

    bool Launch(HWND notify);
    void Send();
    void Detach();
    static unsigned __stdcall Talk(void* p);

    std::shared_ptr<Link> link_;
    State state_ = State::None;
    DWORD pid_ = 0;
    std::uint64_t nextLink_ = 1;
    std::optional<MenuRequest> queued_;  // asked while the helper was still starting or closing a menu
};
