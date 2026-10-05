#include "executor.h"

#include <algorithm>

namespace kf {

namespace {
constexpr uint16_t kVkReturn = 0x0D, kVkTab = 0x09;
}

void Batch::text(const std::wstring& s) {
    for (wchar_t c : s) {
        if (c == L'\n' || c == L'\t') {
            uint16_t vk = c == L'\n' ? kVkReturn : kVkTab;
            key(vk, true);
            key(vk, false);
        } else if (c != L'\r') {
            ev_.push_back({OutEvent::Char, true, (uint16_t)c, 0, 0});
            ev_.push_back({OutEvent::Char, false, (uint16_t)c, 0, 0});
        }
    }
}

void Batch::flush() {
    if (ev_.empty()) return;
    out_.send(ev_.data(), ev_.size());
    ev_.clear();
}

bool Executor::runSteps(Task& t, int64_t now) {
    Batch b(out_);
    const std::vector<Step>& steps = *t.steps;
    while (t.pc < steps.size()) {
        const Step& s = steps[t.pc++];
        switch (s.type) {
            case Step::Wait:
                b.flush();
                t.due = now + (int64_t)s.a * 1000;
                return false;
            case Step::KeyDown:
                b.key(s.vk, true);
                t.held.push_back(s.vk);
                break;
            case Step::KeyUp: {
                b.key(s.vk, false);
                auto it = std::find(t.held.begin(), t.held.end(), s.vk);
                if (it != t.held.end()) t.held.erase(it);
                break;
            }
            case Step::Text: b.text(s.text); break;
            case Step::Move: b.add({OutEvent::Move, true, 0, s.a, s.b}); break;
            case Step::Scroll: b.add({OutEvent::Scroll, true, 0, s.a, 0}); break;
            case Step::HScroll: b.add({OutEvent::HScroll, true, 0, s.a, 0}); break;
            case Step::Run:
                b.flush();
                out_.run(s.text);
                break;
            case Step::Command:
                b.flush();
                out_.command(s.a, s.b);
                break;
        }
    }
    b.flush();
    if (!t.repeat) return true;

    t.pc = 0;
    int64_t next = t.iterStart + t.periodUs;
    if (next <= now) next = now + 1000;  // the steps took longer than one period
    t.iterStart = t.due = next;
    return false;
}

void Executor::releaseHeld(Task& t) {
    Batch b(out_);
    for (size_t i = t.held.size(); i-- > 0;) b.key(t.held[i], false);
    t.held.clear();
}

uint32_t Executor::submit(std::shared_ptr<const std::vector<Step>> steps, bool repeat, int periodUs,
                          uint32_t doneToken, int64_t now) {
    auto t = std::make_unique<Task>();
    t->steps = std::move(steps);
    t->repeat = repeat;
    t->periodUs = std::max(periodUs, 1000);
    t->iterStart = now;
    t->doneToken = doneToken;
    if (runSteps(*t, now)) return 0;

    uint32_t id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = t->id = ++nextId_;
        tasks_.push_back(std::move(t));
    }
    if (onQueued) onQueued();
    return id;
}

void Executor::cancel(uint32_t id) {
    if (!id) return;
    std::unique_ptr<Task> dead;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
            if ((*it)->id != id) continue;
            if ((*it)->running) {
                (*it)->canceled = true;  // the worker cleans it up when the current step returns
            } else {
                dead = std::move(*it);
                tasks_.erase(it);
            }
            break;
        }
    }
    if (dead) releaseHeld(*dead);
}

void Executor::cancelAll() {
    std::vector<std::unique_ptr<Task>> dead;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = tasks_.begin(); it != tasks_.end();) {
            if ((*it)->running) {
                (*it)->canceled = true;
                ++it;
            } else {
                dead.push_back(std::move(*it));
                it = tasks_.erase(it);
            }
        }
    }
    for (auto& t : dead) releaseHeld(*t);
}

bool Executor::active(uint32_t id) {
    if (!id) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& t : tasks_)
        if (t->id == id) return true;
    return false;
}

int64_t Executor::nextDue() {
    std::lock_guard<std::mutex> lock(mutex_);
    int64_t due = 0;
    for (const auto& t : tasks_)
        if (!t->running && (due == 0 || t->due < due)) due = std::max<int64_t>(t->due, 1);
    return due;
}

void Executor::runDue(int64_t now) {
    for (;;) {
        Task* t = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& x : tasks_)
                if (!x->running && x->due <= now && (!t || x->due < t->due)) t = x.get();
            if (!t) return;
            t->running = true;
        }
        bool done = runSteps(*t, now);

        std::unique_ptr<Task> finished;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            t->running = false;
            if (done || t->canceled) {
                for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
                    if (it->get() != t) continue;
                    finished = std::move(*it);
                    tasks_.erase(it);
                    break;
                }
            }
        }
        if (!finished) continue;
        if (finished->canceled) releaseHeld(*finished);
        else if (finished->doneToken) out_.command(CmdTaskDone, (int)finished->doneToken);
    }
}

}  // namespace kf
