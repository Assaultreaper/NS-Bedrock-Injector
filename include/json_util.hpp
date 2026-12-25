#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace json {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
    std::vector<Value> arr_val;
    std::map<std::string, Value> obj_val;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const Value* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj_val.find(key);
        return it == obj_val.end() ? nullptr : &it->second;
    }

    std::string getString(const std::string& key, const std::string& def = "") const {
        const Value* v = get(key);
        return (v && v->isString()) ? v->str_val : def;
    }

    bool getBool(const std::string& key, bool def = false) const {
        const Value* v = get(key);
        return (v && v->isBool()) ? v->bool_val : def;
    }

    int64_t getInt(const std::string& key, int64_t def = 0) const {
        const Value* v = get(key);
        return (v && v->isNumber()) ? static_cast<int64_t>(v->num_val) : def;
    }
};

// Parses standard JSON and JSONC (UTF-8 BOM, // and /* */ comments, trailing commas).
bool parse(const std::string& input, Value& out, std::string* err = nullptr);

// Escapes a UTF-8 string as a JSON string literal (including surrounding quotes).
std::string quote(const std::string& s);

}  // namespace json
