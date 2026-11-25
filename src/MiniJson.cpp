#include "MiniJson.h"

#include <Windows.h>

#include <cwchar>
#include <cwctype>

namespace json {

const Value* Value::Find(const wchar_t* key) const {
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& entry : object) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

std::wstring Value::GetString(const wchar_t* key, const std::wstring& fallback) const {
    const Value* v = Find(key);
    return (v && v->type == Type::String) ? v->string : fallback;
}

double Value::GetNumber(const wchar_t* key, double fallback) const {
    const Value* v = Find(key);
    return (v && v->type == Type::Number) ? v->number : fallback;
}

bool Value::GetBool(const wchar_t* key, bool fallback) const {
    const Value* v = Find(key);
    return (v && v->type == Type::Bool) ? v->boolean : fallback;
}

void Value::Set(const wchar_t* key, Value value) {
    type = Type::Object;
    for (auto& entry : object) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return;
        }
    }
    object.emplace_back(key, std::move(value));
}

namespace {

class Parser {
public:
    explicit Parser(const std::wstring& text) : s_(text) {}

    bool ParseDocument(Value& out) {
        if (!ParseValue(out, 0)) {
            return false;
        }
        SkipSpace();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void SkipSpace() {
        while (pos_ < s_.size() && (s_[pos_] == L' ' || s_[pos_] == L'\t' || s_[pos_] == L'\n' ||
                                    s_[pos_] == L'\r' || s_[pos_] == 0xFEFF)) {
            ++pos_;
        }
    }

    bool Literal(const wchar_t* word) {
        const size_t n = wcslen(word);
        if (s_.compare(pos_, n, word) != 0) {
            return false;
        }
        pos_ += n;
        return true;
    }

    bool ParseValue(Value& out, int depth) {
        if (depth > kMaxDepth) {
            return false;
        }
        SkipSpace();
        if (pos_ >= s_.size()) {
            return false;
        }
        const wchar_t c = s_[pos_];
        if (c == L'{') return ParseObject(out, depth);
        if (c == L'[') return ParseArray(out, depth);
        if (c == L'"') { out.type = Value::Type::String; return ParseString(out.string); }
        if (Literal(L"true")) { out = Value::MakeBool(true); return true; }
        if (Literal(L"false")) { out = Value::MakeBool(false); return true; }
        if (Literal(L"null")) { out = Value(); return true; }
        return ParseNumber(out);
    }

    bool ParseNumber(Value& out) {
        const wchar_t* begin = s_.c_str() + pos_;
        wchar_t* end = nullptr;
        const double n = wcstod(begin, &end);
        if (end == begin) {
            return false;
        }
        pos_ += static_cast<size_t>(end - begin);
        out = Value::MakeNumber(n);
        return true;
    }

    bool ParseString(std::wstring& out) {
        ++pos_;  // opening quote
        out.clear();
        while (pos_ < s_.size()) {
            const wchar_t c = s_[pos_++];
            if (c == L'"') {
                return true;
            }
            if (c != L'\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) {
                return false;
            }
            const wchar_t e = s_[pos_++];
            switch (e) {
            case L'"': out.push_back(L'"'); break;
            case L'\\': out.push_back(L'\\'); break;
            case L'/': out.push_back(L'/'); break;
            case L'b': out.push_back(L'\b'); break;
            case L'f': out.push_back(L'\f'); break;
            case L'n': out.push_back(L'\n'); break;
            case L'r': out.push_back(L'\r'); break;
            case L't': out.push_back(L'\t'); break;
            case L'u': {
                if (pos_ + 4 > s_.size()) {
                    return false;
                }
                unsigned code = 0;
                for (int i = 0; i < 4; ++i) {
                    const wchar_t h = s_[pos_++];
                    code <<= 4;
                    if (h >= L'0' && h <= L'9') code |= h - L'0';
                    else if (h >= L'a' && h <= L'f') code |= h - L'a' + 10;
                    else if (h >= L'A' && h <= L'F') code |= h - L'A' + 10;
                    else return false;
                }
                out.push_back(static_cast<wchar_t>(code));  // UTF-16 code unit
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool ParseArray(Value& out, int depth) {
        ++pos_;
        out = Value::MakeArray();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == L']') {
            ++pos_;
            return true;
        }
        for (;;) {
            Value item;
            if (!ParseValue(item, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(item));
            SkipSpace();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == L',') { ++pos_; continue; }
            if (s_[pos_] == L']') { ++pos_; return true; }
            return false;
        }
    }

    bool ParseObject(Value& out, int depth) {
        ++pos_;
        out = Value::MakeObject();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == L'}') {
            ++pos_;
            return true;
        }
        for (;;) {
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != L'"') {
                return false;
            }
            std::wstring key;
            if (!ParseString(key)) {
                return false;
            }
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != L':') {
                return false;
            }
            ++pos_;
            Value item;
            if (!ParseValue(item, depth + 1)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(item));
            SkipSpace();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == L',') { ++pos_; continue; }
            if (s_[pos_] == L'}') { ++pos_; return true; }
            return false;
        }
    }

    const std::wstring& s_;
    size_t pos_ = 0;
};

void WriteString(const std::wstring& s, std::wstring& out) {
    out.push_back(L'"');
    for (const wchar_t c : s) {
        switch (c) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (c < 0x20) {
                wchar_t buf[8]{};
                swprintf_s(buf, L"\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(c);
            }
        }
    }
    out.push_back(L'"');
}

void WriteValue(const Value& v, std::wstring& out, int indent) {
    const std::wstring pad(static_cast<size_t>(indent + 1) * 2, L' ');
    const std::wstring closePad(static_cast<size_t>(indent) * 2, L' ');
    switch (v.type) {
    case Value::Type::Null: out += L"null"; break;
    case Value::Type::Bool: out += v.boolean ? L"true" : L"false"; break;
    case Value::Type::Number: {
        wchar_t buf[64]{};
        swprintf_s(buf, L"%.15g", v.number);
        out += buf;
        break;
    }
    case Value::Type::String: WriteString(v.string, out); break;
    case Value::Type::Array:
        if (v.array.empty()) { out += L"[]"; break; }
        out += L"[\n";
        for (size_t i = 0; i < v.array.size(); ++i) {
            out += pad;
            WriteValue(v.array[i], out, indent + 1);
            out += (i + 1 < v.array.size()) ? L",\n" : L"\n";
        }
        out += closePad + L"]";
        break;
    case Value::Type::Object:
        if (v.object.empty()) { out += L"{}"; break; }
        out += L"{\n";
        for (size_t i = 0; i < v.object.size(); ++i) {
            out += pad;
            WriteString(v.object[i].first, out);
            out += L": ";
            WriteValue(v.object[i].second, out, indent + 1);
            out += (i + 1 < v.object.size()) ? L",\n" : L"\n";
        }
        out += closePad + L"}";
        break;
    }
}

}  // namespace

bool Parse(const std::wstring& text, Value& out) {
    Parser parser(text);
    return parser.ParseDocument(out);
}

std::wstring Write(const Value& value) {
    std::wstring out;
    WriteValue(value, out, 0);
    out.push_back(L'\n');
    return out;
}

bool ReadFileUtf8(const std::wstring& path, std::wstring& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = bytes.empty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        return false;
    }
    bytes.resize(read);
    const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    out.assign(static_cast<size_t>(n), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), n);
    }
    return true;
}

bool WriteFileAtomic(const std::wstring& path, const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string bytes(static_cast<size_t>(n), '\0');
    if (n > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), n, nullptr, nullptr);
    }

    const std::wstring temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = bytes.empty() || WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok || written != bytes.size()) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

}  // namespace json
