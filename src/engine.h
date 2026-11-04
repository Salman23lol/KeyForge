#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "executor.h"
#include "keys.h"

namespace kf {

// Decides what every key event means. It runs entirely on the keyboard hook thread, takes its
// clock as an argument and reaches the outside world only through IOutput and Executor, so
// the tests can drive it with fake keys and a fake clock.
class Engine {
public:
    Engine(IOutput& out, Executor& exec) : out_(out), exec_(exec) {}

    void setConfig(std::shared_ptr<const Config> cfg);
    // Returns true if the event must be swallowed.
    bool onKey(uint16_t vk, bool down, int64_t now);
    void onTimer(int64_t now);
    int64_t deadline() const { return deadline_; }  // when onTimer wants to be called; 0 = never

    void setApp(const std::wstring& exeLower);
    void setProfile(int index);
    int profile() const { return profile_; }
    void setPaused(bool paused);
    bool paused() const { return paused_; }
    void onTaskDone(uint32_t token);
    void releaseAll();

    // Live state for the window. The engine thread is the only writer.
    // The physically held keys: what the hook saw, whatever the rules did with them.
    // Readable from any thread.
    const KeyBits& heldKeys() const { return held_; }
    // Key events seen, and how many of them were swallowed (a rule took the key over, or the
    // press is held back until it is known to be a tap, hold or chord). Readable from any thread.
    uint64_t seen() const { return seen_.load(std::memory_order_acquire); }
    uint64_t remapped() const { return remapped_.load(std::memory_order_relaxed); }
    // Names of the layers that are on now, in config order. Engine thread only.
    std::vector<std::wstring> activeLayers() const;
    // Goes up whenever a layer switches on or off or the config changes. Engine thread only.
    uint32_t layerEpoch() const { return layerEpoch_; }

private:
    enum class Disp : uint8_t {
        None,
        Passed,        // the real key press was let through
        Bound,         // a rule is active until the key is released
        Swallowed,     // nothing left to do except hide the release
        Pending,       // waiting to learn whether this is a tap or a hold
        ChordPending,  // waiting for the other keys of a chord
        ChordMember,   // part of a chord that fired
    };

    struct ActiveAction {
        const Rule* rule = nullptr;
        uint32_t task = 0;
        uint8_t nRel = 0;     // modifiers released for the action, to be pressed again after
        uint16_t rel[8] = {};
    };

    struct KeySlot {
        bool down = false;
        bool dblWatch = false;
        Disp disp = Disp::None;
        uint16_t owner = 0;  // ChordMember: the key holding the chord's action
        int64_t pressTime = 0;
        ActiveAction act;
    };

    struct Dual {
        uint16_t vk = 0;
        bool waitSecond = false;  // tapped once, waiting for the second press of a double-tap
        const Rule* tap = nullptr;
        const Rule* hold = nullptr;
        const Rule* dbl = nullptr;
        uint8_t mods = 0;
    };

    bool handleKey(uint16_t vk, bool down, int64_t now);
    bool onPress(uint16_t vk);
    bool onRepeat(uint16_t vk);
    bool onRelease(uint16_t vk);
    bool pressNormal(uint16_t vk, uint8_t mods, bool live);

    const Rule* find(Trigger::Type type, uint16_t vk, uint8_t mods, int* score) const;
    bool scopeOk(const Rule& r) const;
    const Rule* chordExact(const std::vector<uint16_t>& keys) const;
    bool chordPrefix(const std::vector<uint16_t>& keys) const;
    void fireChord(const Rule* r);
    void flushChord();

    void resolveDual();
    void resolveHold();
    void fireTap();

    void startBinding(uint16_t vk, const Rule* r);
    void pulse(const Rule* r);
    void flipToggle(const Rule* r);
    ActiveAction startAction(const Rule& r);
    void stopAction(ActiveAction& a);
    void releaseMods(Batch& b, uint8_t mask, ActiveAction& a);
    void restoreMods(Batch& b, ActiveAction& a);

    uint8_t mods() const;
    bool modDown(uint16_t vk) const;

    IOutput& out_;
    Executor& exec_;
    std::shared_ptr<const Config> cfg_;
    KeySlot keys_[256];
    int synth_[256] = {};  // keys this engine is holding down itself
    std::vector<int> layerRef_;
    std::vector<std::pair<const Rule*, ActiveAction>> toggles_;
    std::vector<std::pair<uint32_t, ActiveAction>> pendingRestore_;
    std::vector<uint16_t> chord_;
    uint8_t chordMods_ = 0;
    Dual dual_;
    std::wstring appName_;
    int app_ = -1;
    int profile_ = 0;
    bool paused_ = false;
    int64_t now_ = 0;
    int64_t deadline_ = 0;
    uint16_t lastTapVk_ = 0;
    int64_t lastTapUp_ = 0;
    uint32_t nextToken_ = 0;
    KeyBits held_;
    std::atomic<uint64_t> seen_{0}, remapped_{0};
    uint32_t layerEpoch_ = 0;
};

}  // namespace kf
