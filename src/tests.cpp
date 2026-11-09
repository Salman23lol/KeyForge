// Tests for the config parser and the engine, driven with fake keys and a fake clock.
//
//   keyforge_tests                       run the tests
//   keyforge_tests --check <file>        report problems in a config file
//   keyforge_tests --probe <exe> <conf>  start KeyForge and time a real F24 -> F23 remap
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#include "addon.h"
#include "confdoc.h"
#include "config.h"
#include "default_config.h"
#include "engine.h"
#include "hookwatch.h"
#include "executor.h"
#include "importkeys.h"
#include "json.h"
#include "keys.h"

using namespace kf;

namespace {

int g_failed = 0, g_checks = 0;

void check(bool ok, const char* file, int line, const std::wstring& detail) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    wprintf(L"FAIL %hs:%d  %ls\n", file, line, detail.c_str());
}

#define EXPECT(cond) check((cond), __FILE__, __LINE__, L#cond)
#define EXPECT_OUT(t, expected)                                                         \
    do {                                                                                \
        std::wstring got_ = (t).take();                                                 \
        check(got_ == (expected), __FILE__, __LINE__,                                   \
              std::wstring(L"expected [") + (expected) + L"] got [" + got_ + L"]");     \
    } while (0)

// Records generated input as text: "+a" key down, "-a" key up, "c:x" typed character.
struct FakeOutput : IOutput {
    std::vector<std::wstring> log;
    Engine* engine = nullptr;

    void send(const OutEvent* ev, size_t n) override {
        for (size_t i = 0; i < n; ++i) {
            const OutEvent& e = ev[i];
            switch (e.type) {
                case OutEvent::Key: log.push_back((e.down ? L"+" : L"-") + keyName(e.vk)); break;
                case OutEvent::Char:
                    if (e.down) log.push_back(std::wstring(L"c:") + (wchar_t)e.vk);
                    break;
                case OutEvent::Move: log.push_back(L"move:" + std::to_wstring(e.a) + L"," + std::to_wstring(e.b)); break;
                case OutEvent::Scroll: log.push_back(L"scroll:" + std::to_wstring(e.a)); break;
                case OutEvent::HScroll: log.push_back(L"hscroll:" + std::to_wstring(e.a)); break;
            }
        }
    }
    void run(const std::wstring& what) override { log.push_back(L"run:" + what); }
    void command(int cmd, int arg) override {
        switch (cmd) {
            case CmdPause: engine->setPaused(!engine->paused()); break;
            case CmdProfile: engine->setProfile(arg); break;
            case CmdTaskDone: engine->onTaskDone((uint32_t)arg); break;
            default: log.push_back(L"cmd:" + std::to_wstring(cmd));
        }
    }
};

struct Rig {
    FakeOutput out;
    Executor exec{out};
    Engine engine{out, exec};
    std::shared_ptr<Config> cfg;
    int64_t now = 1000000;

    explicit Rig(const wchar_t* text) {
        out.engine = &engine;
        cfg = parseConfig(text);
        for (const std::wstring& e : cfg->errors) wprintf(L"  config: %ls\n", e.c_str());
        engine.setConfig(cfg);
    }
    bool down(const wchar_t* key) { return engine.onKey(keyFromName(key), true, now); }
    bool up(const wchar_t* key) { return engine.onKey(keyFromName(key), false, now); }
    bool tap(const wchar_t* key) {
        bool swallowed = down(key);
        up(key);
        return swallowed;
    }
    void wait(int ms) {
        for (int i = 0; i < ms; ++i) {
            now += 1000;
            exec.runDue(now);
            if (engine.deadline() && now >= engine.deadline()) engine.onTimer(now);
        }
    }
    std::wstring take() {
        std::wstring s;
        for (const std::wstring& e : out.log) s += (s.empty() ? L"" : L" ") + e;
        out.log.clear();
        return s;
    }
};

void testRemapping() {
    {
        Rig t(L"up = down down");
        EXPECT(t.down(L"up"));
        EXPECT_OUT(t, L"+down -down +down -down");
        EXPECT(t.down(L"up"));  // keyboard auto-repeat fires it again
        EXPECT_OUT(t, L"+down -down +down -down");
        EXPECT(t.up(L"up"));
        EXPECT_OUT(t, L"");
        EXPECT(!t.down(L"left"));  // unrelated keys are left alone
        EXPECT(!t.up(L"left"));
    }
    {
        Rig t(L"pgdn = down*3");
        t.down(L"pgdn");
        EXPECT_OUT(t, L"+down -down +down -down +down -down");
    }
    {
        Rig t(L"capslock = esc");
        EXPECT(t.down(L"capslock"));
        EXPECT_OUT(t, L"+esc");
        t.down(L"capslock");
        EXPECT_OUT(t, L"+esc");  // held key keeps repeating
        EXPECT(t.up(L"capslock"));
        EXPECT_OUT(t, L"-esc");
    }
    {
        Rig t(L"f1 = ctrl+shift+t");
        t.down(L"f1");
        EXPECT_OUT(t, L"+lctrl +lshift +t");
        t.up(L"f1");
        EXPECT_OUT(t, L"-t -lshift -lctrl");
    }
    {
        Rig t(L"f2 = \"Hi\\n\"\nrwin = none");
        t.down(L"f2");
        EXPECT_OUT(t, L"c:H c:i +enter -enter");
        t.down(L"f2");
        EXPECT_OUT(t, L"");  // text is not repeated while the key is held
        t.up(L"f2");
        EXPECT(t.down(L"rwin"));
        EXPECT(t.up(L"rwin"));
        EXPECT_OUT(t, L"");
    }
}

void testModifiers() {
    {
        Rig t(L"ctrl+h = left");
        EXPECT(!t.down(L"h"));  // without ctrl the rule does not apply
        t.up(L"h");
        EXPECT(!t.down(L"lctrl"));
        EXPECT(t.down(L"h"));
        EXPECT_OUT(t, L"-lctrl +left");  // ctrl is lifted so the app sees plain Left
        EXPECT(t.up(L"h"));
        EXPECT_OUT(t, L"-left +lctrl");
        EXPECT(!t.up(L"lctrl"));
    }
    {
        Rig t(L"alt+h = left");
        t.down(L"lalt");
        t.down(L"h");
        EXPECT_OUT(t, L"+vke8 -vke8 -lalt +left");
        t.up(L"lalt");  // let go of alt first: it must not be pressed again afterwards
        t.up(L"h");
        EXPECT_OUT(t, L"-left");
    }
    {
        Rig t(L"ctrl+j = ctrl+left\nctrl+k = a b");
        t.down(L"lctrl");
        t.down(L"j");
        EXPECT_OUT(t, L"+lctrl +left");  // output wants ctrl too, so it stays down
        t.up(L"j");
        EXPECT_OUT(t, L"-left -lctrl");
        t.down(L"k");
        EXPECT_OUT(t, L"-lctrl +a -a +b -b +lctrl");
    }
    {
        Rig t(L"a = x\nshift+a = y");
        t.down(L"a");
        EXPECT_OUT(t, L"+x");
        t.up(L"a");
        t.take();
        t.down(L"rshift");
        t.down(L"a");
        EXPECT_OUT(t, L"-rshift +y");  // the more specific rule wins
    }
}

void testMacros() {
    {
        Rig t(L"f3 = a wait:50 b");
        t.down(L"f3");
        EXPECT_OUT(t, L"+a -a");
        t.up(L"f3");
        t.wait(49);
        EXPECT_OUT(t, L"");
        t.wait(2);
        EXPECT_OUT(t, L"+b -b");
    }
    {
        Rig t(L"f3 = down:lshift a up:lshift scroll:-3 move:4,-5 run:\"notepad.exe a b\"");
        t.down(L"f3");
        EXPECT_OUT(t, L"+lshift +a -a -lshift scroll:-3 move:4,-5");
        t.wait(1);
        EXPECT_OUT(t, L"run:notepad.exe a b");
    }
    {
        Rig t(L"[app:game.exe press:20]\nup = down*2");
        EXPECT(!t.down(L"up"));
        t.up(L"up");
        t.engine.setApp(L"game.exe");
        t.down(L"up");
        EXPECT_OUT(t, L"+down");
        t.wait(20);
        EXPECT_OUT(t, L"-down");
        t.wait(20);
        EXPECT_OUT(t, L"+down");
        t.wait(20);
        EXPECT_OUT(t, L"-down");
        t.wait(100);
        EXPECT_OUT(t, L"");
        t.down(L"up");  // still held: keyboard auto-repeat starts the next round
        EXPECT_OUT(t, L"+down");
        t.down(L"up");  // ...but not while a round is still playing
        EXPECT_OUT(t, L"");
        t.wait(20);
        EXPECT_OUT(t, L"-down");
    }
    {
        // Turbo holds the key for half of each period: 20 per second = 25 ms down, 25 ms up.
        Rig t(L"f7 = turbo@20: x");
        t.down(L"f7");
        EXPECT_OUT(t, L"+x");
        t.wait(24);
        EXPECT_OUT(t, L"");
        t.wait(1);
        EXPECT_OUT(t, L"-x");
        t.wait(25);
        EXPECT_OUT(t, L"+x");
    }
    {
        // A timed macro started with a modifier gives the modifier back when it ends.
        Rig t(L"ctrl+m = a wait:10 b");
        t.down(L"lctrl");
        t.down(L"m");
        EXPECT_OUT(t, L"-lctrl +a -a");
        t.wait(11);
        EXPECT_OUT(t, L"+b -b +lctrl");
    }
}

void testTapHold() {
    const wchar_t* cfg = L"tap:capslock = esc\nhold:capslock = layer:nav\n[layer:nav]\ni = up";
    {
        Rig t(cfg);
        EXPECT(t.down(L"capslock"));
        EXPECT_OUT(t, L"");
        EXPECT(t.up(L"capslock"));
        EXPECT_OUT(t, L"+esc -esc");
    }
    {
        Rig t(cfg);
        EXPECT(!t.down(L"i"));  // layer off: i is just i
        t.up(L"i");
        t.down(L"capslock");
        t.wait(210);
        EXPECT(t.down(L"i"));
        EXPECT_OUT(t, L"+up");
        t.up(L"i");
        EXPECT_OUT(t, L"-up");
        t.up(L"capslock");
        EXPECT_OUT(t, L"");
        EXPECT(!t.down(L"i"));
    }
    {
        Rig t(cfg);
        t.down(L"capslock");
        EXPECT(t.down(L"i"));  // another key pressed straight away settles it as a hold
        EXPECT_OUT(t, L"+up");
    }
    {
        // Only a tap rule: holding the key behaves like the ordinary key.
        Rig t(L"tap:f4 = x");
        t.down(L"f4");
        t.wait(210);
        EXPECT_OUT(t, L"+f4");
        EXPECT(!t.up(L"f4"));
    }
}

void testDoubleTap() {
    {
        Rig t(L"tap:f5 = a\ndouble:f5 = b");
        t.tap(L"f5");
        EXPECT_OUT(t, L"");
        t.wait(260);
        EXPECT_OUT(t, L"+a -a");
        t.tap(L"f5");
        t.wait(50);
        t.down(L"f5");
        EXPECT_OUT(t, L"+b");
        t.up(L"f5");
        EXPECT_OUT(t, L"-b");
    }
    {
        Rig t(L"double:f6 = b");
        EXPECT(!t.down(L"f6"));  // first tap is untouched, with no delay
        EXPECT(!t.up(L"f6"));
        t.wait(50);
        EXPECT(t.down(L"f6"));
        EXPECT_OUT(t, L"+b");
        EXPECT(t.up(L"f6"));
        EXPECT_OUT(t, L"-b");
        t.wait(400);
        EXPECT(!t.down(L"f6"));  // too slow to count as a double-tap
    }
}

void testChords() {
    const wchar_t* cfg = L"j&k = esc";
    {
        Rig t(cfg);
        EXPECT(t.down(L"j"));
        EXPECT_OUT(t, L"");
        EXPECT(t.down(L"k"));
        EXPECT_OUT(t, L"+esc");
        EXPECT(t.up(L"j"));
        EXPECT_OUT(t, L"-esc");
        EXPECT(t.up(L"k"));
        EXPECT_OUT(t, L"");
    }
    {
        Rig t(cfg);
        t.down(L"j");
        t.wait(45);
        EXPECT_OUT(t, L"+j");  // nobody joined: j is typed after all
        EXPECT(!t.up(L"j"));
    }
    {
        Rig t(cfg);
        t.down(L"j");
        EXPECT(!t.down(L"x"));
        EXPECT_OUT(t, L"+j");  // j comes out before the x that interrupted it
    }
    {
        Rig t(cfg);
        t.down(L"j");
        EXPECT(!t.up(L"j"));
        EXPECT_OUT(t, L"+j");
    }
    {
        Rig t(L"a&s&d = f12");
        t.down(L"a");
        t.down(L"s");
        EXPECT_OUT(t, L"");
        t.down(L"d");
        EXPECT_OUT(t, L"+f12");
    }
}

void testTurboAndToggle() {
    {
        Rig t(L"f7 = turbo@100: x");
        t.down(L"f7");
        EXPECT_OUT(t, L"+x");
        t.wait(5);
        EXPECT_OUT(t, L"-x");
        t.wait(5);
        EXPECT_OUT(t, L"+x");
        t.wait(2);
        t.up(L"f7");
        EXPECT_OUT(t, L"-x");  // stopping mid-press releases the key
        t.wait(100);
        EXPECT_OUT(t, L"");
    }
    {
        Rig t(L"f8 = toggle: w");
        t.tap(L"f8");
        EXPECT_OUT(t, L"+w");
        t.wait(500);
        t.tap(L"f8");
        EXPECT_OUT(t, L"-w");
    }
    {
        Rig t(L"f9 = toggle: turbo@100: click");
        t.tap(L"f9");
        t.wait(10);
        EXPECT_OUT(t, L"+lbutton -lbutton +lbutton");
        t.tap(L"f9");
        EXPECT_OUT(t, L"-lbutton");
        t.wait(100);
        EXPECT_OUT(t, L"");
    }
}

void testScopes() {
    Rig t(L"a = b\n[app:game.exe]\na = c\n[profile:work]\na = d\n[global]\nf1 = profile:work");
    t.tap(L"a");
    EXPECT_OUT(t, L"+b -b");
    t.engine.setApp(L"game.exe");
    t.tap(L"a");
    EXPECT_OUT(t, L"+c -c");
    t.engine.setApp(L"other.exe");
    t.tap(L"f1");  // switch profile from a key
    t.tap(L"a");
    EXPECT_OUT(t, L"+d -d");
    t.engine.setApp(L"game.exe");
    t.tap(L"a");
    EXPECT_OUT(t, L"+c -c");  // a rule for the focused app beats a profile rule
}

void testPause() {
    Rig t(L"f9 = x\nctrl+alt+f12 = do:pause");
    t.down(L"lctrl");
    t.down(L"lalt");
    EXPECT(t.tap(L"f12"));
    EXPECT(t.engine.paused());
    t.up(L"lalt");
    t.up(L"lctrl");
    t.take();
    EXPECT(!t.tap(L"f9"));  // paused: every ordinary rule is off
    EXPECT_OUT(t, L"");
    t.down(L"lctrl");
    t.down(L"lalt");
    EXPECT(t.tap(L"f12"));  // ...but the pause key still works
    EXPECT(!t.engine.paused());
    t.up(L"lalt");
    t.up(L"lctrl");
    t.take();
    EXPECT(t.tap(L"f9"));
    EXPECT_OUT(t, L"+x -x");
}

// Names of the keys held right now, as the window's live view lists them.
std::wstring heldNames(const Engine& e) {
    std::wstring s;
    for (uint16_t vk : e.heldKeys().list()) s += (s.empty() ? L"" : L" ") + keyName(vk);
    return s;
}

std::wstring joined(const std::vector<std::wstring>& v) {
    std::wstring s;
    for (const std::wstring& x : v) s += (s.empty() ? L"" : L",") + x;
    return s;
}

void testKeyNames() {
    // Every key code has a name that reads back to the same key.
    for (unsigned vk = 1; vk < 256; ++vk) {
        std::wstring name = keyName((uint16_t)vk);
        EXPECT(!name.empty());
        EXPECT(keyFromName(name) == vk);
        if (keyFromName(name) != vk) wprintf(L"  vk %02x -> [%ls] -> %02x\n", vk, name.c_str(), keyFromName(name));
    }
    EXPECT(keyName(VK_LCONTROL) == L"lctrl");
    EXPECT(keyName('K') == L"k");
    EXPECT(keyName(VK_F5) == L"f5");
    EXPECT(keyName(VK_ESCAPE) == L"esc");

    // The held-key set: set, clear, list order (modifiers first), bounds.
    KeyBits bits;
    EXPECT(bits.list().empty());
    bits.set('K', true);
    bits.set(VK_LCONTROL, true);
    bits.set(VK_F24, true);
    bits.set(255, true);
    bits.set(300, true);  // out of range: ignored
    EXPECT(bits.test('K') && bits.test(255) && !bits.test(300) && !bits.test('J'));
    std::vector<uint16_t> keys = bits.list();
    EXPECT(keys.size() == 4 && keys[0] == VK_LCONTROL && keys[1] == 'K' && keys[2] == VK_F24 && keys[3] == 255);
    bits.set('K', false);
    bits.set('K', false);
    EXPECT(!bits.test('K') && bits.list().size() == 3);
    for (unsigned vk = 0; vk < 256; ++vk) bits.set((uint16_t)vk, true);
    EXPECT(bits.list().size() == 255);  // 0 is not a key
}

void testLiveState() {
    {
        Rig t(L"a = b\nf1 = none");
        EXPECT(t.engine.seen() == 0 && t.engine.remapped() == 0 && heldNames(t.engine).empty());
        t.down(L"c");  // passed through: seen, held, not remapped
        EXPECT(t.engine.seen() == 1 && t.engine.remapped() == 0);
        EXPECT(heldNames(t.engine) == L"c");
        t.down(L"a");  // remapped
        EXPECT(t.engine.seen() == 2 && t.engine.remapped() == 1);
        EXPECT(heldNames(t.engine) == L"a c");  // the real keys, not what was sent
        t.down(L"lctrl");
        EXPECT(heldNames(t.engine) == L"lctrl a c");  // modifiers first
        t.down(L"a");  // auto-repeat counts as an event too
        EXPECT(t.engine.seen() == 4 && t.engine.remapped() == 2);
        t.up(L"a");
        EXPECT(t.engine.seen() == 5 && t.engine.remapped() == 3);
        EXPECT(heldNames(t.engine) == L"lctrl c");
        t.up(L"c");
        t.up(L"lctrl");
        EXPECT(heldNames(t.engine).empty());
        EXPECT(t.engine.seen() == 7 && t.engine.remapped() == 3);
        t.tap(L"f1");  // blocked key: both events swallowed
        EXPECT(t.engine.seen() == 9 && t.engine.remapped() == 5);
        EXPECT(t.engine.heldKeys().list().empty());
        t.up(L"x");  // a release of a key never seen going down is still an event
        EXPECT(t.engine.seen() == 10 && t.engine.remapped() == 5);
        EXPECT(t.engine.heldKeys().list().empty());
    }
    {
        // Held-back keys (tap/hold) count as swallowed, then the key is replayed by the engine.
        Rig t(L"tap:capslock = esc\nhold:capslock = layer:nav\n[layer:nav]\ni = up");
        EXPECT(t.engine.activeLayers().empty());
        uint32_t epoch0 = t.engine.layerEpoch();
        EXPECT(t.down(L"capslock"));
        EXPECT(heldNames(t.engine) == L"capslock");
        EXPECT(t.engine.remapped() == 1 && t.engine.seen() == 1);
        t.wait(250);  // hold decided: layer on
        EXPECT(joined(t.engine.activeLayers()) == L"nav");
        EXPECT(t.engine.layerEpoch() != epoch0);
        uint32_t epoch1 = t.engine.layerEpoch();
        EXPECT(t.engine.layerEpoch() == epoch1);  // stable while nothing changes
        EXPECT(t.down(L"i"));
        t.up(L"i");
        EXPECT(heldNames(t.engine) == L"capslock");
        EXPECT(t.engine.layerEpoch() == epoch1);  // using the layer does not change it
        t.up(L"capslock");
        EXPECT(t.engine.activeLayers().empty());
        EXPECT(t.engine.layerEpoch() != epoch1);
        EXPECT(heldNames(t.engine).empty());
    }
    {
        // Two layers, in config order; toggled layers; pause and config reload clear them.
        Rig t(L"f1 = toggle: layer:one\nf2 = layer:two\nf3 = layer:one\n[layer:one]\na = x\n[layer:two]\nb = y");
        t.tap(L"f1");
        EXPECT(joined(t.engine.activeLayers()) == L"one");
        t.down(L"f2");
        EXPECT(joined(t.engine.activeLayers()) == L"one,two");
        t.up(L"f2");
        EXPECT(joined(t.engine.activeLayers()) == L"one");
        t.tap(L"f1");  // toggled off again
        EXPECT(t.engine.activeLayers().empty());
        t.tap(L"f1");
        t.down(L"f2");
        EXPECT(t.engine.activeLayers().size() == 2);
        uint32_t epoch = t.engine.layerEpoch();
        t.engine.setPaused(true);  // releases everything
        EXPECT(t.engine.activeLayers().empty());
        EXPECT(t.engine.layerEpoch() != epoch);
        t.engine.setPaused(false);
        t.up(L"f2");  // the real key is still down from before the pause
        t.tap(L"f3");  // pulse of a held layer: on and straight off
        EXPECT(t.engine.activeLayers().empty());

        t.down(L"f2");
        EXPECT(t.engine.activeLayers().size() == 1);
        t.engine.setConfig(parseConfig(L"a = b"));  // layers are gone with the old config
        EXPECT(t.engine.activeLayers().empty());
    }
}

void testConfigErrors() {
    auto cfg = parseConfig(L"a = b\nfoo = bar\nf1 = wait:abc\n[nonsense]\nc = d\n[global]\nf2 = toggle: a b\nlbutton = a");
    EXPECT(cfg->rules.size() == 1);
    EXPECT(cfg->errors.size() == 5);
    EXPECT(!cfg->errors.empty() && cfg->errors[0].rfind(L"line 2:", 0) == 0);

    std::wstring def = utf8ToWide(kDefaultConfig, sizeof(kDefaultConfig) - 1);
    cfg = parseConfig(def);
    for (const std::wstring& e : cfg->errors) wprintf(L"  default config: %ls\n", e.c_str());
    EXPECT(cfg->errors.empty());
    EXPECT(cfg->rules.size() == 1);

    // Switch on every commented-out example and make sure each one is valid.
    std::wstring all;
    size_t start = 0;
    while (start < def.size()) {
        size_t end = def.find(L'\n', start);
        if (end == std::wstring::npos) end = def.size();
        std::wstring line = def.substr(start, end - start);
        if (line.size() > 2 && line[0] == L'#' && line[1] == L' ' && line[2] != L' ' &&
            (line[2] == L'[' || line.find(L" = ") != std::wstring::npos))
            line = line.substr(2);
        all += line + L"\n";
        start = end + 1;
    }
    cfg = parseConfig(all);
    for (const std::wstring& e : cfg->errors) wprintf(L"  default config examples: %ls\n", e.c_str());
    EXPECT(cfg->errors.empty());
    EXPECT(cfg->rules.size() > 30);
}

// The window edits keyforge.conf through ConfDoc, one line at a time.
void testConfDoc() {
    std::wstring def = utf8ToWide(kDefaultConfig, sizeof(kDefaultConfig) - 1);
    ConfDoc doc;
    doc.parse(def);
    EXPECT(doc.text() == def);  // untouched text survives exactly

    std::vector<DocRule> rules = doc.rules();
    int on = 0;
    const DocRule* upRule = nullptr;
    const DocRule* layerRule = nullptr;
    for (const DocRule& r : rules) {
        on += r.enabled;
        if (r.trigger == L"up" && r.section == L"global") upRule = &r;
        if (r.trigger == L"i") layerRule = &r;
    }
    EXPECT(rules.size() > 30);
    EXPECT(on == 1);  // only the pause hotkey
    EXPECT(upRule && upRule->action == L"down down" && upRule->note == L"one press becomes two presses");
    EXPECT(layerRule && layerRule->section == L"layer:nav" && layerRule->headerCommented);
    if (!upRule || !layerRule) return;

    // Ticking examples switches them on, including the section header they sit under.
    doc.setEnabled(*upRule, true);
    doc.setEnabled(*layerRule, true);
    auto cfg = parseConfig(doc.text());
    EXPECT(cfg->errors.empty());
    EXPECT(cfg->rules.size() == 3);
    EXPECT(cfg->layers.size() == 1 && cfg->rules.back().layer == 0);

    doc.add(L"global", L"f4", L"x*3", L"mine");
    doc.add(L"app:game.exe press:20", L"up", L"down*2", L"");
    cfg = parseConfig(doc.text());
    EXPECT(cfg->errors.empty());
    EXPECT(cfg->rules.size() == 5);
    EXPECT(cfg->rules.back().app == 0 && !cfg->rules.back().act.steps->empty());

    rules = doc.rules();
    const DocRule* mine = nullptr;
    for (const DocRule& r : rules)
        if (r.note == L"mine") mine = &r;
    EXPECT(mine && mine->enabled && mine->section == L"global");
    if (!mine) return;
    DocRule copy = *mine;
    doc.update(copy, L"global", L"f4", L"\"hi\"", L"mine");
    doc.setEnabled(copy, false);
    cfg = parseConfig(doc.text());
    EXPECT(cfg->errors.empty() && cfg->rules.size() == 4);
    for (const DocRule& r : doc.rules())
        if (r.note == L"mine") {
            EXPECT(!r.enabled && r.action == L"\"hi\"");
            doc.remove(r);
            break;
        }
    for (const DocRule& r : doc.rules()) EXPECT(r.note != L"mine");

    EXPECT(ConfDoc::validate(L"global", L"f1", L"esc").empty());
    EXPECT(!ConfDoc::validate(L"global", L"f1", L"nosuchkey").empty());
    EXPECT(!ConfDoc::validate(L"global", L"", L"esc").empty());

    // Every form the dialog can produce reads back as the same form.
    const ActionForm forms[] = {
        {AkKey, L"ctrl+c", 0},    {AkRepeat, L"down", 2},     {AkText, L"C:\\new \"x\"", 0},
        {AkTurbo, L"click", 30},  {AkToggle, L"w", 0},        {AkToggleTurbo, L"click", 15},
        {AkDisable, L"", 0},      {AkRun, L"C:\\Program Files\\a.exe", 0},
        {AkLayer, L"nav", 0},     {AkProfile, L"gaming", 0},  {AkPause, L"", 0},
        {AkCustom, L"a wait:50 b", 0}, {AkRepeat, L"down", 3, 80},
        {AkCustom, L"a wait:50 b", 0, 55},
    };
    for (const ActionForm& f : forms) {
        std::wstring text = buildAction(f);
        ActionForm back = classifyAction(text);
        check(back.kind == f.kind && back.value == f.value && back.number == f.number &&
                  back.pressMs == f.pressMs,
              __FILE__, __LINE__,
              L"action round trip: " + text);
        check(ConfDoc::validate(L"global", L"f1", text).empty(), __FILE__, __LINE__, L"action is valid: " + text);
    }
    EXPECT(ConfDoc::validate(L"global", L"f1", L"press:80 down*2").empty());
    EXPECT(!ConfDoc::validate(L"global", L"f1", L"press:80 down").empty());
    EXPECT(!ConfDoc::validate(L"global", L"f1", L"press:1001 down*2").empty());
    EXPECT(describeAction(L"press:80 down*2") == L"Press Down 2 times (80 ms presses)");

    auto timed = parseConfig(L"[settings]\npress_ms = 25\n[global]\nf1 = press:80 down*2\nf2 = down*2\n");
    EXPECT(timed->errors.empty() && timed->rules.size() == 2);
    if (timed->rules.size() == 2) {
        for (size_t i = 0; i < timed->rules.size(); ++i) {
            std::vector<int> waits;
            for (const Step& step : *timed->rules[i].act.steps)
                if (step.type == Step::Wait) waits.push_back(step.a);
            EXPECT(waits.size() == 3);
            for (int wait : waits) EXPECT(wait == (i == 0 ? 80 : 25));
        }
    }
    EXPECT(classifyAction(L"down down").kind == AkRepeat && classifyAction(L"down down").number == 2);
    EXPECT(buildTrigger(classifyTrigger(L"tap:capslock")) == L"tap:capslock");
    EXPECT(classifyTrigger(L"j&k").kind == TkChord);
    EXPECT(describeTrigger(L"ctrl+alt+f12") == L"Ctrl + Alt + F12");
    EXPECT(describeAction(L"down*2") == L"Press Down 2 times");
}

// The two changes only the web window makes: copying a rule and writing one setting.
void testConfDocWindow() {
    const std::wstring pad(14, L' ');
    ConfDoc doc;
    doc.parse(L"# top\n[settings]\ntap_ms = 200" + pad + L"# hold\npress_ms=40\n\n[global]\nup=down down   # twice\n# f1 = esc\n");
    std::vector<DocRule> rules = doc.rules();
    EXPECT(rules.size() == 2);
    if (rules.size() != 2) return;

    // The copy sits on the next line, switched off, whatever the original's spacing.
    doc.duplicate(rules[0]);
    rules = doc.rules();
    EXPECT(rules.size() == 3);
    if (rules.size() != 3) return;
    EXPECT(rules[0].enabled && !rules[1].enabled && rules[1].line == rules[0].line + 1);
    EXPECT(rules[1].trigger == L"up" && rules[1].action == L"down down" && rules[1].note == L"twice");
    EXPECT(rules[1].section == L"global" && rules[2].trigger == L"f1");
    doc.duplicate(rules[2]);
    rules = doc.rules();
    EXPECT(rules.size() == 4 && !rules.back().enabled && rules.back().trigger == L"f1");
    EXPECT(parseConfig(doc.text())->rules.size() == 1);

    // An existing setting keeps its line, its spacing and its comment.
    doc.setSetting(L"tap_ms", L"350");
    EXPECT(doc.text().find(L"\ntap_ms = 350" + pad + L"# hold\n") != std::wstring::npos);
    doc.setSetting(L"TAP_MS", L"1234");
    EXPECT(doc.text().find(L"\ntap_ms = 1234" + pad.substr(1) + L"# hold\n") != std::wstring::npos);
    doc.setSetting(L"press_ms", L"0");
    doc.setSetting(L"turbo_hz", L"30");  // a new one goes at the end of the section
    EXPECT(doc.text().find(L"\npress_ms=0\nturbo_hz = 30\n\n[global]\n") != std::wstring::npos);
    EXPECT(doc.text().rfind(L"# top\n[settings]\n", 0) == 0);
    auto cfg = parseConfig(doc.text());
    EXPECT(cfg->errors.empty() && cfg->tapMs == 1234 && cfg->pressMs == 0 && cfg->turboHz == 30);
    EXPECT(doc.rules().size() == 4);

    // Without a [settings] section one is added where it cannot capture existing rules.
    ConfDoc bare;
    bare.parse(L"up = down\r\n# [layer:nav]\r\n# i = up\r\n");
    bare.setSetting(L"Notifications", L"FALSE");
    EXPECT(bare.text() == L"up = down\r\n# [layer:nav]\r\n# i = up\r\n\r\n[settings]\r\nnotifications = false\r\n");
    EXPECT(bare.rules().size() == 2 && !parseConfig(bare.text())->notifications);
    bare.setSetting(L"notifications", L"true");
    EXPECT(bare.rules().size() == 2 && parseConfig(bare.text())->notifications);

    EXPECT(ConfDoc::checkSetting(L"tap_ms", L"200").empty());
    EXPECT(ConfDoc::checkSetting(L"tap_ms", L"20") == L"tap_ms must be a number from 50 to 2000");
    EXPECT(!ConfDoc::checkSetting(L"tap_ms", L"abc").empty());
    EXPECT(ConfDoc::checkSetting(L"press_ms", L"0").empty() && !ConfDoc::checkSetting(L"press_ms", L"1001").empty());
    EXPECT(ConfDoc::checkSetting(L"use_driver", L"false").empty() && !ConfDoc::checkSetting(L"use_driver", L"maybe").empty());
    EXPECT(ConfDoc::checkSetting(L"start_profile", L"gaming").empty() && !ConfDoc::checkSetting(L"start_profile", L"").empty());
    EXPECT(!ConfDoc::checkSetting(L"nosuch", L"1").empty());
    EXPECT(!ConfDoc::checkSetting(L"tap_ms", L"200\n[global]").empty());
    EXPECT(!ConfDoc::checkSetting(L"tap_ms = 1\nup", L"down").empty());
}

// The messages exchanged with the window's page (ui/BRIDGE.md).
void testJson() {
    JsonObject m;
    // (A raw string with escapes in it cannot sit inside EXPECT, which turns its argument into text.)
    const wchar_t* escaped =
        LR"J({"cmd":"saveRule","req":7,"id":-1,"on":true,"note":"a \"b\" \\ \/ \u00e9\n\ud83d\ude00","x":null})J";
    EXPECT(m.parse(escaped));
    EXPECT(m.str(L"cmd") == L"saveRule" && m.num(L"req") == 7 && m.num(L"id", 5) == -1 && m.flag(L"on"));
    EXPECT(m.str(L"note") == L"a \"b\" \\ / \x00e9\n\xd83d\xde00");
    EXPECT(m.has(L"x") && !m.has(L"y") && m.str(L"x", L"d") == L"d" && m.str(L"y", L"d") == L"d" && m.num(L"y", 3) == 3);

    // Types are read leniently, and anything nested is stepped over.
    EXPECT(m.parse(LR"J( { "id" : "12" , "enabled" : "false", "value": 250, "f": 1.5, "big": 1e3,
        "nested": {"a":[1,"]}",{}], "b":{}}, "list": [], "after": "ok", "id2": "x", "after": "last" } )J"));
    EXPECT(m.num(L"id") == 12 && !m.flag(L"enabled", true) && m.str(L"value") == L"250" && m.str(L"f") == L"1.5");
    EXPECT(m.num(L"big") == 1000 && m.num(L"id2", -1) == -1 && m.flag(L"value") && m.str(L"after") == L"last");
    EXPECT(m.find(L"nested") && m.find(L"nested")->type == JsonValue::Null);
    EXPECT(m.parse(L"{}") && !m.has(L"cmd"));

    for (const wchar_t* bad : {L"", L"[1]", L"\"x\"", L"{\"a\":}", L"{\"a\":\"x}", L"{\"a\":1} x", L"{\"a\":\"\\u12\"}",
                               L"{\"a\":1,}", L"{a:1}", L"{\"a\" 1}", L"{\"a\":[1,2}"})
        check(!m.parse(bad), __FILE__, __LINE__, std::wstring(L"malformed JSON is refused: ") + bad);

    const wchar_t* quoted = LR"J("a\"b\\c\n\r\t\u0001 \u00e9 \ud83d\ude00 </x>")J";
    EXPECT(jsonQuote(L"a\"b\\c\n\r\t\x01 \x00e9 \xd83d\xde00 </x>") == quoted);

    JsonWriter w;
    w.beginObject().str(L"type", L"state").flag(L"paused", false).num(L"profile", 2);
    w.beginArray(L"profiles").str(nullptr, L"default").str(nullptr, L"gaming").endArray();
    w.beginObject(L"settings").num(L"tap_ms", 200).flag(L"notifications", true).endObject();
    w.beginArray(L"rules").beginObject().num(L"id", 31).endObject().beginObject().endObject().endArray();
    w.beginArray(L"apps").endArray().endObject();
    EXPECT(w.text() == LR"J({"type":"state","paused":false,"profile":2,"profiles":["default","gaming"],)J"
                       LR"J("settings":{"tap_ms":200,"notifications":true},"rules":[{"id":31},{}],"apps":[]})J");

    // What is written reads back the same, and `req` is echoed in the type it came in.
    const std::wstring nasty = L"C:\\new \"x\"\t\x4e2d\x6587 \xd83d\xde00\n# = ]";
    EXPECT(m.parse(LR"J({"req":"r-1","n":7,"neg":-2.5,"b":true})J"));
    JsonWriter echo;
    echo.beginObject().str(L"error", nasty).value(L"req", *m.find(L"req")).value(L"n", *m.find(L"n"));
    echo.value(L"neg", *m.find(L"neg")).value(L"b", *m.find(L"b")).endObject();
    EXPECT(echo.text().find(LR"J(,"req":"r-1","n":7,"neg":-2.5,"b":true})J") != std::wstring::npos);
    EXPECT(m.parse(echo.text()) && m.str(L"error") == nasty && m.num(L"n") == 7);
}

// ---------------------------------------------------------------- live probe

int64_t qpcUs() {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e6 / (double)f.QuadPart);
}

std::atomic<int64_t> g_seenF23{0};
std::atomic<int> g_leakedF24{0};
HHOOK g_probeHook;

LRESULT CALLBACK probeHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        bool down = !(k->flags & LLKHF_UP);
        if (k->vkCode == VK_F23 && down) g_seenF23 = qpcUs();
        if (k->vkCode == VK_F24) ++g_leakedF24;
    }
    return CallNextHookEx(g_probeHook, code, wp, lp);
}

DWORD WINAPI probeThread(void* ready) {
    g_probeHook = SetWindowsHookExW(WH_KEYBOARD_LL, probeHook, GetModuleHandleW(nullptr), 0);
    SetEvent((HANDLE)ready);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    return 0;
}

void sendKey(WORD vk, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
}

// The probe's hook is installed before KeyForge starts, so KeyForge sits in front of it: the
// probe should never see F24 (swallowed) and should see the F23 KeyForge generates instead.
int probe(const wchar_t* exe, const wchar_t* conf) {
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CreateThread(nullptr, 0, probeThread, ready, 0, nullptr);
    WaitForSingleObject(ready, INFINITE);

    std::wstring cmd = std::wstring(L"\"") + exe + L"\" --no-elevate --config \"" + conf + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        wprintf(L"could not start %ls\n", exe);
        return 1;
    }
    Sleep(1500);

    std::vector<int64_t> latency;
    int missed = 0;
    for (int i = 0; i < 40; ++i) {
        g_seenF23 = 0;
        int64_t t0 = qpcUs();
        sendKey(VK_F24, true);
        for (int spin = 0; spin < 200 && !g_seenF23; ++spin) Sleep(1);
        if (g_seenF23) latency.push_back(g_seenF23 - t0);
        else ++missed;
        sendKey(VK_F24, false);
        Sleep(15);
    }

    if (HWND w = FindWindowW(L"KeyForgeTray", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(pi.hProcess, 3000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0);

    std::sort(latency.begin(), latency.end());
    wprintf(L"remapped %zu/40, missed %d, F24 events that leaked through: %d\n", latency.size(), missed, g_leakedF24.load());
    if (!latency.empty())
        wprintf(L"latency (send F24 -> F23 visible): min %lld us, median %lld us, max %lld us\n", latency.front(),
                latency[latency.size() / 2], latency.back());
    return missed == 0 && g_leakedF24 == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- game probe

// Reads the keyboard the two ways games do, and counts how many separate F23 presses each
// one notices: raw input (every event is delivered) and polling the key state once per
// frame (anything that starts and ends between two polls is invisible).
int g_rawPresses = 0;
bool g_rawDown = false;

LRESULT CALLBACK gameWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            raw.header.dwType == RIM_TYPEKEYBOARD && raw.data.keyboard.VKey == VK_F23) {
            bool down = !(raw.data.keyboard.Flags & RI_KEY_BREAK);
            if (down && !g_rawDown) ++g_rawPresses;
            g_rawDown = down;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int gameProbe(const wchar_t* exe, const wchar_t* conf) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = gameWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KeyForgeGameProbe";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"probe", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    RAWINPUTDEVICE rid{1, 6, RIDEV_INPUTSINK, hwnd};  // keyboard, delivered even without focus
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    std::wstring cmd = std::wstring(L"\"") + exe + L"\" --no-elevate --tray --config \"" + conf + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        wprintf(L"could not start %ls\n", exe);
        return 1;
    }
    Sleep(1500);

    const int trials = 10;
    const int frameUs[2] = {16667, 33333};  // 60 and 30 frames per second
    int polled[2] = {0, 0};
    for (int i = 0; i < trials; ++i) {
        bool was[2] = {false, false};
        int64_t start = qpcUs(), next[2] = {start, start + 5000};
        bool released = false;
        sendKey(VK_F24, true);
        while (qpcUs() - start < 700000) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            int64_t now = qpcUs();
            if (!released && now - start > 60000) sendKey(VK_F24, false), released = true;
            for (int f = 0; f < 2; ++f) {
                if (now < next[f]) continue;
                next[f] += frameUs[f];
                bool down = (GetAsyncKeyState(VK_F23) & 0x8000) != 0;
                if (down && !was[f]) ++polled[f];
                was[f] = down;
            }
            Sleep(1);
        }
    }

    if (HWND w = FindWindowW(L"KeyForgeTray", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(pi.hProcess, 3000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0);

    int want = trials * 2;
    wprintf(L"each of %d key presses should produce 2 presses (%d in total)\n", trials, want);
    wprintf(L"  raw input            saw %d\n", g_rawPresses);
    wprintf(L"  polling at 60 fps    saw %d\n", polled[0]);
    wprintf(L"  polling at 30 fps    saw %d\n", polled[1]);
    return g_rawPresses == want && polled[0] == want && polled[1] == want ? 0 : 1;
}


// ---- keys.json importer (Keyboard Mapper -> keyforge.conf)

// Builds the JSON of one remap / action in Keyboard Mapper's format.
std::wstring kmKey(const wchar_t* key, const wchar_t* mods = L"") {
    std::wstring m = mods;
    auto has = [&](wchar_t c) { return m.find(c) != std::wstring::npos ? L"true" : L"false"; };
    return std::wstring(L"{\"kind\":\"key\",\"key\":\"") + key + L"\",\"ctrl\":" + has(L'c') + L",\"shift\":" + has(L's') +
           L",\"alt\":" + has(L'a') + L",\"win\":" + has(L'w') + L"}";
}
std::wstring kmRemap(const wchar_t* from, const std::wstring& to, const wchar_t* onDouble = nullptr, bool enabled = true) {
    return std::wstring(L"{\"from\":\"") + from + L"\",\"to\":" + to + L",\"on_double\":" + (onDouble ? onDouble : L"null") +
           L",\"enabled\":" + (enabled ? L"true" : L"false") + L"}";
}
std::wstring kmProfile(const wchar_t* name, const wchar_t* apps, const std::wstring& remaps, const std::wstring& layers = L"",
                       bool enabled = true) {
    return std::wstring(L"{\"name\":\"") + name + L"\",\"apps\":[" + apps + L"],\"enabled\":" + (enabled ? L"true" : L"false") +
           L",\"remaps\":[" + remaps + L"],\"layers\":[" + layers + L"]}";
}
std::wstring kmFile(const std::wstring& profiles, bool enabled = true, int doubleMs = 250) {
    return std::wstring(L"{\"enabled\":") + (enabled ? L"true" : L"false") + L",\"double_tap_ms\":" + std::to_wstring(doubleMs) +
           L",\"profiles\":[" + profiles + L"]}";
}
// Everything the importer returns for one document.
struct Imported {
    bool ok = false;
    std::wstring conf;
    std::vector<std::wstring> notes;
    std::vector<std::wstring> lines;  // trimmed, non-empty lines of conf
    std::shared_ptr<Config> cfg;
    bool has(const std::wstring& line) const { return std::find(lines.begin(), lines.end(), line) != lines.end(); }
    bool noteHas(const std::wstring& part) const {
        for (const std::wstring& n : notes)
            if (n.find(part) != std::wstring::npos) return true;
        return false;
    }
    size_t indexOf(const std::wstring& line) const {
        return std::find(lines.begin(), lines.end(), line) - lines.begin();
    }
};
Imported doImport(const std::wstring& json) {
    Imported r;
    r.ok = importKeysJson(json, r.conf, r.notes);
    size_t start = 0;
    while (start <= r.conf.size()) {
        size_t end = r.conf.find(L'\n', start);
        std::wstring ln = textTrim(r.conf.substr(start, end == std::wstring::npos ? end : end - start));
        if (!ln.empty()) r.lines.push_back(ln);
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    r.cfg = parseConfig(r.conf);
    return r;
}
std::wstring single(const wchar_t* from, const std::wstring& to) {
    return kmFile(kmProfile(L"Default", L"", kmRemap(from, to)));
}

void testImportBasics() {
    // A plain remap goes to [global], with the last note a summary.
    Imported r = doImport(single(L"CapsLock", kmKey(L"Escape")));
    EXPECT(r.ok);
    EXPECT(r.has(L"[global]") && r.has(L"capslock = esc"));
    EXPECT(r.cfg->errors.empty());
    EXPECT(r.cfg->rules.size() == 1);
    EXPECT(!r.notes.empty() && r.notes.back() == L"Imported 1 remap, 0 layers; 0 skipped");

    // Modifiers, in a fixed order.
    r = doImport(single(L"F13", kmKey(L"T", L"cs")));
    EXPECT(r.has(L"f13 = ctrl+shift+t"));
    r = doImport(single(L"F13", kmKey(L"Delete", L"csaw")));
    EXPECT(r.has(L"f13 = ctrl+shift+alt+win+delete") && r.cfg->errors.empty());
    r = doImport(single(L"F13", kmKey(L"Left", L"a")));
    EXPECT(r.has(L"f13 = alt+left"));
    r = doImport(single(L"F13", kmKey(L"Left", L"w")));
    EXPECT(r.has(L"f13 = win+left"));

    // Block -> none, and the engine really swallows the key.
    r = doImport(single(L"Insert", L"{\"kind\":\"block\"}"));
    EXPECT(r.has(L"insert = none") && r.cfg->errors.empty());
    {
        Rig rig(r.conf.c_str());
        EXPECT(rig.cfg->rules.size() == 1 && rig.cfg->rules[0].act.kind == Action::Block);
    }

    // Double tap: an extra double: line, same state as the remap.
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"CapsLock", kmKey(L"Escape"), kmKey(L"Tab", L"c").c_str()))));
    EXPECT(r.has(L"capslock = esc") && r.has(L"double:capslock = ctrl+tab"));
    EXPECT(r.cfg->rules.size() == 2 && r.cfg->errors.empty());
    EXPECT(r.notes.back() == L"Imported 1 remap, 0 layers; 0 skipped");

    // double_tap_ms -> [settings] double_ms.
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))), true, 400));
    EXPECT(r.has(L"[settings]") && r.has(L"double_ms = 400") && r.cfg->doubleMs == 400);
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))), true, 0));
    EXPECT(!r.has(L"double_ms = 0") && r.cfg->doubleMs == 250 && r.noteHas(L"double_tap_ms"));
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))), true, 99999));
    EXPECT(r.has(L"double_ms = 2000") && r.cfg->errors.empty() && r.noteHas(L"2000"));

    // The top-level enabled flag only produces a note.
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))), false));
    EXPECT(r.has(L"a = b") && r.noteHas(L"switched off") && r.notes.back() == L"Imported 1 remap, 0 layers; 0 skipped");
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))), true));
    EXPECT(!r.noteHas(L"switched off") && r.notes.size() == 1);

    // Missing optional fields use their defaults (serde defaults).
    r = doImport(L"{\"profiles\":[{\"name\":\"Default\",\"remaps\":[{\"from\":\"A\",\"to\":{\"kind\":\"key\",\"key\":\"B\"}}]}]}");
    EXPECT(r.ok && r.has(L"a = b") && r.cfg->errors.empty());
    // An empty document is fine too.
    r = doImport(L"{\"profiles\":[]}");
    EXPECT(r.ok && r.cfg->rules.empty() && r.notes.back() == L"Imported 0 remaps, 0 layers; 0 skipped");

    // Not Keyboard Mapper's file at all.
    for (const wchar_t* bad : {L"", L"nonsense", L"[1,2]", L"{\"a\":1}", L"{\"profiles\":5}", L"{\"profiles\":["}) {
        r = doImport(bad);
        check(!r.ok && r.conf.empty() && !r.notes.empty(), __FILE__, __LINE__, std::wstring(L"refused: ") + bad);
    }

    // Unicode whitespace around names and the BOM-less UTF-16 text pass through the reader.
    r = doImport(L"  \n{ \"profiles\" : [ { \"name\" : \"Default\" , \"remaps\" : [ { \"from\" : \"A\" , \"to\" : { \"kind\" : \"key\" , \"key\" : \"B\" } } ] } ] }\n");
    EXPECT(r.ok && r.has(L"a = b"));
}

void testImportKeyNames() {
    struct Case {
        const wchar_t* km;
        const wchar_t* kf;
    };
    // Every key family of Keyboard Mapper's list, as trigger and as key action.
    const Case cases[] = {
        // letters and digits
        {L"A", L"a"}, {L"Z", L"z"}, {L"q", L"q"}, {L"0", L"0"}, {L"9", L"9"},
        // function keys
        {L"F1", L"f1"}, {L"F12", L"f12"}, {L"F13", L"f13"}, {L"F24", L"f24"},
        // punctuation
        {L"Backtick", L"backtick"}, {L"Minus", L"minus"}, {L"Equals", L"equals"}, {L"LeftBracket", L"lbracket"},
        {L"RightBracket", L"rbracket"}, {L"Backslash", L"backslash"}, {L"Semicolon", L"semicolon"},
        {L"Quote", L"quote"}, {L"Comma", L"comma"}, {L"Period", L"period"}, {L"Slash", L"slash"},
        // control keys
        {L"Escape", L"esc"}, {L"Tab", L"tab"}, {L"CapsLock", L"capslock"}, {L"Enter", L"enter"}, {L"Space", L"space"},
        {L"Backspace", L"backspace"},
        // modifiers
        {L"LeftShift", L"lshift"}, {L"RightShift", L"rshift"}, {L"LeftCtrl", L"lctrl"}, {L"RightCtrl", L"rctrl"},
        {L"LeftAlt", L"lalt"}, {L"RightAlt", L"ralt"}, {L"LeftWin", L"lwin"}, {L"RightWin", L"rwin"}, {L"Menu", L"apps"},
        // navigation
        {L"Insert", L"insert"}, {L"Delete", L"delete"}, {L"Home", L"home"}, {L"End", L"end"}, {L"PageUp", L"pgup"},
        {L"PageDown", L"pgdn"}, {L"Up", L"up"}, {L"Down", L"down"}, {L"Left", L"left"}, {L"Right", L"right"},
        // numpad
        {L"Numpad0", L"numpad0"}, {L"Numpad5", L"numpad5"}, {L"Numpad9", L"numpad9"}, {L"NumpadMultiply", L"numpadmul"},
        {L"NumpadAdd", L"numpadadd"}, {L"NumpadSubtract", L"numpadsub"}, {L"NumpadDecimal", L"numpaddot"},
        {L"NumpadDivide", L"numpaddiv"}, {L"NumLock", L"numlock"},
        // misc
        {L"PrintScreen", L"printscreen"}, {L"ScrollLock", L"scrolllock"}, {L"Pause", L"pausebreak"},
        // media and browser
        {L"VolumeMute", L"mute"}, {L"VolumeDown", L"volumedown"}, {L"VolumeUp", L"volumeup"}, {L"MediaNext", L"nexttrack"},
        {L"MediaPrev", L"prevtrack"}, {L"MediaStop", L"stopmedia"}, {L"MediaPlayPause", L"playpause"},
        {L"BrowserBack", L"browserback"}, {L"BrowserForward", L"browserforward"},
        // keys KeyForge has no name for go through vkNN
        {L"BrowserRefresh", L"vka8"}, {L"BrowserHome", L"vkac"}, {L"LaunchMail", L"vkb4"}, {L"LaunchCalculator", L"vkb7"},
        {L"VK_5D", L"vk5d"}, {L"VK_E5", L"vke5"}, {L"vk_ff", L"vkff"}, {L"VK_0A", L"vk0a"},
    };
    for (const Case& c : cases) {
        // As a trigger
        Imported r = doImport(single(c.km, kmKey(L"B")));
        std::wstring want = std::wstring(c.kf) + L" = b";
        check(r.ok && r.has(want), __FILE__, __LINE__, std::wstring(L"trigger ") + c.km + L" -> " + want);
        check(r.cfg->errors.empty() && r.cfg->rules.size() == 1, __FILE__, __LINE__, std::wstring(L"parses: ") + c.km);
        // As the sent key
        r = doImport(single(L"A", kmKey(c.km)));
        want = std::wstring(L"a = ") + c.kf;
        check(r.ok && r.has(want), __FILE__, __LINE__, std::wstring(L"action ") + c.km + L" -> " + want);
        check(r.cfg->errors.empty() && r.cfg->rules.size() == 1, __FILE__, __LINE__, std::wstring(L"parses: ") + c.km);
        check(r.notes.back() == L"Imported 1 remap, 0 layers; 0 skipped", __FILE__, __LINE__, std::wstring(L"nothing skipped: ") + c.km);
    }

    // The key names resolve to the right virtual keys, not just to something that parses.
    Imported r = doImport(single(L"PageUp", kmKey(L"Menu")));
    EXPECT(r.cfg->rules.size() == 1 && r.cfg->rules[0].trig.vk == VK_PRIOR);
    EXPECT(r.cfg->rules[0].act.holdKeys.size() == 1 && r.cfg->rules[0].act.holdKeys[0] == VK_APPS);
    r = doImport(single(L"VK_5D", kmKey(L"LaunchCalculator")));
    EXPECT(r.cfg->rules[0].trig.vk == 0x5D && r.cfg->rules[0].act.holdKeys[0] == 0xB7);
    r = doImport(single(L"Numpad7", kmKey(L"NumpadDecimal")));
    EXPECT(r.cfg->rules[0].trig.vk == VK_NUMPAD7 && r.cfg->rules[0].act.holdKeys[0] == VK_DECIMAL);

    // Case does not matter, as in Keyboard Mapper.
    r = doImport(single(L"capslock", kmKey(L"ESCAPE")));
    EXPECT(r.has(L"capslock = esc"));
    r = doImport(single(L"pageup", kmKey(L"f5")));
    EXPECT(r.has(L"pgup = f5"));

    // Keys that cannot be carried over are skipped with a note, and the rest still come through.
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"NoSuchKey", kmKey(L"B")) + L"," + kmRemap(L"A", kmKey(L"Nope")) + L"," +
                                                       kmRemap(L"VK_1234", kmKey(L"B")) + L"," + kmRemap(L"C", kmKey(L"D")))));
    EXPECT(r.ok && r.has(L"c = d") && r.cfg->rules.size() == 1 && r.cfg->errors.empty());
    EXPECT(r.noteHas(L"NoSuchKey") && r.noteHas(L"Nope") && r.noteHas(L"VK_1234"));
    EXPECT(r.notes.back() == L"Imported 1 remap, 0 layers; 3 skipped");
    EXPECT(!r.has(L"[global]") || r.has(L"c = d"));

    // A remap without a source key or without an action.
    r = doImport(L"{\"profiles\":[{\"name\":\"Default\",\"remaps\":[{\"to\":{\"kind\":\"block\"}},{\"from\":\"A\"},{\"from\":\"B\",\"to\":{\"kind\":\"mystery\"}}]}]}");
    EXPECT(r.ok && r.cfg->rules.empty() && r.notes.back() == L"Imported 0 remaps, 0 layers; 3 skipped");
}

void testImportText() {
    // Text is quoted the way the config file reads it back.
    Imported r = doImport(single(L"F13", L"{\"kind\":\"text\",\"text\":\"hello world\"}"));
    EXPECT(r.has(L"f13 = \"hello world\"") && r.cfg->errors.empty());
    EXPECT(r.cfg->rules.size() == 1 && r.cfg->rules[0].act.steps && r.cfg->rules[0].act.steps->size() == 1 &&
           (*r.cfg->rules[0].act.steps)[0].type == Step::Text && (*r.cfg->rules[0].act.steps)[0].text == L"hello world");

    // Quotes, backslashes, newlines, tabs and '#' / '=' inside the text survive a round trip.
    struct Case {
        const wchar_t* json;  // the text, as a JSON string body
        const wchar_t* want;  // what the engine should type
    };
    const Case cases[] = {
        {L"say \\\"hi\\\"", L"say \"hi\""},
        {L"C:\\\\dir\\\\file", L"C:\\dir\\file"},
        {L"line1\\nline2", L"line1\nline2"},
        {L"a\\tb", L"a\tb"},
        {L"crlf\\r\\nend", L"crlf\nend"},
        {L"# not a comment = 1", L"# not a comment = 1"},
        {L"[global]", L"[global]"},
        {L"trailing backslash\\\\", L"trailing backslash\\"},
        {L"\\\\n is not a newline", L"\\n is not a newline"},
        {L"\\\"\\\\\\\"", L"\"\\\""},
        {L"caf\\u00e9 \\ud83d\\ude00", L"caf\x00e9 \xd83d\xde00"},
        {L"  spaces  kept  ", L"  spaces  kept  "},
    };
    for (const Case& c : cases) {
        std::wstring doc = single(L"F13", std::wstring(L"{\"kind\":\"text\",\"text\":\"") + c.json + L"\"}");
        r = doImport(doc);
        std::wstring got;
        if (r.cfg->rules.size() == 1 && r.cfg->rules[0].act.steps && r.cfg->rules[0].act.steps->size() == 1)
            got = (*r.cfg->rules[0].act.steps)[0].text;
        check(r.ok && r.cfg->errors.empty() && r.cfg->rules.size() == 1 && got == c.want, __FILE__, __LINE__,
              std::wstring(L"text round trip of ") + c.json + L" gave [" + got + L"] from [" + r.conf + L"]");
    }
    // One physical line per rule, whatever the text holds.
    r = doImport(single(L"F13", L"{\"kind\":\"text\",\"text\":\"a\\nb\\nc\"}"));
    EXPECT(r.has(L"f13 = \"a\\nb\\nc\""));

    // The window can edit what the importer wrote (it reads the same lines).
    ConfDoc doc;
    doc.parse(r.conf);
    std::vector<DocRule> rules = doc.rules();
    EXPECT(rules.size() == 1 && rules[0].enabled && rules[0].trigger == L"f13" && rules[0].action == L"\"a\\nb\\nc\"" &&
           rules[0].section == L"global");

    // Control characters that cannot be typed are left out with a note.
    r = doImport(single(L"F13", L"{\"kind\":\"text\",\"text\":\"a\\u0001b\"}"));
    EXPECT(r.has(L"f13 = \"ab\"") && r.noteHas(L"control characters"));

    // Empty text is still a valid rule.
    r = doImport(single(L"F13", L"{\"kind\":\"text\",\"text\":\"\"}"));
    EXPECT(r.cfg->errors.empty());

    // A text action as the double-tap action.
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"F13", kmKey(L"A"), L"{\"kind\":\"text\",\"text\":\"x = \\\"1\\\" # y\"}"))));
    EXPECT(r.has(L"double:f13 = \"x = \\\"1\\\" # y\"") && r.cfg->errors.empty() && r.cfg->rules.size() == 2);
}

void testImportDisabled() {
    // Disabled remaps are commented out with "# " and the window shows them as switched-off rules.
    std::wstring remaps = kmRemap(L"A", kmKey(L"B")) + L"," + kmRemap(L"C", kmKey(L"D"), nullptr, false) + L"," +
                          kmRemap(L"F13", L"{\"kind\":\"block\"}", kmKey(L"Tab").c_str(), false);
    Imported r = doImport(kmFile(kmProfile(L"Default", L"", remaps)));
    EXPECT(r.has(L"a = b") && r.has(L"# c = d") && r.has(L"# f13 = none") && r.has(L"# double:f13 = tab"));
    EXPECT(!r.has(L"c = d") && r.cfg->errors.empty());
    EXPECT(r.cfg->rules.size() == 1);  // only the enabled one is live
    EXPECT(r.notes.back() == L"Imported 3 remaps, 0 layers; 0 skipped");

    ConfDoc doc;
    doc.parse(r.conf);
    std::vector<DocRule> rules = doc.rules();
    int off = 0, on = 0;
    for (const DocRule& d : rules) (d.enabled ? on : off)++;
    EXPECT(rules.size() == 4 && on == 1 && off == 3);
    for (const DocRule& d : rules) EXPECT(d.section == L"global");

    // A disabled profile: every line is off, and so is its header.
    Imported p = doImport(kmFile(kmProfile(L"Default", L"\"game.exe\"", kmRemap(L"A", kmKey(L"B")) + L"," + kmRemap(L"C", kmKey(L"D")),
                                           L"", false)));
    EXPECT(p.has(L"# [app:game.exe]") && p.has(L"# a = b") && p.has(L"# c = d"));
    EXPECT(!p.has(L"[app:game.exe]") && !p.has(L"a = b") && p.cfg->rules.empty() && p.cfg->errors.empty());
    doc.parse(p.conf);
    rules = doc.rules();
    EXPECT(rules.size() == 2 && !rules[0].enabled && !rules[1].enabled && rules[0].section == L"app:game.exe" && rules[0].headerCommented);
    // Switching a rule back on in the window revives its header too.
    doc.setEnabled(rules[0], true);
    EXPECT(parseConfig(doc.text())->rules.size() == 1 && parseConfig(doc.text())->errors.empty());

    // A section with a mix keeps a live header.
    EXPECT(r.has(L"[global]") && !r.has(L"# [global]"));

    // A disabled layer: its hold line and its rules are all off.
    std::wstring layer = L"{\"name\":\"nav\",\"trigger\":\"CapsLock\",\"tap_sends_original\":false,\"tap_action\":null,\"enabled\":false,"
                         L"\"remaps\":[" + kmRemap(L"H", kmKey(L"Left")) + L"]}";
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B")), layer)));
    EXPECT(r.has(L"# hold:capslock = layer:nav") && r.has(L"# h = left") && r.has(L"# [layer:nav]"));
    EXPECT(!r.has(L"hold:capslock = layer:nav") && r.cfg->rules.size() == 1 && r.cfg->errors.empty());
    EXPECT(r.notes.back() == L"Imported 2 remaps, 1 layer; 0 skipped");
}

void testImportProfiles() {
    // A profile with apps: one [app:exe] section per app, exe lower-cased, same rules in each.
    Imported r = doImport(kmFile(kmProfile(L"Editor", L"\"Code.EXE\",\"notepad.exe\"", kmRemap(L"CapsLock", kmKey(L"Escape")))));
    EXPECT(r.has(L"[app:code.exe]") && r.has(L"[app:notepad.exe]"));
    EXPECT(!r.has(L"[global]") && !r.has(L"[profile:editor]"));
    EXPECT(r.cfg->errors.empty() && r.cfg->rules.size() == 2);
    EXPECT(r.cfg->apps.size() == 2 && r.cfg->apps[0] == L"code.exe" && r.cfg->apps[1] == L"notepad.exe");
    EXPECT(r.cfg->rules[0].app == 0 && r.cfg->rules[1].app == 1);
    // Counted once per remap, not once per program.
    EXPECT(r.notes.back() == L"Imported 1 remap, 0 layers; 0 skipped");

    // The app rule is scoped: it fires in the app and not elsewhere.
    {
        Rig rig(r.conf.c_str());
        EXPECT(rig.cfg->rules.size() == 2);
    }

    // A duplicate program name is written once.
    r = doImport(kmFile(kmProfile(L"Editor", L"\"a.exe\",\"A.EXE\"", kmRemap(L"X", kmKey(L"Y")))));
    EXPECT(r.cfg->rules.size() == 1 && r.cfg->apps.size() == 1);

    // Default without apps -> [global]; "default" is matched without regard to case.
    r = doImport(kmFile(kmProfile(L"default", L"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.has(L"[global]") && r.has(L"a = b") && r.notes.size() == 1);

    // Another app-less profile -> [profile:name], with a note explaining it is not global.
    r = doImport(kmFile(kmProfile(L"Gaming", L"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.has(L"[profile:gaming]") && r.has(L"a = b") && !r.has(L"[global]"));
    EXPECT(r.cfg->profiles.size() == 2 && r.cfg->profiles[1] == L"gaming" && r.cfg->rules[0].profile == 1);
    EXPECT(r.noteHas(L"profile:gaming"));
    EXPECT(r.cfg->errors.empty());

    // Names with spaces and symbols still make a valid section header.
    r = doImport(kmFile(kmProfile(L"My Game (v2)!", L"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.has(L"[profile:my-game-v2]") && r.cfg->errors.empty() && r.cfg->rules.size() == 1);

    // Several profiles together, in order, each rule in its own section.
    std::wstring all = kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B"))) + L"," +
                       kmProfile(L"Chrome", L"\"chrome.exe\"", kmRemap(L"C", kmKey(L"D"))) + L"," +
                       kmProfile(L"Other", L"", kmRemap(L"E", kmKey(L"F")));
    r = doImport(kmFile(all));
    EXPECT(r.ok && r.cfg->errors.empty() && r.cfg->rules.size() == 3);
    EXPECT(r.indexOf(L"[global]") < r.indexOf(L"a = b") && r.indexOf(L"a = b") < r.indexOf(L"[app:chrome.exe]") &&
           r.indexOf(L"[app:chrome.exe]") < r.indexOf(L"c = d") && r.indexOf(L"c = d") < r.indexOf(L"[profile:other]"));
    EXPECT(r.cfg->rules[0].profile == -1 && r.cfg->rules[0].app == -1);
    EXPECT(r.cfg->rules[1].app == 0 && r.cfg->rules[2].profile == 1);
    EXPECT(r.notes.back() == L"Imported 3 remaps, 0 layers; 0 skipped");

    // Programs that cannot be written in a section header are skipped with a note.
    r = doImport(kmFile(kmProfile(L"P", L"\"my app.exe\",\"ok.exe\"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.has(L"[app:ok.exe]") && !r.has(L"[app:my app.exe]") && r.noteHas(L"my app.exe") && r.cfg->errors.empty());
    r = doImport(kmFile(kmProfile(L"P", L"\"my app.exe\"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.cfg->rules.empty() && r.noteHas(L"skipped") && r.notes.back() == L"Imported 0 remaps, 0 layers; 1 skipped");

    // Two profiles for the same program give two sections for it (the later rule wins on a clash).
    r = doImport(kmFile(kmProfile(L"One", L"\"x.exe\"", kmRemap(L"A", kmKey(L"B"))) + L"," + kmProfile(L"Two", L"\"x.exe\"", kmRemap(L"A", kmKey(L"C")))));
    EXPECT(r.cfg->errors.empty() && r.cfg->rules.size() == 2 && r.cfg->apps.size() == 1);

    // A profile with no remaps and no layers writes nothing.
    r = doImport(kmFile(kmProfile(L"Default", L"", L"")));
    EXPECT(r.cfg->rules.empty() && !r.has(L"[global]"));
}

void testImportLayers() {
    // hold: line in the profile section, [layer:name] section with the remaps.
    std::wstring nav = L"{\"name\":\"nav\",\"trigger\":\"CapsLock\",\"tap_sends_original\":true,\"tap_action\":null,\"enabled\":true,\"remaps\":[" +
                       kmRemap(L"H", kmKey(L"Left")) + L"," + kmRemap(L"J", kmKey(L"Down"), kmKey(L"End").c_str()) + L"]}";
    Imported r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B")), nav)));
    EXPECT(r.ok && r.cfg->errors.empty());
    EXPECT(r.has(L"hold:capslock = layer:nav") && r.has(L"[layer:nav]") && r.has(L"h = left") && r.has(L"j = down") &&
           r.has(L"double:j = end"));
    EXPECT(r.indexOf(L"[global]") < r.indexOf(L"hold:capslock = layer:nav") && r.indexOf(L"hold:capslock = layer:nav") < r.indexOf(L"[layer:nav]") &&
           r.indexOf(L"[layer:nav]") < r.indexOf(L"h = left"));
    EXPECT(r.cfg->layers.size() == 1 && r.cfg->layers[0] == L"nav");
    // tap_sends_original with no tap_action: no tap rule, so KeyForge sends the key itself on a tap.
    EXPECT(!r.has(L"tap:capslock = none"));
    int layerRules = 0, holdRules = 0;
    for (const Rule& rule : r.cfg->rules) {
        if (rule.layer == 0) ++layerRules;
        if (rule.trig.type == Trigger::Hold && rule.act.kind == Action::Layer && rule.act.layer == 0) ++holdRules;
    }
    EXPECT(layerRules == 3 && holdRules == 1);
    EXPECT(r.notes.back() == L"Imported 3 remaps, 1 layer; 0 skipped");

    // The layer works in the engine: hold CapsLock, press H, get Left.
    {
        Rig rig(r.conf.c_str());
        rig.down(L"capslock");
        rig.down(L"h");
        rig.up(L"h");
        rig.up(L"capslock");
        bool sawLeft = false;
        for (const std::wstring& e : rig.out.log) sawLeft = sawLeft || e == L"+left";
        EXPECT(sawLeft);
    }

    // tap_action with tap_sends_original -> tap:trigger = action.
    std::wstring tapLayer = L"{\"name\":\"fn\",\"trigger\":\"CapsLock\",\"tap_sends_original\":true,\"tap_action\":" + kmKey(L"Escape") +
                            L",\"enabled\":true,\"remaps\":[]}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", tapLayer)));
    EXPECT(r.has(L"hold:capslock = layer:fn") && r.has(L"tap:capslock = esc") && r.cfg->errors.empty());
    EXPECT(r.cfg->rules.size() == 2);
    {
        Rig rig(r.conf.c_str());
        rig.down(L"capslock");
        rig.up(L"capslock");
        bool sawEsc = false;
        for (const std::wstring& e : rig.out.log) sawEsc = sawEsc || e == L"+esc";
        EXPECT(sawEsc);
    }
    // ...and a text or modifier tap action.
    tapLayer = L"{\"name\":\"fn\",\"trigger\":\"Space\",\"tap_sends_original\":true,\"tap_action\":{\"kind\":\"text\",\"text\":\"a b\"},\"enabled\":true}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", tapLayer)));
    EXPECT(r.has(L"tap:space = \"a b\"") && r.cfg->errors.empty());
    tapLayer = L"{\"name\":\"fn\",\"trigger\":\"Space\",\"tap_sends_original\":true,\"tap_action\":" + kmKey(L"Tab", L"cs") + L",\"enabled\":true}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", tapLayer)));
    EXPECT(r.has(L"tap:space = ctrl+shift+tab"));

    // tap_sends_original false: Keyboard Mapper swallows a tap of the trigger, so the import says so.
    tapLayer = L"{\"name\":\"fn\",\"trigger\":\"CapsLock\",\"tap_sends_original\":false,\"tap_action\":null,\"enabled\":true}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", tapLayer)));
    EXPECT(r.has(L"hold:capslock = layer:fn") && r.has(L"tap:capslock = none") && r.cfg->errors.empty());
    {
        Rig rig(r.conf.c_str());
        rig.down(L"capslock");
        rig.up(L"capslock");
        EXPECT(rig.out.log.empty());  // a tap sends nothing
    }
    // A tap_action that Keyboard Mapper would not have used (tap_sends_original is off) is not imported, and a note says so.
    tapLayer = L"{\"name\":\"fn\",\"trigger\":\"CapsLock\",\"tap_sends_original\":false,\"tap_action\":" + kmKey(L"Escape") + L",\"enabled\":true}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", tapLayer)));
    EXPECT(!r.has(L"tap:capslock = esc") && r.has(L"tap:capslock = none") && r.noteHas(L"tap_sends_original"));

    // Layers of a per-app profile: written once, with a unique name, and a note says so.
    std::wstring perApp = L"{\"name\":\"Code Editor\",\"trigger\":\"CapsLock\",\"tap_sends_original\":true,\"enabled\":true,\"remaps\":[" +
                          kmRemap(L"H", kmKey(L"Left")) + L"]}";
    perApp = std::wstring(L"{\"name\":\"nav\",") + perApp.substr(perApp.find(L"\"trigger\""));
    r = doImport(kmFile(kmProfile(L"Code Editor", L"\"code.exe\",\"devenv.exe\"", L"", perApp)));
    EXPECT(r.cfg->errors.empty());
    EXPECT(r.has(L"[app:code.exe]") && r.has(L"[app:devenv.exe]") && r.has(L"[layer:code-editor-nav]"));
    EXPECT(r.has(L"hold:capslock = layer:code-editor-nav"));
    int sections = 0, holds = 0;
    for (const std::wstring& ln : r.lines) {
        if (ln == L"[layer:code-editor-nav]") ++sections;
        if (ln == L"hold:capslock = layer:code-editor-nav") ++holds;
    }
    EXPECT(sections == 1 && holds == 2);  // the layer section once, the hold line in each app
    EXPECT(r.cfg->layers.size() == 1 && r.cfg->layers[0] == L"code-editor-nav");
    EXPECT(r.noteHas(L"code-editor-nav") && r.noteHas(L"shared"));
    EXPECT(r.notes.back() == L"Imported 1 remap, 1 layer; 0 skipped");

    // The per-app layer is not active outside its apps: the hold rules are app-scoped.
    for (const Rule& rule : r.cfg->rules)
        if (rule.trig.type == Trigger::Hold) EXPECT(rule.app >= 0);

    // Two profiles with a layer of the same name never share a layer section.
    std::wstring l1 = L"{\"name\":\"nav\",\"trigger\":\"CapsLock\",\"remaps\":[" + kmRemap(L"H", kmKey(L"Left")) + L"]}";
    std::wstring l2 = L"{\"name\":\"nav\",\"trigger\":\"Space\",\"remaps\":[" + kmRemap(L"H", kmKey(L"Right")) + L"]}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", l1) + L"," + kmProfile(L"Other", L"", L"", l2)));
    EXPECT(r.cfg->errors.empty() && r.cfg->layers.size() == 2 && r.cfg->layers[0] == L"nav" && r.cfg->layers[1] == L"other-nav");
    EXPECT(r.has(L"hold:capslock = layer:nav") && r.has(L"hold:space = layer:other-nav"));
    // Two layers of the same name in different per-app profiles of the same name stay unique too.
    r = doImport(kmFile(kmProfile(L"P", L"\"a.exe\"", L"", l1) + L"," + kmProfile(L"P", L"\"b.exe\"", L"", l2)));
    EXPECT(r.cfg->errors.empty() && r.cfg->layers.size() == 2 && r.cfg->layers[0] != r.cfg->layers[1]);

    // A layer with an unusable trigger is skipped as a whole.
    std::wstring bad = L"{\"name\":\"x\",\"trigger\":\"Nope\",\"remaps\":[" + kmRemap(L"H", kmKey(L"Left")) + L"]}";
    r = doImport(kmFile(kmProfile(L"Default", L"", kmRemap(L"A", kmKey(L"B")), bad)));
    EXPECT(r.cfg->rules.size() == 1 && r.noteHas(L"Nope") && r.notes.back() == L"Imported 1 remap, 0 layers; 1 skipped");

    // A modifier can be a layer trigger.
    std::wstring mod = L"{\"name\":\"m\",\"trigger\":\"RightAlt\",\"remaps\":[" + kmRemap(L"I", kmKey(L"Up")) + L"]}";
    r = doImport(kmFile(kmProfile(L"Default", L"", L"", mod)));
    EXPECT(r.has(L"hold:ralt = layer:m") && r.has(L"i = up") && r.cfg->errors.empty());
}

void testImportRoundTrip() {
    // A realistic, fairly large document goes through the parser with no errors.
    std::wstring navRemaps = kmRemap(L"H", kmKey(L"Left")) + L"," + kmRemap(L"J", kmKey(L"Down")) + L"," + kmRemap(L"K", kmKey(L"Up")) + L"," +
                             kmRemap(L"L", kmKey(L"Right")) + L"," + kmRemap(L"U", kmKey(L"Home")) + L"," + kmRemap(L"O", kmKey(L"End"));
    std::wstring nav = L"{\"name\":\"nav\",\"trigger\":\"CapsLock\",\"tap_sends_original\":true,\"tap_action\":" + kmKey(L"Escape") +
                       L",\"enabled\":true,\"remaps\":[" + navRemaps + L"]}";
    std::wstring base = kmRemap(L"RightAlt", kmKey(L"LeftCtrl")) + L"," + kmRemap(L"F13", L"{\"kind\":\"text\",\"text\":\"me@example.com\"}") + L"," +
                        kmRemap(L"Insert", L"{\"kind\":\"block\"}") + L"," + kmRemap(L"PrintScreen", kmKey(L"S", L"ws")) + L"," +
                        kmRemap(L"Menu", kmKey(L"MediaPlayPause"), kmKey(L"MediaNext").c_str()) + L"," +
                        kmRemap(L"VK_5D", kmKey(L"BrowserRefresh"), nullptr, false);
    std::wstring gameRemaps = kmRemap(L"Space", kmKey(L"W")) + L"," + kmRemap(L"LeftWin", L"{\"kind\":\"block\"}");
    std::wstring doc = kmFile(kmProfile(L"Default", L"", base, nav) + L"," + kmProfile(L"Game", L"\"Game.exe\",\"Other.exe\"", gameRemaps) + L"," +
                              kmProfile(L"Off", L"\"x.exe\"", kmRemap(L"A", kmKey(L"B")), L"", false),
                              true, 300);
    Imported r = doImport(doc);
    EXPECT(r.ok);
    EXPECT(r.cfg->errors.empty());
    for (const std::wstring& e : r.cfg->errors) wprintf(L"  parser: %ls\n", e.c_str());
    EXPECT(r.cfg->doubleMs == 300);
    EXPECT(r.notes.back() == L"Imported 15 remaps, 1 layer; 0 skipped");
    // Live rules: 5 base (the 6th is off) + double + hold + tap + 6 layer + 2 apps x 2 remaps.
    EXPECT(r.cfg->rules.size() == 5 + 1 + 1 + 1 + 6 + 4);

    // The window lists every one of them, the disabled ones switched off.
    ConfDoc cd;
    cd.parse(r.conf);
    int off = 0;
    for (const DocRule& d : cd.rules()) off += d.enabled ? 0 : 1;
    EXPECT(off == 2);  // vk5d and the disabled profile's rule

    // Parsing the output again and re-importing the same JSON gives identical text.
    Imported again = doImport(doc);
    EXPECT(again.conf == r.conf);

    // The output through ConfDoc and back is stable: same number of rules.
    EXPECT(parseConfig(cd.text())->rules.size() == r.cfg->rules.size());

    // Every note is one line.
    for (const std::wstring& n : r.notes) EXPECT(n.find(L'\n') == std::wstring::npos && !n.empty());

    // Problems in the generated text would be reported in the notes: make sure the check is wired up by importing text
    // whose profile name could break a header if it were not cleaned up.
    r = doImport(kmFile(kmProfile(L"a]\n[settings", L"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.cfg->errors.empty() && r.cfg->rules.size() == 1 && !r.noteHas(L"KeyForge reports a problem"));
    r = doImport(kmFile(kmProfile(L"Default", L"\"evil.exe]\\n[settings\"", kmRemap(L"A", kmKey(L"B")))));
    EXPECT(r.cfg->errors.empty() && r.cfg->rules.empty());
}

void testJsonTree() {
    JsonNode n;
    EXPECT(parseJsonTree(LR"J({"a":[1,"x",{"b":null,"c":true}],"d":{"e":2.5},"a":"last"})J", n));
    EXPECT(n.type == JsonNode::Object && n.items.size() == 3);
    const JsonNode* a = n.get(L"a");
    EXPECT(a && a->type == JsonNode::String && a->text == L"last");  // the last one wins
    const JsonNode* d = n.get(L"d");
    EXPECT(d && d->get(L"e") && d->get(L"e")->type == JsonNode::Number && d->get(L"e")->number == 2.5);
    EXPECT(!n.get(L"zz") && !d->get(L"zz"));
    EXPECT(parseJsonTree(L"[1,[2,[3]],{}]", n) && n.type == JsonNode::Array && n.items.size() == 3 && n.items[1].items[1].items[0].number == 3);
    EXPECT(n.get(L"x") == nullptr);
    EXPECT(parseJsonTree(L" true ", n) && n.type == JsonNode::Bool && n.flag);
    EXPECT(parseJsonTree(L"null", n) && n.type == JsonNode::Null);
    EXPECT(parseJsonTree(LR"J("a\u00e9\n")J", n) && n.text == L"a\x00e9\n");
    for (const wchar_t* bad : {L"", L"{", L"[1,]", L"{\"a\":}", L"{\"a\" 1}", L"[1] x", L"{a:1}", L"\"x", L"[1 2]"})
        check(!parseJsonTree(bad, n), __FILE__, __LINE__, std::wstring(L"malformed: ") + bad);
    std::wstring deep(100, L'[');
    deep += std::wstring(100, L']');
    EXPECT(!parseJsonTree(deep, n));  // nesting is bounded, not a stack overflow
}


struct FakeHost : addon::Host {
    std::wstring path;
    std::shared_ptr<const Config> cfg;
    bool isPaused = false;
    int prof = 0, toggles = 0, captures = 0, watches = 0;
    std::wstring picked;
    std::wstring confPath() override { return path; }
    std::shared_ptr<const Config> config() override { return cfg; }
    bool paused() override { return isPaused; }
    int profile() override { return prof; }
    bool elevated() override { return false; }
    bool autostart() override { return false; }
    int driver() override { return 2; }
    std::vector<std::wstring> runningApps() override { return {L"a.exe"}; }
    app::Live live() override { return {}; }
    bool reload() override {
        cfg = loadConfigFile(path);
        return cfg != nullptr;
    }
    void togglePause() override { ++toggles; isPaused = !isPaused; }
    void setProfile(int i) override { prof = i; }
    void setAutostart(bool) override {}
    void installDriver() override {}
    void capture(bool on) override { captures += on ? 1 : -1; }
    void watchTimer(bool on) override { watches += on ? 1 : -1; }
    void editFile() override {}
    void openFolder() override {}
    std::wstring pickFile(bool) override { return picked; }
};

bool has(const std::wstring& s, const wchar_t* part) { return s.find(part) != std::wstring::npos; }

void testAddon() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"kf_addon_test_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    FakeHost host;
    host.path = dir + L"\\keyforge.conf";
    HANDLE f = CreateFileW(host.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD w;
    WriteFile(f, kDefaultConfig, (DWORD)(sizeof(kDefaultConfig) - 1), &w, nullptr);
    CloseHandle(f);
    host.reload();
    std::vector<std::wstring> events;
    addon::Core core(host, [&](const std::wstring& l) { events.push_back(l); });

    std::wstring r = core.handle(L"{\"id\":1,\"method\":\"ready\",\"params\":null}");
    EXPECT(r.rfind(L"{\"id\":1,\"result\":{\"version\":", 0) == 0);
    EXPECT(has(r, L"\"rules\":[") && has(r, L"\"driver\":\"unavailable\"") && !has(r, L"\"type\""));
    EXPECT(core.handle(L"{\"id\":\"x\",\"method\":\"nope\"}") == L"{\"id\":\"x\",\"error\":\"unknown method nope\"}");
    EXPECT(has(core.handle(L"not json"), L"\"error\""));
    EXPECT(has(core.handle(L"[1,2]"), L"malformed request"));
    EXPECT(has(core.handle(L"{\"id\":3}"), L"\"id\":3,\"error\""));

    r = core.handle(L"{\"id\":2,\"method\":\"validate\",\"params\":{\"req\":1,\"section\":\"global\",\"trigger\":\"f13\",\"action\":\"esc\"}}");
    EXPECT(r == L"{\"id\":2,\"result\":{\"error\":\"\"}}");
    r = core.handle(L"{\"id\":2,\"method\":\"validate\",\"params\":{\"section\":\"global\",\"trigger\":\"f13\",\"action\":\"bogus_key_zz\"}}");
    EXPECT(!has(r, L"\"error\":\"\""));

    r = core.handle(L"{\"id\":4,\"method\":\"saveRule\",\"params\":{\"req\":7,\"id\":-1,\"section\":\"global\",\"trigger\":\"f13\",\"action\":\"esc\",\"note\":\"n\"}}");
    EXPECT(has(r, L"\"ok\":true,\"error\":\"\",\"state\":{") && has(r, L"\"trigger\":\"f13\""));
    r = core.handle(L"{\"id\":5,\"method\":\"saveRule\",\"params\":{\"id\":-1,\"section\":\"global\",\"trigger\":\"f13\",\"action\":\"bogus_key_zz\"}}");
    EXPECT(has(r, L"\"ok\":false"));

    // find the id (line) of the new rule
    DocRule mine;
    {
        ConfDoc d;
        EXPECT(d.load(host.path));
        bool found = false;
        for (const DocRule& x : d.rules())
            if (x.trigger == L"f13") mine = x, found = true;
        EXPECT(found);
    }
    std::wstring idp = L"\"params\":{\"id\":" + std::to_wstring(mine.line);
    r = core.handle(L"{\"id\":6,\"method\":\"toggleRule\"," + idp + L",\"enabled\":false}}");
    EXPECT(has(r, L"\"result\":{\"version\"") && has(r, L"\"enabled\":false"));
    r = core.handle(L"{\"id\":7,\"method\":\"duplicateRule\"," + idp + L"}}");
    {
        ConfDoc d;
        d.load(host.path);
        int n = 0;
        for (const DocRule& x : d.rules()) n += x.trigger == L"f13";
        EXPECT(n == 2);
        for (const DocRule& x : d.rules())
            if (x.trigger == L"f13") mine = x;  // first one is the original
    }
    r = core.handle(L"{\"id\":8,\"method\":\"deleteRule\",\"params\":{\"id\":" + std::to_wstring(mine.line) + L"}}");
    {
        ConfDoc d;
        d.load(host.path);
        int n = 0;
        for (const DocRule& x : d.rules()) n += x.trigger == L"f13";
        EXPECT(n == 1);
    }
    r = core.handle(L"{\"id\":9,\"method\":\"deleteRule\",\"params\":{\"id\":99999}}");  // stale: toast + state
    EXPECT(has(r, L"\"result\"") && !events.empty() && has(events.back(), L"\"event\":\"toast\""));

    r = core.handle(L"{\"id\":10,\"method\":\"setSetting\",\"params\":{\"key\":\"tap_ms\",\"value\":\"333\"}}");
    EXPECT(has(r, L"\"tap_ms\":333"));
    size_t before = events.size();
    r = core.handle(L"{\"id\":11,\"method\":\"setSetting\",\"params\":{\"key\":\"tap_ms\",\"value\":\"abc\"}}");
    EXPECT(events.size() == before + 1 && has(events.back(), L"\"kind\":\"warn\""));

    r = core.handle(L"{\"id\":12,\"method\":\"summary\"}");
    EXPECT(has(r, L"\"running\":true,\"text\":\"") && has(r, L"rules active"));
    EXPECT(core.handle(L"{\"id\":13,\"method\":\"disable\",\"params\":{\"on\":true}}") == L"{\"id\":13,\"result\":null}");
    EXPECT(host.isPaused);
    EXPECT(has(core.handle(L"{\"id\":14,\"method\":\"summary\"}"), L"\"Paused\""));
    core.handle(L"{\"id\":15,\"method\":\"disable\",\"params\":{\"on\":false}}");
    EXPECT(!host.isPaused && host.toggles == 2);

    EXPECT(has(core.handle(L"{\"id\":16,\"method\":\"exit\"}"), L"not available inside Audio Chill"));
    EXPECT(has(core.handle(L"{\"id\":17,\"method\":\"restartAdmin\"}"), L"not available inside Audio Chill"));
    EXPECT(core.handle(L"{\"id\":18,\"method\":\"cancelRecord\"}") == L"{\"id\":18,\"result\":null}");
    EXPECT(core.handle(L"{\"id\":19,\"method\":\"browseProgram\"}") == L"{\"id\":19,\"result\":{\"path\":\"\"}}");

    // record: deferred reply, answered by the captured key, or by cancelRecord
    events.clear();
    EXPECT(core.handle(L"{\"id\":20,\"method\":\"record\"}").empty());
    core.onCaptured(VK_F5, kModCtrl | kModShift);
    EXPECT(events.size() == 1 && events[0] == L"{\"id\":20,\"result\":{\"keys\":\"ctrl+shift+f5\",\"key\":\"f5\",\"mods\":\"ctrl+shift\"}}");
    events.clear();
    core.handle(L"{\"id\":21,\"method\":\"record\"}");
    core.handle(L"{\"id\":22,\"method\":\"cancelRecord\"}");
    EXPECT(events.size() == 1 && events[0] == L"{\"id\":21,\"result\":{\"cancelled\":true}}");

    // togglePause answers when the engine confirms
    events.clear();
    EXPECT(core.handle(L"{\"id\":23,\"method\":\"togglePause\"}").empty());
    core.refresh();
    EXPECT(events.size() == 1 && has(events[0], L"{\"id\":23,\"result\":{\"version\"") && has(events[0], L"\"paused\":true"));
    core.handle(L"{\"id\":24,\"method\":\"togglePause\"}");
    core.refresh();

    // a hand edit shows up as a state event, once
    events.clear();
    core.refresh();
    EXPECT(events.empty());
    {
        std::string extra = "\r\n[global]\r\nf14 = f15\r\n";
        HANDLE a = CreateFileW(host.path.c_str(), FILE_APPEND_DATA, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        WriteFile(a, extra.data(), (DWORD)extra.size(), &w, nullptr);
        CloseHandle(a);
    }
    host.reload();
    core.refresh();
    EXPECT(events.size() == 1 && has(events[0], L"{\"event\":\"state\",\"data\":{") && has(events[0], L"\"f14\""));

    // importKeys: json text, then a path, then a cancelled picker
    const wchar_t* bad = L"{\"id\":30,\"method\":\"importKeys\",\"params\":{\"json\":\"hello\"}}";
    r = core.handle(bad);
    EXPECT(has(r, L"\"ok\":false") && has(r, L"does not look like") && has(r, L"\"state\":{"));
    r = core.handle(L"{\"id\":31,\"method\":\"importKeys\",\"params\":{\"json\":" + jsonQuote(single(L"F16", kmKey(L"Escape"))) + L"}}");
    EXPECT(has(r, L"\"ok\":true") && has(r, L"\"trigger\":\"f16\"") && has(r, L"\"summary\":\"Imported 1 remap"));
    {
        std::wstring p2 = dir + L"\\keys.json";
        std::wstring j = single(L"F17", kmKey(L"Escape"));
        std::string u(j.begin(), j.end());  // ASCII
        HANDLE kf = CreateFileW(p2.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        WriteFile(kf, u.data(), (DWORD)u.size(), &w, nullptr);
        CloseHandle(kf);
        r = core.handle(L"{\"id\":31,\"method\":\"importKeys\",\"params\":{\"path\":" + jsonQuote(p2) + L"}}");
        EXPECT(has(r, L"\"ok\":true") && has(r, L"\"trigger\":\"f17\""));
        DeleteFileW(p2.c_str());
    }
    r = core.handle(L"{\"id\":32,\"method\":\"importKeys\",\"params\":{\"path\":" + jsonQuote(dir + L"\\nonexistent.json") + L"}}");
    EXPECT(has(r, L"could not be read"));
    r = core.handle(L"{\"id\":33,\"method\":\"importKeys\",\"params\":{\"path\":\"\"}}");
    EXPECT(has(r, L"\"ok\":false,\"summary\":\"\",\"notes\":[],\"error\":\"\""));
    EXPECT(core.handle(L"{\"id\":34,\"method\":\"watchKeys\",\"params\":{\"on\":true}}") == L"{\"id\":34,\"result\":null}");
    EXPECT(host.watches == 1);
    core.afterReply();
    EXPECT(!events.empty() && has(events.back(), L"\"event\":\"keys\""));
    size_t n0 = events.size();
    core.tick();
    EXPECT(events.size() == n0);  // unchanged: nothing sent
    core.handle(L"{\"id\":35,\"method\":\"watchKeys\",\"params\":{\"on\":false}}");
    EXPECT(host.watches == 0);

    DeleteFileW(host.path.c_str());
    RemoveDirectoryW(dir.c_str());
}

}  // namespace

void testHookWatchdog() {
    using hookwatch::hookLooksDead;
    // Typing with a live hook: the hook ran with (or after) the input.
    EXPECT(!hookLooksDead(10000, 9900, 9900, true));
    EXPECT(!hookLooksDead(10000, 9000, 9500, true));
    // Keys pressed, input recent, hook silent for more than 1.5 s: dead.
    EXPECT(hookLooksDead(10000, 9900, 5000, true));
    // Same, but no keyboard key active (mouse only): leave it alone.
    EXPECT(!hookLooksDead(10000, 9900, 5000, false));
    // Input is old (idle machine): nothing to judge.
    EXPECT(!hookLooksDead(10000, 8000, 1000, true));
    // Hook silent only briefly: not yet.
    EXPECT(!hookLooksDead(10000, 9900, 9000, true));
    // GetTickCount wrapping past zero.
    EXPECT(hookLooksDead(100, 0xFFFFFF00u, 0xFFFF0000u, true));
    EXPECT(!hookLooksDead(100, 0xFFFFFF00u, 0xFFFFFF00u, true));
    // Never called since start counts as long ago.
    EXPECT(hookLooksDead(10000, 9990, 0, true));
    // Mouse buttons are not keyboard keys; the scanned range is 0x08..0xFE.
    EXPECT(!hookwatch::isKeyboardVk(VK_LBUTTON) && !hookwatch::isKeyboardVk(VK_RBUTTON) && !hookwatch::isKeyboardVk(VK_MBUTTON));
    EXPECT(!hookwatch::isKeyboardVk(VK_XBUTTON1) && !hookwatch::isKeyboardVk(VK_XBUTTON2) && !hookwatch::isKeyboardVk(0xFF));
    EXPECT(hookwatch::isKeyboardVk(VK_BACK) && hookwatch::isKeyboardVk('A') && hookwatch::isKeyboardVk(VK_OEM_CLEAR));
}
int wmain(int argc, wchar_t** argv) {
    if (argc >= 3 && !wcscmp(argv[1], L"--check")) {
        auto cfg = loadConfigFile(argv[2]);
        if (!cfg) return wprintf(L"cannot read %ls\n", argv[2]), 2;
        for (const std::wstring& e : cfg->errors) wprintf(L"%ls\n", e.c_str());
        wprintf(L"%zu rules, %zu problems\n", cfg->rules.size(), cfg->errors.size());
        return cfg->errors.empty() ? 0 : 1;
    }
    if (argc >= 4 && !wcscmp(argv[1], L"--probe")) return probe(argv[2], argv[3]);
    if (argc >= 4 && !wcscmp(argv[1], L"--gameprobe")) return gameProbe(argv[2], argv[3]);

    testRemapping();
    testModifiers();
    testMacros();
    testTapHold();
    testDoubleTap();
    testChords();
    testTurboAndToggle();
    testScopes();
    testPause();
    testKeyNames();
    testLiveState();
    testConfigErrors();
    testConfDoc();
    testConfDocWindow();
    testJson();
    testJsonTree();
    testImportBasics();
    testImportKeyNames();
    testImportText();
    testImportDisabled();
    testImportProfiles();
    testImportLayers();
    testImportRoundTrip();
    testAddon();
    testHookWatchdog();
    wprintf(L"%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
