#pragma once
// KeyForge as an Audio Chill add-on (ui/ADDON-PROTOCOL.md): the request dispatcher. It knows
// nothing about the hook, the tray or stdin/stdout; the shell supplies a Host. That keeps it
// testable: a request line goes in, the reply line comes out. UI (main) thread only.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app.h"
#include "confdoc.h"
#include "config.h"

namespace addon {

struct Host {
    virtual ~Host() = default;
    virtual std::wstring confPath() = 0;
    virtual std::shared_ptr<const kf::Config> config() = 0;
    virtual bool paused() = 0;
    virtual int profile() = 0;
    virtual bool elevated() = 0;
    virtual bool autostart() = 0;
    virtual int driver() = 0;  // 0 on, 1 missing, 2 unavailable
    virtual std::vector<std::wstring> runningApps() = 0;
    virtual app::Live live() = 0;
    virtual bool reload() = 0;       // re-read keyforge.conf and apply it
    virtual void togglePause() = 0;  // asynchronous: the shell calls Core::refresh() when it took effect
    virtual void setProfile(int index) = 0;  // likewise
    virtual void setAutostart(bool on) = 0;
    virtual void installDriver() = 0;
    virtual void capture(bool on) = 0;     // next key press is reported through Core::onCaptured
    virtual void watchTimer(bool on) = 0;  // calls Core::tick() about every 100 ms while on
    virtual void editFile() = 0;
    virtual void openFolder() = 0;
    virtual std::wstring pickFile(bool keysJson) = 0;  // empty if cancelled
};

struct P;

class Core {
public:
    // emit writes one line (no newline) to the host: events and late replies.
    Core(Host& host, std::function<void(const std::wstring&)> emit) : host_(host), emit_(std::move(emit)) {}

    // One request line in, the reply line out (empty if the reply comes later).
    std::wstring handle(const std::wstring& line);

    void refresh();  // config, pause or profile changed: answers waiting requests, or sends a state event
    void onCaptured(uint16_t vk, uint8_t mods);
    void tick();     // watchKeys timer
    void afterReply();  // call after writing a reply: sends the first keys event of a watchKeys
    void toast(const std::wstring& text, bool warn);

private:
    struct Out {
        bool deferred = false;
        std::wstring error, result;
    };
    Out dispatch(const std::wstring& method, const P& p, const std::wstring& id);
    std::wstring buildState();
    std::wstring stateReply();  // buildState + remember it as sent
    std::wstring keysJson();
    bool commit();
    bool freshRule(int id, kf::DocRule& out);
    std::wstring saveRule(const P& p);
    std::wstring importText(const std::wstring& text);
    std::wstring importResult(bool ok, const std::wstring& summary, std::vector<std::wstring> notes,
                              const std::wstring& error);

    Host& host_;
    std::function<void(const std::wstring&)> emit_;
    kf::ConfDoc doc_;
    std::vector<kf::DocRule> rules_;  // as last sent; a rule's id is its line
    std::wstring lastState_, lastKeys_;
    std::vector<std::wstring> pendingState_;  // ids of requests waiting for the engine's answer
    std::wstring recordId_;
    std::wstring pendingKeys_;
    bool keysDue_ = false;
    bool watching_ = false;
    bool quiet_ = false;  // inside a request, which answers with the state itself
};

}  // namespace addon
