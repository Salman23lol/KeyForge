#include "addon.h"

#include <windows.h>

#include <cwctype>

#include "importkeys.h"
#include "json.h"
#include "keys.h"

using namespace kf;

namespace addon {

namespace {

const wchar_t kStale[] = L"That rule has changed in keyforge.conf since the list was shown. Try again.";
const wchar_t kNoSave[] = L"Could not save keyforge.conf. Is the file read-only or open in another program?";

std::wstring sentence(std::wstring s) {
    if (!s.empty()) s[0] = (wchar_t)towupper(s[0]);
    return s;
}

std::wstring checkRule(const std::wstring& section, const std::wstring& trigger, const std::wstring& action) {
    if ((section + trigger + action).find_first_of(L"\r\n") != std::wstring::npos)
        return L"A rule has to fit on one line.";
    if (section.find_first_of(L"[]#") != std::wstring::npos) return L"That is not a valid place for a rule.";
    if (findUnquoted(trigger, L'#') != std::wstring::npos || findUnquoted(action, L'#') != std::wstring::npos)
        return L"A rule cannot contain # outside quoted text.";
    return sentence(ConfDoc::validate(section, trigger, action));
}

void list(JsonWriter& w, const wchar_t* key, const std::vector<std::wstring>& items) {
    w.beginArray(key);
    for (const std::wstring& s : items) w.str(nullptr, s);
    w.endArray();
}

bool readFile(const std::wstring& path, std::string& bytes) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);
    return true;
}

}  // namespace

// The request's params, read leniently like JsonObject does.
struct P {
    const JsonNode* n = nullptr;
    const JsonNode* find(const wchar_t* k) const { return n && n->type == JsonNode::Object ? n->get(k) : nullptr; }
    std::wstring str(const wchar_t* k, const wchar_t* fb = L"") const {
        const JsonNode* v = find(k);
        if (!v) return fb;
        switch (v->type) {
            case JsonNode::String: return v->text;
            case JsonNode::Number: return std::to_wstring((long long)v->number);
            case JsonNode::Bool: return v->flag ? L"true" : L"false";
            default: return fb;
        }
    }
    int num(const wchar_t* k, int fb = 0) const {
        const JsonNode* v = find(k);
        if (!v) return fb;
        if (v->type == JsonNode::Number) return (int)v->number;
        if (v->type == JsonNode::String) return _wtoi(v->text.c_str());
        if (v->type == JsonNode::Bool) return v->flag;
        return fb;
    }
    bool flag(const wchar_t* k, bool fb = false) const {
        const JsonNode* v = find(k);
        if (!v) return fb;
        if (v->type == JsonNode::Bool) return v->flag;
        if (v->type == JsonNode::Number) return v->number != 0;
        if (v->type == JsonNode::String) return v->text == L"true" || v->text == L"1";
        return fb;
    }
};

std::wstring Core::buildState() {
    static const Config defaults;
    auto loaded = host_.config();
    const Config& cfg = loaded ? *loaded : defaults;
    bool readable = doc_.load(host_.confPath());
    rules_ = readable ? doc_.rules() : std::vector<DocRule>{};

    JsonWriter w;
    w.beginObject().str(L"version", app::kVersion);
    w.flag(L"paused", host_.paused()).flag(L"elevated", host_.elevated()).flag(L"autostart", host_.autostart());
    int driver = host_.driver();
    w.str(L"driver", driver == 0 ? L"on" : driver == 1 ? L"missing" : L"unavailable");
    w.num(L"profile", host_.profile());
    list(w, L"profiles", cfg.profiles);
    if (loaded && readable) list(w, L"errors", cfg.errors);
    else list(w, L"errors", {L"Could not read keyforge.conf."});

    w.beginObject(L"settings");
    w.num(L"tap_ms", cfg.tapMs).num(L"double_ms", cfg.doubleMs).num(L"chord_ms", cfg.chordMs);
    w.num(L"press_ms", cfg.pressMs).num(L"turbo_hz", cfg.turboHz);
    w.flag(L"notifications", cfg.notifications).flag(L"use_driver", cfg.useDriver);
    w.flag(L"process_injected", cfg.processInjected);
    w.str(L"start_profile", cfg.startProfile < (int)cfg.profiles.size() ? cfg.profiles[cfg.startProfile] : L"default");
    w.endObject();

    list(w, L"sections", readable ? doc_.sections() : std::vector<std::wstring>{L"global"});
    list(w, L"apps", host_.runningApps());
    w.beginArray(L"rules");
    for (const DocRule& r : rules_) {
        w.beginObject().num(L"id", r.line).flag(L"enabled", r.enabled).str(L"section", r.section);
        w.str(L"trigger", r.trigger).str(L"action", r.action).str(L"note", r.note);
        w.str(L"triggerText", describeTrigger(r.trigger)).str(L"actionText", describeAction(r.action));
        w.str(L"whereText", describeSection(r.section)).endObject();
    }
    w.endArray().endObject();
    return w.text();
}

std::wstring Core::stateReply() {
    lastState_ = buildState();
    return lastState_;
}

std::wstring Core::keysJson() {
    app::Live s = host_.live();
    auto cfg = host_.config();
    int profile = host_.profile();
    JsonWriter w;
    w.beginObject();
    w.beginArray(L"held");
    for (uint16_t vk : s.held) w.str(nullptr, keyName(vk));
    w.endArray();
    list(w, L"layers", s.layers);
    w.str(L"profile", cfg && profile >= 0 && profile < (int)cfg->profiles.size() ? cfg->profiles[profile] : L"default");
    w.str(L"app", s.app);
    JsonValue n;
    n.type = JsonValue::Number;
    n.number = (double)s.remapped;
    w.value(L"remapped", n);
    n.number = (double)s.seen;
    w.value(L"seen", n);
    w.flag(L"paused", host_.paused()).endObject();
    return w.text();
}

bool Core::commit() {
    if (!doc_.save(host_.confPath())) return false;
    host_.reload();
    return true;
}

bool Core::freshRule(int id, DocRule& out) {
    const DocRule* sent = nullptr;
    for (const DocRule& r : rules_)
        if (r.line == id) sent = &r;
    if (!sent || !doc_.load(host_.confPath())) return false;
    for (const DocRule& r : doc_.rules()) {
        if (r.line != id) continue;
        if (r.enabled != sent->enabled || r.section != sent->section || r.trigger != sent->trigger ||
            r.action != sent->action || r.note != sent->note)
            return false;
        out = r;
        return true;
    }
    return false;
}

std::wstring Core::saveRule(const P& p) {
    std::wstring section = ConfDoc::normalizeSection(p.str(L"section", L"global"));
    std::wstring trigger = textTrim(p.str(L"trigger")), action = textTrim(p.str(L"action"));
    std::wstring error = checkRule(section, trigger, action);
    if (!error.empty()) return error;
    int id = p.num(L"id", -1);
    if (id < 0) {
        if (!doc_.load(host_.confPath())) return L"Could not read keyforge.conf.";
        doc_.add(section, trigger, action, textTrim(p.str(L"note")));
    } else {
        DocRule old;
        if (!freshRule(id, old)) return kStale;
        doc_.update(old, section, trigger, action, textTrim(p.str(L"note")));
    }
    return commit() ? L"" : kNoSave;
}

void Core::toast(const std::wstring& text, bool warn) {
    emit_(L"{\"event\":\"toast\",\"data\":{\"text\":" + jsonQuote(text) + L",\"kind\":\"" + (warn ? L"warn" : L"info") +
          L"\"}}");
}

std::wstring Core::importResult(bool ok, const std::wstring& summary, std::vector<std::wstring> notes,
                                const std::wstring& error) {
    JsonWriter w;
    w.beginObject().flag(L"ok", ok).str(L"summary", summary);
    list(w, L"notes", notes);
    w.str(L"error", error).endObject();
    std::wstring t = w.text();
    t.pop_back();
    return t + L",\"state\":" + stateReply() + L"}";
}

std::wstring Core::importText(const std::wstring& textIn) {
    std::wstring text = textIn, error, conf;
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
    std::vector<std::wstring> notes;
    bool ok = importKeysJson(text, conf, notes);
    if (!ok) error = L"That does not look like a Keyboard Mapper keys.json.";
    if (ok) {
        if (!doc_.load(host_.confPath())) {
            error = kNoSave, ok = false;
        } else {
            std::wstring merged = doc_.text();
            if (!merged.empty() && merged.back() != L'\n') merged += L"\r\n";
            merged += L"\r\n# ---- imported from Keyboard Mapper ----\r\n" + conf;
            doc_.parse(merged);
            if (!commit()) error = kNoSave, ok = false;
        }
    }
    std::wstring summary = notes.empty() ? L"" : notes.back();
    if (!notes.empty()) notes.pop_back();
    return importResult(ok, summary, notes, error);
}

Core::Out Core::dispatch(const std::wstring& m, const P& p, const std::wstring& id) {
    Out o;
    auto state = [&] { o.result = stateReply(); };
    auto changeRule = [&](auto change) {
        DocRule rule;
        if (!freshRule(p.num(L"id", -1), rule)) toast(kStale, true);
        else {
            change(rule);
            if (!commit()) toast(kNoSave, true);
        }
        state();
    };

    if (m == L"ready") {
        state();
    } else if (m == L"toggleRule") {
        changeRule([&](const DocRule& r) { doc_.setEnabled(r, p.flag(L"enabled", !r.enabled)); });
    } else if (m == L"deleteRule") {
        changeRule([&](const DocRule& r) { doc_.remove(r); });
    } else if (m == L"duplicateRule") {
        changeRule([&](const DocRule& r) { doc_.duplicate(r); });
    } else if (m == L"saveRule") {
        std::wstring error = saveRule(p);
        std::wstring st = stateReply();
        o.result = L"{\"ok\":" + std::wstring(error.empty() ? L"true" : L"false") + L",\"error\":" + jsonQuote(error) +
                   L",\"state\":" + st + L"}";
    } else if (m == L"validate") {
        std::wstring error = checkRule(ConfDoc::normalizeSection(p.str(L"section", L"global")),
                                       textTrim(p.str(L"trigger")), textTrim(p.str(L"action")));
        o.result = L"{\"error\":" + jsonQuote(error) + L"}";
    } else if (m == L"setSetting") {
        std::wstring key = p.str(L"key"), value = p.str(L"value");
        std::wstring error = ConfDoc::checkSetting(key, value);
        if (!error.empty()) toast(sentence(error) + L".", true);
        else if (!doc_.load(host_.confPath())) toast(L"Could not read keyforge.conf.", true);
        else {
            doc_.setSetting(key, value);
            if (!commit()) toast(kNoSave, true);
        }
        state();
    } else if (m == L"togglePause") {
        pendingState_.push_back(id);
        host_.togglePause();
        o.deferred = true;
    } else if (m == L"setProfile") {
        auto cfg = host_.config();
        int index = p.num(L"index", -1);
        if (cfg && index >= 0 && index < (int)cfg->profiles.size()) {
            pendingState_.push_back(id);
            host_.setProfile(index);
            o.deferred = true;
        } else {
            state();
        }
    } else if (m == L"setAutostart") {
        host_.setAutostart(p.flag(L"on"));
        state();
    } else if (m == L"installDriver") {
        host_.installDriver();
        state();
    } else if (m == L"record") {
        if (!recordId_.empty()) emit_(L"{\"id\":" + recordId_ + L",\"result\":{\"cancelled\":true}}");
        recordId_ = id;
        host_.capture(true);
        o.deferred = true;
    } else if (m == L"cancelRecord") {
        host_.capture(false);
        if (!recordId_.empty()) emit_(L"{\"id\":" + recordId_ + L",\"result\":{\"cancelled\":true}}");
        recordId_.clear();
        o.result = L"null";
    } else if (m == L"browseProgram") {
        o.result = L"{\"path\":" + jsonQuote(host_.pickFile(false)) + L"}";
    } else if (m == L"importKeys") {
        // Priority: params.json (the text itself), params.path, then the picker.
        std::wstring json = p.str(L"json"), path = p.str(L"path");
        if (!textTrim(json).empty()) {
            o.result = importText(json);
        } else {
            if (textTrim(path).empty()) path = host_.pickFile(true);
            if (path.empty()) {
                o.result = importResult(false, L"", {}, L"");  // cancelled
            } else {
                std::string bytes;
                if (!readFile(path, bytes)) o.result = importResult(false, L"", {}, L"That file could not be read.");
                else o.result = importText(utf8ToWide(bytes.data(), bytes.size()));
            }
        }
    } else if (m == L"watchKeys") {
        watching_ = p.flag(L"on");
        host_.watchTimer(watching_);
        lastKeys_.clear();
        o.result = L"null";
        if (watching_) {
            // The first report goes out right after the reply.
            std::wstring k = keysJson();
            lastKeys_ = k;
            pendingKeys_ = k;
        }
    } else if (m == L"openConfigFile") {
        host_.editFile();
        o.result = L"null";
    } else if (m == L"openFolder") {
        host_.openFolder();
        o.result = L"null";
    } else if (m == L"summary") {
        auto cfg = host_.config();
        std::wstring text = host_.paused() ? L"Paused" : std::to_wstring(cfg ? cfg->rules.size() : 0) + L" rules active";
        o.result = L"{\"running\":true,\"text\":" + jsonQuote(text) + L"}";
    } else if (m == L"disable") {
        bool on = p.flag(L"on");
        if (on != host_.paused()) host_.togglePause();
        o.result = L"null";
    } else if (m == L"restartAdmin" || m == L"exit") {
        o.error = L"not available inside Audio Chill";
    } else {
        o.error = L"unknown method " + m;
    }
    return o;
}

std::wstring Core::handle(const std::wstring& line) {
    JsonNode root;
    if (!parseJsonTree(line, root) || root.type != JsonNode::Object)
        return L"{\"id\":null,\"error\":\"malformed request\"}";
    std::wstring id = L"null";
    if (const JsonNode* n = root.get(L"id")) {
        if (n->type == JsonNode::Number) id = std::to_wstring((long long)n->number);
        else if (n->type == JsonNode::String) id = jsonQuote(n->text);
    }
    const JsonNode* method = root.get(L"method");
    if (!method || method->type != JsonNode::String) return L"{\"id\":" + id + L",\"error\":\"malformed request\"}";
    P p;
    p.n = root.get(L"params");

    Out out;
    quiet_ = true;
    try {
        out = dispatch(method->text, p, id);
    } catch (...) {
        out = Out{};
        out.error = L"internal error";
    }
    quiet_ = false;
    std::wstring reply;
    if (!out.deferred) {
        if (!out.error.empty()) reply = L"{\"id\":" + id + L",\"error\":" + jsonQuote(out.error) + L"}";
        else reply = L"{\"id\":" + id + L",\"result\":" + out.result + L"}";
    }
    if (!pendingKeys_.empty()) {
        // watchKeys: the reply must come first, so the caller sends it, then asks for this.
        keysDue_ = true;
    }
    return reply;
}

void Core::refresh() {
    if (quiet_) return;
    std::wstring s = buildState();
    if (!pendingState_.empty()) {
        for (const std::wstring& id : pendingState_) emit_(L"{\"id\":" + id + L",\"result\":" + s + L"}");
        pendingState_.clear();
        lastState_ = s;
    } else if (s != lastState_) {
        lastState_ = s;
        emit_(L"{\"event\":\"state\",\"data\":" + s + L"}");
    }
}

void Core::afterReply() {
    if (pendingKeys_.empty()) return;
    emit_(L"{\"event\":\"keys\",\"data\":" + pendingKeys_ + L"}");
    pendingKeys_.clear();
    keysDue_ = false;
}

void Core::onCaptured(uint16_t vk, uint8_t mods) {
    if (recordId_.empty()) return;
    std::wstring held;
    if (mods & kModCtrl) held += L"ctrl+";
    if (mods & kModAlt) held += L"alt+";
    if (mods & kModShift) held += L"shift+";
    if (mods & kModWin) held += L"win+";
    std::wstring key = keyName(vk);
    std::wstring m = held.empty() ? held : held.substr(0, held.size() - 1);
    emit_(L"{\"id\":" + recordId_ + L",\"result\":{\"keys\":" + jsonQuote(held + key) + L",\"key\":" + jsonQuote(key) +
          L",\"mods\":" + jsonQuote(m) + L"}}");
    recordId_.clear();
}

void Core::tick() {
    if (!watching_) return;
    std::wstring k = keysJson();
    if (k == lastKeys_) return;
    lastKeys_ = k;
    emit_(L"{\"event\":\"keys\",\"data\":" + k + L"}");
}

}  // namespace addon
