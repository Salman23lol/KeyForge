#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"

namespace kf {

struct OutEvent {
    enum Type : uint8_t { Key, Char, Move, Scroll, HScroll };
    Type type;
    bool down;
    uint16_t vk;  // Key: virtual key, Char: UTF-16 unit
    int a, b;
};

// Where generated input goes. The real one calls SendInput; tests record it.
struct IOutput {
    virtual ~IOutput() = default;
    virtual void send(const OutEvent* ev, size_t n) = 0;
    virtual void run(const std::wstring& what) = 0;
    virtual void command(int cmd, int arg) = 0;
};

// Collects events so a burst of keys reaches the system as one uninterrupted block.
class Batch {
public:
    explicit Batch(IOutput& out) : out_(out) {}
    ~Batch() { flush(); }
    void key(uint16_t vk, bool down) { ev_.push_back({OutEvent::Key, down, vk, 0, 0}); }
    void add(const OutEvent& e) { ev_.push_back(e); }
    void text(const std::wstring& s);
    void flush();

private:
    IOutput& out_;
    std::vector<OutEvent> ev_;
};

// Runs step lists. Steps before the first wait run immediately on the caller's thread; the
// rest is queued and continued by whoever calls runDue() (the worker thread).
class Executor {
public:
    explicit Executor(IOutput& out) : out_(out) {}

    // Returns 0 if the steps finished right away, otherwise the id of the queued task.
    // doneToken, if non-zero, is reported through IOutput::command(CmdTaskDone) when a queued
    // task finishes.
    uint32_t submit(std::shared_ptr<const std::vector<Step>> steps, bool repeat, int periodUs,
                    uint32_t doneToken, int64_t now);
    void cancel(uint32_t id);
    void cancelAll();
    bool active(uint32_t id);  // still queued or running
    int64_t nextDue();  // 0 = nothing queued
    void runDue(int64_t now);

    std::function<void()> onQueued;

private:
    struct Task {
        uint32_t id = 0;
        std::shared_ptr<const std::vector<Step>> steps;
        size_t pc = 0;
        bool repeat = false;
        int periodUs = 0;
        int64_t iterStart = 0;
        int64_t due = 0;
        uint32_t doneToken = 0;
        bool running = false;
        bool canceled = false;
        std::vector<uint16_t> held;
    };

    bool runSteps(Task& t, int64_t now);  // true = finished
    void releaseHeld(Task& t);

    IOutput& out_;
    std::mutex mutex_;  // never held while sending input: SendInput waits on the hook thread
    std::vector<std::unique_ptr<Task>> tasks_;
    uint32_t nextId_ = 0;
};

}  // namespace kf
