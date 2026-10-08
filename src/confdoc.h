#pragma once
#include <string>
#include <vector>

namespace kf {

// One rule line of keyforge.conf as the window shows it.
struct DocRule {
    int line = 0;
    bool enabled = true;          // false = the line is commented out
    std::wstring section;         // "global", "app:game.exe press:20", ...
    std::wstring trigger, action, note;
    int headerLine = -1;          // line of the section header, -1 if there is none
    bool headerCommented = false;
};

// keyforge.conf as editable text. The window changes single lines and leaves everything
// else (comments, layout, settings) exactly as the user wrote it. A commented-out line that
// would be a valid rule counts as a switched-off rule, which is how the bundled examples
// show up as rules waiting to be ticked.
class ConfDoc {
public:
    void parse(const std::wstring& text);
    std::wstring text() const;
    bool load(const std::wstring& path);
    bool save(const std::wstring& path) const;

    std::vector<DocRule> rules() const;
    std::vector<std::wstring> sections() const;  // every section name in the file, "global" first

    void setEnabled(const DocRule& r, bool on);
    void remove(const DocRule& r);
    void add(const std::wstring& section, const std::wstring& trigger, const std::wstring& action,
             const std::wstring& note, bool enabled = true);
    void update(const DocRule& old, const std::wstring& section, const std::wstring& trigger,
                const std::wstring& action, const std::wstring& note);
    void duplicate(const DocRule& r);  // a switched-off copy on the line below
    // Changes one "key = value" line of [settings], or adds it (and the section) if absent.
    void setSetting(const std::wstring& key, const std::wstring& value);

    // Empty if "trigger = action" is a valid rule in that section, otherwise what is wrong.
    static std::wstring validate(const std::wstring& section, const std::wstring& trigger,
                                 const std::wstring& action);
    // Empty if "key = value" is a valid [settings] line, otherwise what is wrong.
    static std::wstring checkSetting(const std::wstring& key, const std::wstring& value);
    static std::wstring normalizeSection(const std::wstring& section);

private:
    std::vector<std::wstring> lines_;
    bool crlf_ = false;
};

// The window's form fields for a trigger and an action, and their text in the file.
enum TrigKind { TkPress, TkTap, TkHold, TkDouble, TkChord };
enum ActKind {
    AkKey, AkRepeat, AkText, AkTurbo, AkToggle, AkToggleTurbo, AkDisable, AkRun, AkLayer, AkProfile,
    AkPause, AkCustom,
};

struct TriggerForm {
    int kind = TkPress;
    std::wstring keys;
};
struct ActionForm {
    int kind = AkKey;
    std::wstring value;
    int number = 0;  // AkRepeat: times, turbo kinds: presses per second (0 = the default rate)
    int pressMs = -1;  // generated key press duration and gap; -1 = inherit
};

TriggerForm classifyTrigger(const std::wstring& trigger);
std::wstring buildTrigger(const TriggerForm& f);
std::wstring describeTrigger(const std::wstring& trigger);

ActionForm classifyAction(const std::wstring& action);
std::wstring buildAction(const ActionForm& f);
std::wstring describeAction(const std::wstring& action);

std::wstring describeSection(const std::wstring& section);

}  // namespace kf
