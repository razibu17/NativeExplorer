#pragma once

#include "Common.h"

#include <process.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>

// A few worker threads (COM apartments) that handle requests, the most recent first: what has just
// been displayed matters more than what was scrolled away.
template <class Request>
class WorkQueue {
public:
    WorkQueue() : state_(std::make_shared<State>()) {}
    ~WorkQueue() { Stop(); }
    WorkQueue(const WorkQueue&) = delete;
    WorkQueue& operator=(const WorkQueue&) = delete;

    // finish: called by each thread before it ends, to release its COM objects.
    bool Start(int threads, std::function<void(const Request&)> handle, std::function<void()> finish = {}) {
        if (!threads_.empty()) {
            return true;
        }
        state_ = std::make_shared<State>();  // after Stop, the previous threads can still hold the old one
        state_->handle = std::move(handle);
        state_->finish = std::move(finish);
        for (int i = 0; i < threads; ++i) {
            // Each thread keeps its own reference to the state: it can briefly outlive the object
            // if a request blocks (network share) at shutdown.
            auto* arg = new std::shared_ptr<State>(state_);
            const uintptr_t th = _beginthreadex(nullptr, 0, Run, arg, 0, nullptr);
            if (!th) {
                delete arg;
                break;
            }
            threads_.push_back(reinterpret_cast<HANDLE>(th));
        }
        return !threads_.empty();
    }

    void Stop() {
        if (threads_.empty()) {
            return;
        }
        AcquireSRWLockExclusive(&state_->lock);
        state_->stop = true;
        state_->queue.clear();
        ReleaseSRWLockExclusive(&state_->lock);
        WakeAllConditionVariable(&state_->cv);
        WaitForMultipleObjects(static_cast<DWORD>(threads_.size()), threads_.data(), TRUE, 2000);
        for (HANDLE h : threads_) {
            CloseHandle(h);
        }
        threads_.clear();
    }

    // Returns the oldest request when the queue is full: it will not be handled.
    std::optional<Request> Push(Request request) {
        std::optional<Request> dropped;
        AcquireSRWLockExclusive(&state_->lock);
        state_->queue.push_back(std::move(request));
        if (state_->queue.size() > kMaxQueue) {
            dropped = std::move(state_->queue.front());
            state_->queue.pop_front();
        }
        ReleaseSRWLockExclusive(&state_->lock);
        WakeConditionVariable(&state_->cv);
        return dropped;
    }

    template <class Predicate>
    void RemoveIf(Predicate predicate) {
        AcquireSRWLockExclusive(&state_->lock);
        auto& q = state_->queue;
        q.erase(std::remove_if(q.begin(), q.end(), predicate), q.end());
        ReleaseSRWLockExclusive(&state_->lock);
    }

private:
    static constexpr size_t kMaxQueue = 256;

    struct State {
        SRWLOCK lock = SRWLOCK_INIT;
        CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
        std::deque<Request> queue;
        std::function<void(const Request&)> handle;
        std::function<void()> finish;
        bool stop = false;
    };

    static unsigned __stdcall Run(void* p) {
        std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(p));
        State& s = **holder;
        const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        for (;;) {
            AcquireSRWLockExclusive(&s.lock);
            while (s.queue.empty() && !s.stop) {
                SleepConditionVariableSRW(&s.cv, &s.lock, INFINITE, 0);
            }
            if (s.stop) {
                ReleaseSRWLockExclusive(&s.lock);
                break;
            }
            const Request request = std::move(s.queue.back());
            s.queue.pop_back();
            ReleaseSRWLockExclusive(&s.lock);
            s.handle(request);
        }
        if (s.finish) {
            s.finish();
        }
        if (SUCCEEDED(co)) {
            CoUninitialize();
        }
        return 0;
    }

    std::shared_ptr<State> state_;
    std::vector<HANDLE> threads_;
};
