#pragma once

// Minimal JSON value, parser and writer (UTF-16 strings). Just enough for
// launcher.json; not a general-purpose library.

#include <string>
#include <utility>
#include <vector>

namespace json {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::wstring string;
    std::vector<Value> array;
    std::vector<std::pair<std::wstring, Value>> object;  // keeps key order

    static Value MakeObject() { Value v; v.type = Type::Object; return v; }
    static Value MakeArray() { Value v; v.type = Type::Array; return v; }
    static Value MakeString(std::wstring s) { Value v; v.type = Type::String; v.string = std::move(s); return v; }
    static Value MakeNumber(double n) { Value v; v.type = Type::Number; v.number = n; return v; }
    static Value MakeBool(bool b) { Value v; v.type = Type::Bool; v.boolean = b; return v; }

    bool IsObject() const { return type == Type::Object; }
    bool IsArray() const { return type == Type::Array; }

    const Value* Find(const wchar_t* key) const;
    std::wstring GetString(const wchar_t* key, const std::wstring& fallback = {}) const;
    double GetNumber(const wchar_t* key, double fallback = 0.0) const;
    bool GetBool(const wchar_t* key, bool fallback = false) const;

    void Set(const wchar_t* key, Value value);
};

bool Parse(const std::wstring& text, Value& out);
std::wstring Write(const Value& value);

// UTF-8 file helpers. WriteFileAtomic writes to a temp file and then replaces.
bool ReadFileUtf8(const std::wstring& path, std::wstring& out);
bool WriteFileAtomic(const std::wstring& path, const std::wstring& text);

}  // namespace json
