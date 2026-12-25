#include "json_util.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace json {

namespace {

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s), pos_(0) {
        // Skip UTF-8 BOM if present
        if (s_.size() >= 3 &&
            static_cast<unsigned char>(s_[0]) == 0xEF &&
            static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    bool parseRoot(Value& out, std::string* err) {
        skipWsAndComments();
        if (!parseValue(out, 0, err)) return false;
        skipWsAndComments();
        return true;
    }

private:
    void skipWsAndComments() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
                continue;
            }
            if (c == '/' && pos_ + 1 < s_.size()) {
                if (s_[pos_ + 1] == '/') {
                    pos_ += 2;
                    while (pos_ < s_.size() && s_[pos_] != '\n') ++pos_;
                    continue;
                }
                if (s_[pos_ + 1] == '*') {
                    pos_ += 2;
                    while (pos_ + 1 < s_.size() && !(s_[pos_] == '*' && s_[pos_ + 1] == '/')) {
                        ++pos_;
                    }
                    if (pos_ + 1 < s_.size()) pos_ += 2;
                    continue;
                }
            }
            break;
        }
    }

    bool parseValue(Value& out, int depth, std::string* err) {
        if (depth > 64) {
            if (err) *err = "JSON nesting too deep";
            return false;
        }
        skipWsAndComments();
        if (pos_ >= s_.size()) {
            if (err) *err = "Unexpected end of JSON";
            return false;
        }

        char c = s_[pos_];
        if (c == '{') return parseObject(out, depth + 1, err);
        if (c == '[') return parseArray(out, depth + 1, err);
        if (c == '"') {
            out = Value{};
            out.type = Value::Type::String;
            return parseString(out.str_val, err);
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = Value{};
            out.type = Value::Type::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = Value{};
            out.type = Value::Type::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = Value{};
            out.type = Value::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber(out, err);
        }

        if (err) *err = std::string("Unexpected token in JSON at offset ") + std::to_string(pos_);
        return false;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_ + i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        pos_ += 4;
        out = v;
        return true;
    }

    bool parseString(std::string& out, std::string* err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            if (err) *err = "Expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    if (err) *err = "Unterminated escape";
                    return false;
                }
                char esc = s_[pos_++];
                switch (esc) {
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
                        if (!parseHex4(cp)) {
                            if (err) *err = "Invalid \\u escape";
                            return false;
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF &&
                            pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parseHex4(low)) {
                                if (err) *err = "Invalid surrogate pair";
                                return false;
                            }
                            if (low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default:
                        out.push_back(esc);
                        break;
                }
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "Unterminated JSON string";
        return false;
    }

    bool parseNumber(Value& out, std::string* err) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        std::string token = s_.substr(start, pos_ - start);
        char* endptr = nullptr;
        double val = std::strtod(token.c_str(), &endptr);
        if (!endptr || endptr == token.c_str()) {
            if (err) *err = "Invalid number";
            return false;
        }
        out = Value{};
        out.type = Value::Type::Number;
        out.num_val = val;
        return true;
    }

    bool parseArray(Value& out, int depth, std::string* err) {
        ++pos_;  // '['
        out = Value{};
        out.type = Value::Type::Array;
        skipWsAndComments();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            Value elem;
            if (!parseValue(elem, depth, err)) return false;
            out.arr_val.push_back(std::move(elem));
            skipWsAndComments();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                skipWsAndComments();
                // Allow trailing comma in JSONC
                if (pos_ < s_.size() && s_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (err) *err = "Expected ',' or ']' in array";
            return false;
        }
        if (err) *err = "Unterminated JSON array";
        return false;
    }

    bool parseObject(Value& out, int depth, std::string* err) {
        ++pos_;  // '{'
        out = Value{};
        out.type = Value::Type::Object;
        skipWsAndComments();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            skipWsAndComments();
            std::string key;
            if (!parseString(key, err)) return false;
            skipWsAndComments();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                if (err) *err = "Expected ':' after object key";
                return false;
            }
            ++pos_;
            Value val;
            if (!parseValue(val, depth, err)) return false;
            out.obj_val[std::move(key)] = std::move(val);
            skipWsAndComments();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                skipWsAndComments();
                // Allow trailing comma in JSONC
                if (pos_ < s_.size() && s_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (err) *err = "Expected ',' or '}' in object";
            return false;
        }
        if (err) *err = "Unterminated JSON object";
        return false;
    }

    const std::string& s_;
    size_t pos_;
};

}  // namespace

bool parse(const std::string& input, Value& out, std::string* err) {
    Parser p(input);
    return p.parseRoot(out, err);
}

std::string quote(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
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
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

}  // namespace json
