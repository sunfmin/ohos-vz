#ifndef OHAGENT_JSON_H
#define OHAGENT_JSON_H

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ohagent {

class Json {
public:
    enum class Type { Null, Bool, Int, Double, String, Array, Object };

    Json() : type_(Type::Null) {}
    Json(std::nullptr_t) : type_(Type::Null) {}
    Json(bool b) : type_(Type::Bool), bool_val_(b) {}
    Json(int v) : type_(Type::Int), int_val_(v) {}
    Json(int64_t v) : type_(Type::Int), int_val_(v) {}
    Json(uint64_t v) : type_(Type::Int), int_val_(static_cast<int64_t>(v)) {}
    Json(double d) : type_(Type::Double), double_val_(d) {}
    Json(const char* s) : type_(Type::String), str_val_(s ? s : "") {}
    Json(std::string s) : type_(Type::String), str_val_(std::move(s)) {}

    static Json array() {
        Json j;
        j.type_ = Type::Array;
        return j;
    }

    static Json object() {
        Json j;
        j.type_ = Type::Object;
        return j;
    }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_int() const { return type_ == Type::Int; }
    bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool def = false) const { return is_bool() ? bool_val_ : def; }
    int64_t as_int(int64_t def = 0) const {
        if (type_ == Type::Int) return int_val_;
        if (type_ == Type::Double) return static_cast<int64_t>(double_val_);
        return def;
    }
    double as_double(double def = 0.0) const {
        if (type_ == Type::Double) return double_val_;
        if (type_ == Type::Int) return static_cast<double>(int_val_);
        return def;
    }
    const std::string& as_string() const {
        static const std::string empty;
        return is_string() ? str_val_ : empty;
    }
    std::string string_or(const std::string& def) const {
        return is_string() ? str_val_ : def;
    }

    const std::vector<Json>& as_array() const {
        static const std::vector<Json> empty;
        return is_array() ? arr_val_ : empty;
    }
    std::vector<Json>& as_array_mut() {
        if (!is_array()) {
            type_ = Type::Array;
            arr_val_.clear();
        }
        return arr_val_;
    }

    const std::map<std::string, Json>& as_object() const {
        static const std::map<std::string, Json> empty;
        return is_object() ? obj_val_ : empty;
    }
    std::map<std::string, Json>& as_object_mut() {
        if (!is_object()) {
            type_ = Type::Object;
            obj_val_.clear();
        }
        return obj_val_;
    }

    void push_back(Json v) {
        as_array_mut().push_back(std::move(v));
    }

    Json& operator[](const std::string& key) {
        return as_object_mut()[key];
    }

    const Json* get(const std::string& key) const {
        if (!is_object()) return nullptr;
        auto it = obj_val_.find(key);
        return it == obj_val_.end() ? nullptr : &it->second;
    }

    std::string get_string(const std::string& key, const std::string& def = "") const {
        const Json* v = get(key);
        return v ? v->string_or(def) : def;
    }

    int64_t get_int(const std::string& key, int64_t def = 0) const {
        const Json* v = get(key);
        return v ? v->as_int(def) : def;
    }

    bool get_bool(const std::string& key, bool def = false) const {
        const Json* v = get(key);
        return v ? v->as_bool(def) : def;
    }

    std::string dump() const {
        std::string out;
        dump_into(out);
        return out;
    }

    static bool parse(const std::string& text, Json& out, std::string* err = nullptr) {
        size_t pos = 0;
        skip_ws(text, pos);
        if (!parse_value(text, pos, out, err)) return false;
        skip_ws(text, pos);
        if (pos != text.size()) {
            if (err) *err = "trailing characters after JSON value";
            return false;
        }
        return true;
    }

private:
    Type type_ = Type::Null;
    bool bool_val_ = false;
    int64_t int_val_ = 0;
    double double_val_ = 0.0;
    std::string str_val_;
    std::vector<Json> arr_val_;
    std::map<std::string, Json> obj_val_;

    static void escape_string(const std::string& s, std::string& out) {
        out.push_back('"');
        for (unsigned char c : s) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

    void dump_into(std::string& out) const {
        switch (type_) {
            case Type::Null:
                out += "null";
                break;
            case Type::Bool:
                out += bool_val_ ? "true" : "false";
                break;
            case Type::Int:
                out += std::to_string(int_val_);
                break;
            case Type::Double: {
                if (!std::isfinite(double_val_)) {
                    out += "null";
                } else {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.15g", double_val_);
                    out += buf;
                }
                break;
            }
            case Type::String:
                escape_string(str_val_, out);
                break;
            case Type::Array:
                out.push_back('[');
                for (size_t i = 0; i < arr_val_.size(); ++i) {
                    if (i > 0) out.push_back(',');
                    arr_val_[i].dump_into(out);
                }
                out.push_back(']');
                break;
            case Type::Object: {
                out.push_back('{');
                bool first = true;
                for (const auto& kv : obj_val_) {
                    if (!first) out.push_back(',');
                    first = false;
                    escape_string(kv.first, out);
                    out.push_back(':');
                    kv.second.dump_into(out);
                }
                out.push_back('}');
                break;
            }
        }
    }

    static void skip_ws(const std::string& s, size_t& pos) {
        while (pos < s.size() &&
               (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
            ++pos;
        }
    }

    static void append_utf8(uint32_t cp, std::string& out) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    static bool parse_hex4(const std::string& s, size_t& pos, uint32_t& out) {
        if (pos + 4 > s.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
            else return false;
        }
        out = v;
        return true;
    }

    static bool parse_string(const std::string& s, size_t& pos, std::string& out, std::string* err) {
        if (pos >= s.size() || s[pos] != '"') {
            if (err) *err = "expected '\"'";
            return false;
        }
        ++pos;
        out.clear();
        while (pos < s.size()) {
            char c = s[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= s.size()) {
                    if (err) *err = "unterminated escape";
                    return false;
                }
                char e = s[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(s, pos, cp)) {
                            if (err) *err = "invalid unicode escape";
                            return false;
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF && pos + 2 <= s.size() &&
                            s[pos] == '\\' && s[pos + 1] == 'u') {
                            pos += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(s, pos, low) || low < 0xDC00 || low > 0xDFFF) {
                                if (err) *err = "invalid surrogate pair";
                                return false;
                            }
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                        append_utf8(cp, out);
                        break;
                    }
                    default:
                        if (err) *err = "unknown escape sequence";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "unterminated string";
        return false;
    }

    static bool parse_number(const std::string& s, size_t& pos, Json& out, std::string* err) {
        size_t start = pos;
        if (pos < s.size() && s[pos] == '-') ++pos;
        if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) {
            if (err) *err = "invalid number";
            return false;
        }
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        bool is_float = false;
        if (pos < s.size() && s[pos] == '.') {
            is_float = true;
            ++pos;
            if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) {
                if (err) *err = "invalid fraction";
                return false;
            }
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            is_float = true;
            ++pos;
            if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
            if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) {
                if (err) *err = "invalid exponent";
                return false;
            }
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        }
        std::string sub = s.substr(start, pos - start);
        if (is_float) {
            out = Json(std::strtod(sub.c_str(), nullptr));
        } else {
            out = Json(static_cast<int64_t>(std::strtoll(sub.c_str(), nullptr, 10)));
        }
        return true;
    }

    static bool parse_value(const std::string& s, size_t& pos, Json& out, std::string* err,
                            int depth = 0) {
        if (depth > 64) {
            if (err) *err = "JSON nesting too deep";
            return false;
        }
        skip_ws(s, pos);
        if (pos >= s.size()) {
            if (err) *err = "unexpected end of input";
            return false;
        }
        char c = s[pos];
        if (c == 'n') {
            if (s.compare(pos, 4, "null") == 0) {
                pos += 4;
                out = Json(nullptr);
                return true;
            }
            if (err) *err = "invalid literal";
            return false;
        }
        if (c == 't') {
            if (s.compare(pos, 4, "true") == 0) {
                pos += 4;
                out = Json(true);
                return true;
            }
            if (err) *err = "invalid literal";
            return false;
        }
        if (c == 'f') {
            if (s.compare(pos, 5, "false") == 0) {
                pos += 5;
                out = Json(false);
                return true;
            }
            if (err) *err = "invalid literal";
            return false;
        }
        if (c == '"') {
            std::string str;
            if (!parse_string(s, pos, str, err)) return false;
            out = Json(std::move(str));
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parse_number(s, pos, out, err);
        }
        if (c == '[') {
            ++pos;
            out = Json::array();
            skip_ws(s, pos);
            if (pos < s.size() && s[pos] == ']') {
                ++pos;
                return true;
            }
            while (pos < s.size()) {
                Json elem;
                if (!parse_value(s, pos, elem, err, depth + 1)) return false;
                out.push_back(std::move(elem));
                skip_ws(s, pos);
                if (pos < s.size() && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < s.size() && s[pos] == ']') {
                    ++pos;
                    return true;
                }
                if (err) *err = "expected ',' or ']'";
                return false;
            }
            if (err) *err = "unterminated array";
            return false;
        }
        if (c == '{') {
            ++pos;
            out = Json::object();
            skip_ws(s, pos);
            if (pos < s.size() && s[pos] == '}') {
                ++pos;
                return true;
            }
            while (pos < s.size()) {
                skip_ws(s, pos);
                std::string key;
                if (!parse_string(s, pos, key, err)) return false;
                skip_ws(s, pos);
                if (pos >= s.size() || s[pos] != ':') {
                    if (err) *err = "expected ':'";
                    return false;
                }
                ++pos;
                Json val;
                if (!parse_value(s, pos, val, err, depth + 1)) return false;
                out[key] = std::move(val);
                skip_ws(s, pos);
                if (pos < s.size() && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < s.size() && s[pos] == '}') {
                    ++pos;
                    return true;
                }
                if (err) *err = "expected ',' or '}'";
                return false;
            }
            if (err) *err = "unterminated object";
            return false;
        }
        if (err) *err = "unexpected character";
        return false;
    }
};

}  // namespace ohagent

#endif
