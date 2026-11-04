#include "engine.h"

#include <algorithm>
#include <bit>

#include "keys.h"

namespace kf {

void Engine::setConfig(std::shared_ptr<const Config> cfg) {
    std::wstring profileName = cfg_ ? cfg_->profiles[profile_] : L"";
    releaseAll();
    cfg_ = std::move(cfg);
    layerRef_.assign(cfg_->layers.size(), 0);
    ++layerEpoch_;

    profile_ = cfg_->startProfile;
    for (size_t i = 0; i < cfg_->profiles.size(); ++i)
        if (cfg_->profiles[i] == profileName) profile_ = (int)i;
    setApp(appName_);
}

void Engine::setApp(const std::wstring& exeLower) {
    appName_ = exeLower;
    app_ = -1;
    if (!cfg_) return;
    for (size_t i = 0; i < cfg_->apps.size(); ++i)
        if (cfg_->apps[i] == exeLower) app_ = (int)i;
}

void Engine::setProfile(int index) {
    if (!cfg_ || index < 0 || index >= (int)cfg_->profiles.size()) return;
    releaseAll();
    profile_ = index;
}

void Engine::setPaused(bool paused) {
    releaseAll();
    paused_ = paused;
}

void Engine::releaseAll() {
    for (auto& t : toggles_) stopAction(t.second);
    toggles_.clear();
    for (KeySlot& k : keys_) {
        if (k.act.rule) stopAction(k.act);
        k.act = {};
        k.dblWatch = false;
        if (k.disp != Disp::Passed && k.disp != Disp::None) k.disp = k.down ? Disp::Swallowed : Disp::None;
    }
    exec_.cancelAll();
    dual_ = {};
    chord_.clear();
    deadline_ = 0;
    lastTapVk_ = 0;
    pendingRestore_.clear();
    if (std::any_of(layerRef_.begin(), layerRef_.end(), [](int n) { return n != 0; })) ++layerEpoch_;
    std::fill(layerRef_.begin(), layerRef_.end(), 0);
    std::fill(std::begin(synth_), std::end(synth_), 0);
}

bool Engine::modDown(uint16_t vk) const {
    return (keys_[vk].down && keys_[vk].disp == Disp::Passed) || synth_[vk] > 0;
}

uint8_t Engine::mods() const {
    uint8_t m = 0;
    for (uint16_t vk : kModVks)
        if (modDown(vk)) m |= modClassOf(vk);
    return m;
}

bool Engine::scopeOk(const Rule& r) const {
    if (paused_ && !r.act.control) return false;
    return (r.profile < 0 || r.profile == profile_) && (r.app < 0 || r.app == app_) &&
           (r.layer < 0 || layerRef_[r.layer] > 0);
}

static int scopeScore(const Rule& r) {
    return (r.layer >= 0 ? 4 : 0) + (r.app >= 0 ? 2 : 0) + (r.profile >= 0 ? 1 : 0);
}

// Best rule for a key: the most specific scope wins, then the most modifiers, then the one
// written last. *score is -1 when nothing matches.
const Rule* Engine::find(Trigger::Type type, uint16_t vk, uint8_t m, int* score) const {
    const Rule* best = nullptr;
    *score = -1;
    for (int idx : cfg_->byKey[vk]) {
        const Rule& r = cfg_->rules[idx];
        if (r.trig.type != type || (r.trig.mods & m) != r.trig.mods || !scopeOk(r)) continue;
        int s = scopeScore(r) * 16 + std::popcount(r.trig.mods);
        if (s >= *score) best = &r, *score = s;
    }
    return best;
}

static bool containsAll(const std::vector<uint16_t>& big, const std::vector<uint16_t>& small) {
    for (uint16_t k : small)
        if (std::find(big.begin(), big.end(), k) == big.end()) return false;
    return true;
}

const Rule* Engine::chordExact(const std::vector<uint16_t>& keys) const {
    const Rule* best = nullptr;
    int bestScore = -1;
    for (int idx : cfg_->chordByKey[keys[0]]) {
        const Rule& r = cfg_->rules[idx];
        if (r.trig.chord.size() != keys.size() || !containsAll(r.trig.chord, keys) || !scopeOk(r)) continue;
        if (scopeScore(r) >= bestScore) best = &r, bestScore = scopeScore(r);
    }
    return best;
}

bool Engine::chordPrefix(const std::vector<uint16_t>& keys) const {
    for (int idx : cfg_->chordByKey[keys[0]]) {
        const Rule& r = cfg_->rules[idx];
        if (r.trig.chord.size() > keys.size() && containsAll(r.trig.chord, keys) && scopeOk(r)) return true;
    }
    return false;
}

std::vector<std::wstring> Engine::activeLayers() const {
    std::vector<std::wstring> names;
    if (cfg_)
        for (size_t i = 0; i < layerRef_.size() && i < cfg_->layers.size(); ++i)
            if (layerRef_[i] > 0) names.push_back(cfg_->layers[i]);
    return names;
}

// Every key event the hook hands over passes through here, so the bookkeeping for the live
// view (one atomic bit, two atomic counters, all relaxed) sits at the top: no locks, no
// allocation.
bool Engine::onKey(uint16_t vk, bool down, int64_t now) {
    if (vk == 0 || vk > 255) return false;
    held_.set(vk, down);
    bool swallow = handleKey(vk, down, now);
    if (swallow) remapped_.fetch_add(1, std::memory_order_relaxed);
    seen_.fetch_add(1, std::memory_order_release);  // last, so a reader of seen sees the rest
    return swallow;
}

bool Engine::handleKey(uint16_t vk, bool down, int64_t now) {
    if (!cfg_) return false;
    now_ = now;
    KeySlot& k = keys_[vk];
    if (down) {
        if (k.down) return onRepeat(vk);
        k.down = true;
        return onPress(vk);
    }
    if (!k.down) return false;  // pressed before KeyForge was watching
    k.down = false;
    return onRelease(vk);
}

void Engine::onTimer(int64_t now) {
    now_ = now;
    if (!deadline_ || now < deadline_) return;
    deadline_ = 0;
    if (!chord_.empty()) flushChord();
    else resolveDual();
}

bool Engine::onRepeat(uint16_t vk) {
    KeySlot& k = keys_[vk];
    if (k.disp == Disp::Passed) return false;
    if (k.disp == Disp::Bound && k.act.rule) {
        const Action& a = k.act.rule->act;
        if (a.kind == Action::Hold && !isMouseVk(a.holdKeys.back())) {
            Batch b(out_);
            b.key(a.holdKeys.back(), true);
        } else if (a.kind == Action::Sequence && a.repeatable) {
            startAction(*k.act.rule);
        } else if (a.kind == Action::Sequence && a.loops && !exec_.active(k.act.task)) {
            k.act = startAction(*k.act.rule);  // the previous round has finished playing
        }
    }
    return true;
}

bool Engine::onPress(uint16_t vk) {
    KeySlot& k = keys_[vk];
    k.disp = Disp::None;
    k.dblWatch = false;
    if (lastTapVk_ != vk) lastTapVk_ = 0;

    if (dual_.vk == vk && dual_.waitSecond) {
        const Rule* r = dual_.dbl;
        dual_ = {};
        deadline_ = 0;
        startBinding(vk, r);
        return true;
    }
    resolveDual();

    if (!chord_.empty()) {
        chord_.push_back(vk);
        if (const Rule* r = chordExact(chord_)) {
            fireChord(r);
            return true;
        }
        if (chordPrefix(chord_)) {
            k.disp = Disp::ChordPending;
            return true;
        }
        chord_.pop_back();
        flushChord();
        resolveDual();
    }

    std::vector<uint16_t> one{vk};
    if (chordPrefix(one)) {
        chord_ = std::move(one);
        chordMods_ = mods();
        k.disp = Disp::ChordPending;
        deadline_ = now_ + (int64_t)cfg_->chordMs * 1000;
        return true;
    }
    return pressNormal(vk, mods(), true);
}

// Handles a press that is not part of a chord. `live` is false for presses that were held
// back earlier, whose original event is already gone and has to be recreated.
bool Engine::pressNormal(uint16_t vk, uint8_t m, bool live) {
    KeySlot& k = keys_[vk];
    int sp, st, sh, sd;
    const Rule* press = find(Trigger::Press, vk, m, &sp);
    const Rule* tap = find(Trigger::Tap, vk, m, &st);
    const Rule* hold = find(Trigger::Hold, vk, m, &sh);
    const Rule* dbl = find(Trigger::Double, vk, m, &sd);
    int pressScope = press ? sp >> 4 : -1;

    if ((tap || hold) && (std::max(st, sh) >> 4) >= pressScope) {
        dual_ = {vk, false, tap, hold, dbl, m};
        k.disp = Disp::Pending;
        deadline_ = now_ + (int64_t)cfg_->tapMs * 1000;
        return true;
    }
    if (dbl && (sd >> 4) >= pressScope) {
        // Double-tap on its own adds no delay: the first tap behaves normally and only the
        // second press is taken over.
        if (lastTapVk_ == vk && now_ - lastTapUp_ <= (int64_t)cfg_->doubleMs * 1000) {
            lastTapVk_ = 0;
            startBinding(vk, dbl);
            return true;
        }
        k.dblWatch = true;
        k.pressTime = now_;
    }
    if (press) {
        startBinding(vk, press);
        return true;
    }
    k.disp = Disp::Passed;
    if (!live) {
        Batch b(out_);
        b.key(vk, true);
    }
    return false;
}

bool Engine::onRelease(uint16_t vk) {
    KeySlot& k = keys_[vk];
    if (k.dblWatch && now_ - k.pressTime <= (int64_t)cfg_->tapMs * 1000) {
        lastTapVk_ = vk;
        lastTapUp_ = now_;
    }
    k.dblWatch = false;

    switch (k.disp) {
        case Disp::None:
            return false;
        case Disp::Passed:
            k.disp = Disp::None;
            return false;
        case Disp::Bound:
            stopAction(k.act);
            k.disp = Disp::None;
            return true;
        case Disp::Swallowed:
            k.disp = Disp::None;
            return true;
        case Disp::Pending:
            k.disp = Disp::None;
            if (dual_.dbl) {
                dual_.waitSecond = true;
                deadline_ = now_ + (int64_t)cfg_->doubleMs * 1000;
            } else {
                fireTap();
            }
            return true;
        case Disp::ChordPending:
            // Released before the chord completed: treat the held-back keys as ordinary ones.
            flushChord();
            return onRelease(vk);
        case Disp::ChordMember: {
            uint16_t owner = k.owner;
            if (keys_[owner].act.rule) stopAction(keys_[owner].act);
            for (KeySlot& other : keys_)
                if (other.disp == Disp::ChordMember && other.owner == owner)
                    other.disp = other.down ? Disp::Swallowed : Disp::None;
            return true;
        }
    }
    return false;
}

void Engine::fireChord(const Rule* r) {
    std::vector<uint16_t> members = std::move(chord_);
    chord_.clear();
    deadline_ = 0;
    uint16_t owner = members[0];
    for (uint16_t vk : members) {
        keys_[vk].disp = Disp::ChordMember;
        keys_[vk].owner = owner;
    }
    if (r->act.toggle) flipToggle(r);
    else keys_[owner].act = startAction(*r);
}

void Engine::flushChord() {
    std::vector<uint16_t> pending = std::move(chord_);
    chord_.clear();
    deadline_ = 0;
    for (uint16_t vk : pending) {
        resolveDual();
        pressNormal(vk, chordMods_, false);
    }
}

void Engine::resolveDual() {
    if (!dual_.vk) return;
    if (dual_.waitSecond) fireTap();
    else resolveHold();
}

// The key outlasted tap_ms, or another key was pressed while it was down.
void Engine::resolveHold() {
    Dual d = dual_;
    dual_ = {};
    deadline_ = 0;
    if (d.hold) {
        startBinding(d.vk, d.hold);
        return;
    }
    int score;
    if (const Rule* press = find(Trigger::Press, d.vk, d.mods, &score)) {
        startBinding(d.vk, press);
    } else {
        keys_[d.vk].disp = Disp::Passed;
        Batch b(out_);
        b.key(d.vk, true);
    }
}

void Engine::fireTap() {
    Dual d = dual_;
    dual_ = {};
    deadline_ = 0;
    if (d.tap) {
        pulse(d.tap);
        return;
    }
    int score;
    if (const Rule* press = find(Trigger::Press, d.vk, d.mods, &score)) {
        pulse(press);
    } else {
        Batch b(out_);
        b.key(d.vk, true);
        b.key(d.vk, false);
    }
}

void Engine::startBinding(uint16_t vk, const Rule* r) {
    KeySlot& k = keys_[vk];
    if (r->act.toggle) {
        flipToggle(r);
        k.disp = Disp::Swallowed;
    } else {
        k.act = startAction(*r);
        k.disp = Disp::Bound;
    }
}

void Engine::pulse(const Rule* r) {
    if (r->act.toggle) {
        flipToggle(r);
        return;
    }
    ActiveAction a = startAction(*r);
    stopAction(a);
}

void Engine::flipToggle(const Rule* r) {
    for (auto it = toggles_.begin(); it != toggles_.end(); ++it) {
        if (it->first != r) continue;
        stopAction(it->second);
        toggles_.erase(it);
        return;
    }
    toggles_.push_back({r, startAction(*r)});
}

Engine::ActiveAction Engine::startAction(const Rule& r) {
    ActiveAction s;
    s.rule = &r;
    const Action& a = r.act;
    switch (a.kind) {
        case Action::Block:
            break;
        case Action::Layer:
            ++layerRef_[a.layer];
            ++layerEpoch_;
            break;
        case Action::Hold: {
            uint8_t outMods = 0;
            for (uint16_t vk : a.holdKeys) outMods |= modClassOf(vk);
            Batch b(out_);
            releaseMods(b, r.trig.mods & ~outMods, s);
            for (uint16_t vk : a.holdKeys) {
                b.key(vk, true);
                ++synth_[vk];
            }
            break;
        }
        case Action::Sequence: {
            {
                Batch b(out_);
                releaseMods(b, r.trig.mods, s);
            }
            if (a.turbo) {
                s.task = exec_.submit(a.steps, true, a.periodUs, 0, now_);
            } else {
                uint32_t token = s.nRel ? ++nextToken_ : 0;
                s.task = exec_.submit(a.steps, false, 0, token, now_);
                if (s.task == 0) {
                    Batch b(out_);
                    restoreMods(b, s);
                } else if (token) {
                    pendingRestore_.push_back({token, s});
                }
                s.nRel = 0;
            }
            break;
        }
    }
    return s;
}

void Engine::stopAction(ActiveAction& s) {
    if (!s.rule) return;
    const Action& a = s.rule->act;
    switch (a.kind) {
        case Action::Block:
            break;
        case Action::Layer:
            if (layerRef_[a.layer] > 0) --layerRef_[a.layer];
            ++layerEpoch_;
            break;
        case Action::Hold: {
            Batch b(out_);
            for (size_t i = a.holdKeys.size(); i-- > 0;) {
                b.key(a.holdKeys[i], false);
                if (synth_[a.holdKeys[i]] > 0) --synth_[a.holdKeys[i]];
            }
            restoreMods(b, s);
            break;
        }
        case Action::Sequence:
            if (a.turbo) {
                exec_.cancel(s.task);
                Batch b(out_);
                restoreMods(b, s);
            }
            break;
    }
    s = {};
}

// "ctrl+h = left" must not come out as ctrl+left, so the trigger's modifiers are lifted for
// the duration of the action.
void Engine::releaseMods(Batch& b, uint8_t mask, ActiveAction& s) {
    for (uint16_t vk : kModVks) {
        uint8_t cls = modClassOf(vk);
        if (!(mask & cls) || !modDown(vk)) continue;
        if (cls & (kModAlt | kModWin)) {
            b.key(kMaskVk, true);
            b.key(kMaskVk, false);
        }
        b.key(vk, false);
        s.rel[s.nRel++] = vk;
    }
}

void Engine::restoreMods(Batch& b, ActiveAction& s) {
    for (uint8_t i = 0; i < s.nRel; ++i) {
        uint16_t vk = s.rel[i];
        if (!modDown(vk)) continue;  // the user let go of it in the meantime
        b.key(vk, true);
        if (modClassOf(vk) & (kModAlt | kModWin)) {
            b.key(kMaskVk, true);
            b.key(kMaskVk, false);
        }
    }
    s.nRel = 0;
}

void Engine::onTaskDone(uint32_t token) {
    for (auto it = pendingRestore_.begin(); it != pendingRestore_.end(); ++it) {
        if (it->first != token) continue;
        Batch b(out_);
        restoreMods(b, it->second);
        pendingRestore_.erase(it);
        return;
    }
}

}  // namespace kf
