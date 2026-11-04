#pragma once
#include <string>
#include <utility>
#include <vector>

namespace kf {

// The two halves of the JSON the window's page and the host exchange (see ui/BRIDGE.md).
// Messages from the page are flat objects of strings, numbers and booleans, so that is all
// the reader keeps; anything nested is skipped.
struct JsonValue {
    enum Type { Null, Bool, Number, String };
    Type type = Null;
    bool flag = false;
    double number = 0;
    std::wstring text;
};

class JsonObject {
public:
    bool parse(const std::wstring& json);  // false if it is not an object or is malformed

    const JsonValue* find(const wchar_t* key) const;
    bool has(const wchar_t* key) const { return find(key) != nullptr; }
    // Readers are lenient about the type: "12" and 12 are the same number, true is "true".
    std::wstring str(const wchar_t* key, const wchar_t* fallback = L"") const;
    int num(const wchar_t* key, int fallback = 0) const;
    bool flag(const wchar_t* key, bool fallback = false) const;

private:
    std::vector<std::pair<std::wstring, JsonValue>> fields_;
};

// A string as a JSON literal, quotes included. Everything outside printable ASCII is
// written as \uXXXX.
std::wstring jsonQuote(const std::wstring& s);

// Builds one JSON value front to back. `key` is null for array elements and for the root.
class JsonWriter {
public:
    JsonWriter& beginObject(const wchar_t* key = nullptr);
    JsonWriter& endObject();
    JsonWriter& beginArray(const wchar_t* key = nullptr);
    JsonWriter& endArray();
    JsonWriter& str(const wchar_t* key, const std::wstring& value);
    JsonWriter& num(const wchar_t* key, int value);
    JsonWriter& flag(const wchar_t* key, bool value);
    JsonWriter& value(const wchar_t* key, const JsonValue& v);  // a value read earlier, in its own type
    const std::wstring& text() const { return out_; }

private:
    void lead(const wchar_t* key);

    std::wstring out_;
    bool comma_ = false;
};

// A whole JSON document as a tree, for files that nest (the importer reads Keyboard Mapper's
// keys.json with it). The flat JsonObject above stays what the window's messages use.
struct JsonNode {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool flag = false;
    double number = 0;
    std::wstring text;
    std::vector<JsonNode> items;     // Array: the elements. Object: the member values.
    std::vector<std::wstring> keys;  // Object: the member names, parallel to items.

    // Object member by name (the last one if repeated), or null.
    const JsonNode* get(const wchar_t* key) const;
};

bool parseJsonTree(const std::wstring& json, JsonNode& out);  // false if it is malformed

}  // namespace kf
