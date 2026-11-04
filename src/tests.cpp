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

#include "confdoc.h"
#include "config.h"
#include "default_config.h"
#include "engine.h"
#include "executor.h"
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

}  // namespace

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
    wprintf(L"%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
