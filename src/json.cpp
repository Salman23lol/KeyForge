#include "json.h"

#include <cmath>
#include <cwchar>

namespace kf {
namespace {

struct Reader {
    const std::wstring& s;
    size_t i = 0;

    void space() {
        while (i < s.size() && (s[i] == L' ' || s[i] == L'\t' || s[i] == L'\n' || s[i] == L'\r')) ++i;
    }

    bool take(wchar_t c) {
        space();
        if (i >= s.size() || s[i] != c) return false;
        ++i;
        return true;
    }

    bool word(const wchar_t* w) {
        size_t n = wcslen(w);
        if (s.compare(i, n, w) != 0) return false;
        i += n;
        return true;
    }

    bool string(std::wstring& out) {
        if (!take(L'"')) return false;
        out.clear();
        while (i < s.size()) {
            wchar_t c = s[i++];
            if (c == L'"') return true;
            if (c != L'\\') {
                out += c;
                continue;
            }
            if (i >= s.size()) return false;
            switch (wchar_t e = s[i++]) {
                case L'n': out += L'\n'; break;
                case L't': out += L'\t'; break;
                case L'r': out += L'\r'; break;
                case L'b': out += L'\b'; break;
                case L'f': out += L'\f'; break;
                case L'u': {
                    // A character outside the basic plane arrives as two \u escapes, which
                    // are exactly its two UTF-16 units.
                    if (i + 4 > s.size()) return false;
                    unsigned v = 0;
                    for (int k = 0; k < 4; ++k) {
                        wchar_t h = s[i++];
                        unsigned d = h >= L'0' && h <= L'9' ? h - L'0'
                                   : h >= L'a' && h <= L'f' ? h - L'a' + 10
                                   : h >= L'A' && h <= L'F' ? h - L'A' + 10 : 16;
                        if (d > 15) return false;
                        v = v * 16 + d;
                    }
                    out += (wchar_t)v;
                    break;
                }
                default: out += e; break;  // \" \\ \/ and, leniently, anything else
            }
        }
        return false;
    }

    // Reads one value. Arrays and objects are stepped over and come back as Null.
    bool value(JsonValue& v, int depth = 0) {
        space();
        if (i >= s.size() || depth > 32) return false;
        v = JsonValue{};
        wchar_t c = s[i];
        if (c == L'"') {
            v.type = JsonValue::String;
            return string(v.text);
        }
        if (c == L'{' || c == L'[') {
            wchar_t close = c == L'{' ? L'}' : L']';
            ++i;
            if (take(close)) return true;
            for (;;) {
                JsonValue inner;
                std::wstring key;
                if (c == L'{' && (!string(key) || !take(L':'))) return false;
                if (!value(inner, depth + 1)) return false;
                if (take(close)) return true;
                if (!take(L',')) return false;
            }
        }
        if (word(L"true")) return v.type = JsonValue::Bool, v.flag = true, true;
        if (word(L"false")) return v.type = JsonValue::Bool, true;
        if (word(L"null")) return true;
        wchar_t* end = nullptr;
        double d = wcstod(s.c_str() + i, &end);
        if (end == s.c_str() + i || !std::isfinite(d)) return false;
        i = (size_t)(end - s.c_str());
        v.type = JsonValue::Number;
        v.number = d;
        return true;
    }
};

// Whole numbers without a decimal point, so an id of 31 goes back out as 31.
std::wstring numberText(double d) {
    if (d == std::floor(d) && std::fabs(d) < 1e15) return std::to_wstring((long long)d);
    wchar_t buf[40];
    swprintf_s(buf, L"%.15g", d);
    return buf;
}

}  // namespace

bool JsonObject::parse(const std::wstring& json) {
    fields_.clear();
    Reader r{json};
    if (!r.take(L'{')) return false;
    if (!r.take(L'}')) {
        for (;;) {
            std::wstring key;
            JsonValue v;
            if (!r.string(key) || !r.take(L':') || !r.value(v)) return fields_.clear(), false;
            fields_.emplace_back(std::move(key), std::move(v));
            if (r.take(L'}')) break;
            if (!r.take(L',')) return fields_.clear(), false;
        }
    }
    r.space();
    if (r.i != json.size()) return fields_.clear(), false;
    return true;
}

const JsonValue* JsonObject::find(const wchar_t* key) const {
    // Last one wins, as it does in JavaScript.
    for (size_t i = fields_.size(); i-- > 0;)
        if (fields_[i].first == key) return &fields_[i].second;
    return nullptr;
}

std::wstring JsonObject::str(const wchar_t* key, const wchar_t* fallback) const {
    const JsonValue* v = find(key);
    if (!v) return fallback;
    switch (v->type) {
        case JsonValue::String: return v->text;
        case JsonValue::Bool: return v->flag ? L"true" : L"false";
        case JsonValue::Number: return numberText(v->number);
        default: return fallback;
    }
}

int JsonObject::num(const wchar_t* key, int fallback) const {
    const JsonValue* v = find(key);
    if (!v) return fallback;
    double d = 0;
    if (v->type == JsonValue::Number) {
        d = v->number;
    } else if (v->type == JsonValue::String) {
        wchar_t* end = nullptr;
        d = wcstod(v->text.c_str(), &end);
        if (end == v->text.c_str() || *end) return fallback;
    } else {
        return fallback;
    }
    if (!(d >= -2147483648.0 && d <= 2147483647.0)) return fallback;
    return (int)d;
}

bool JsonObject::flag(const wchar_t* key, bool fallback) const {
    const JsonValue* v = find(key);
    if (!v) return fallback;
    if (v->type == JsonValue::Bool) return v->flag;
    if (v->type == JsonValue::Number) return v->number != 0;
    if (v->type == JsonValue::String) {
        if (v->text == L"true" || v->text == L"1") return true;
        if (v->text == L"false" || v->text == L"0") return false;
    }
    return fallback;
}

std::wstring jsonQuote(const std::wstring& s) {
    std::wstring out = L"\"";
    for (wchar_t c : s) {
        switch (c) {
            case L'"': out += L"\\\""; break;
            case L'\\': out += L"\\\\"; break;
            case L'\n': out += L"\\n"; break;
            case L'\r': out += L"\\r"; break;
            case L'\t': out += L"\\t"; break;
            default:
                if (c >= 0x20 && c < 0x7F) {
                    out += c;
                } else {
                    wchar_t buf[8];
                    swprintf_s(buf, L"\\u%04x", (unsigned)c);
                    out += buf;
                }
        }
    }
    return out + L"\"";
}

void JsonWriter::lead(const wchar_t* key) {
    if (comma_) out_ += L',';
    comma_ = true;
    if (key) out_ += jsonQuote(key) + L':';
}

JsonWriter& JsonWriter::beginObject(const wchar_t* key) {
    lead(key);
    out_ += L'{';
    comma_ = false;
    return *this;
}

JsonWriter& JsonWriter::endObject() {
    out_ += L'}';
    comma_ = true;
    return *this;
}

JsonWriter& JsonWriter::beginArray(const wchar_t* key) {
    lead(key);
    out_ += L'[';
    comma_ = false;
    return *this;
}

JsonWriter& JsonWriter::endArray() {
    out_ += L']';
    comma_ = true;
    return *this;
}

JsonWriter& JsonWriter::str(const wchar_t* key, const std::wstring& value) {
    lead(key);
    out_ += jsonQuote(value);
    return *this;
}

JsonWriter& JsonWriter::num(const wchar_t* key, int value) {
    lead(key);
    out_ += std::to_wstring(value);
    return *this;
}

JsonWriter& JsonWriter::flag(const wchar_t* key, bool value) {
    lead(key);
    out_ += value ? L"true" : L"false";
    return *this;
}

JsonWriter& JsonWriter::value(const wchar_t* key, const JsonValue& v) {
    lead(key);
    switch (v.type) {
        case JsonValue::String: out_ += jsonQuote(v.text); break;
        case JsonValue::Bool: out_ += v.flag ? L"true" : L"false"; break;
        case JsonValue::Number: out_ += numberText(v.number); break;
        default: out_ += L"null"; break;
    }
    return *this;
}

namespace {

bool readNode(Reader& r, JsonNode& n, int depth) {
    r.space();
    if (r.i >= r.s.size() || depth > 64) return false;
    n = JsonNode{};
    wchar_t c = r.s[r.i];
    if (c == L'"') {
        n.type = JsonNode::String;
        return r.string(n.text);
    }
    if (c == L'{' || c == L'[') {
        bool object = c == L'{';
        wchar_t close = object ? L'}' : L']';
        n.type = object ? JsonNode::Object : JsonNode::Array;
        ++r.i;
        if (r.take(close)) return true;
        for (;;) {
            std::wstring key;
            if (object && (!r.string(key) || !r.take(L':'))) return false;
            JsonNode inner;
            if (!readNode(r, inner, depth + 1)) return false;
            if (object) n.keys.push_back(std::move(key));
            n.items.push_back(std::move(inner));
            if (r.take(close)) return true;
            if (!r.take(L',')) return false;
        }
    }
    if (r.word(L"true")) return n.type = JsonNode::Bool, n.flag = true, true;
    if (r.word(L"false")) return n.type = JsonNode::Bool, true;
    if (r.word(L"null")) return true;
    wchar_t* end = nullptr;
    double d = wcstod(r.s.c_str() + r.i, &end);
    if (end == r.s.c_str() + r.i || !std::isfinite(d)) return false;
    r.i = (size_t)(end - r.s.c_str());
    n.type = JsonNode::Number;
    n.number = d;
    return true;
}

}  // namespace

const JsonNode* JsonNode::get(const wchar_t* key) const {
    if (type != Object) return nullptr;
    for (size_t i = keys.size(); i-- > 0;)
        if (keys[i] == key) return &items[i];
    return nullptr;
}

bool parseJsonTree(const std::wstring& json, JsonNode& out) {
    Reader r{json};
    JsonNode n;
    if (!readNode(r, n, 0)) return out = JsonNode{}, false;
    r.space();
    if (r.i != json.size()) return out = JsonNode{}, false;
    out = std::move(n);
    return true;
}

}  // namespace kf
