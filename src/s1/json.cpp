#include "json.hpp"
#include "../probes/win.hpp"

#include <charconv>
#include <cmath>

namespace s1 {

Json::Json(double value) : value_(value) {
    require(std::isfinite(value), "InvalidJson", "expected finite number");
}

double Json::real() const {
    if (const auto integer = std::get_if<int64_t>(&value_)) return static_cast<double>(*integer);
    return read<double>("expected number");
}

std::wstring wide(std::string_view bytes) {
    if (bytes.empty()) return {};
    require(bytes.size() <= maxDocument, "Limit", "UTF-8 input too large");
    const int length = static_cast<int>(bytes.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
    require(count > 0, "InvalidUtf8", "invalid UTF-8");
    std::wstring result(count, L'\0');
    s0::win(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, result.data(), count)
            == count, "decode UTF-8");
    return result;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    require(text.size() <= maxDocument, "Limit", "UTF-16 input too large");
    const int length = static_cast<int>(text.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    require(count > 0, "InvalidUtf16", "invalid UTF-16");
    std::string result(count, '\0');
    s0::win(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                                result.data(), count, nullptr, nullptr) == count, "encode UTF-8");
    return result;
}

Json::Array& Json::items() {
    auto* value = std::get_if<Array>(&value_);
    require(value != nullptr, "InvalidJson", "expected array");
    return *value;
}

const Json* Json::find(std::string_view key) const {
    const auto& object = fields();
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &found->second;
}

const Json& Json::at(std::string_view key) const {
    if (const auto field = find(key)) return *field;
    throw Error("MissingField", "missing field: " + std::string(key));
}

Json& Json::operator[](const std::string& key) {
    auto* value = std::get_if<Object>(&value_);
    require(value != nullptr, "InvalidJson", "expected object");
    return (*value)[key];
}

namespace {

void quote(std::string& into, std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    into += '"';
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            into += '\\';
            into += static_cast<char>(ch);
        } else if (ch < 32) {
            into += "\\u00";
            into += hex[ch >> 4];
            into += hex[ch & 15];
        } else {
            into += static_cast<char>(ch);
        }
    }
    into += '"';
}

class Parser {
public:
    explicit Parser(std::string_view input) : input_(input) {}

    Json parse() {
        auto result = value(0);
        space();
        require(input_.empty(), "InvalidJson", "unexpected trailing data");
        return result;
    }

private:
    char peek() const { return input_.empty() ? '\0' : input_.front(); }
    char take() {
        require(!input_.empty(), "InvalidJson", "unexpected end of JSON");
        const char ch = peek();
        input_.remove_prefix(1);
        return ch;
    }
    void space() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') take();
    }
    bool expect(char ch) {
        space();
        if (peek() != ch) return false;
        take();
        return true;
    }
    void need(char ch) { require(expect(ch), "InvalidJson", "unexpected JSON token"); }
    void literal(std::string_view data) {
        require(input_.substr(0, data.size()) == data, "InvalidJson", "invalid JSON literal");
        input_.remove_prefix(data.size());
    }
    static bool digit(char ch) { return ch >= '0' && ch <= '9'; }
    Json numberValue() {
        const auto start = input_.data();
        if (peek() == '-') take();
        require(digit(peek()), "InvalidJson", "expected signed integer");
        if (peek() == '0') take();
        else while (digit(peek())) take();
        bool fractional = false;
        if (peek() == '.') {
            fractional = true;
            take();
            require(digit(peek()), "InvalidJson", "missing fractional digits");
            while (digit(peek())) take();
        }
        if (peek() == 'e' || peek() == 'E') {
            fractional = true;
            take();
            if (peek() == '+' || peek() == '-') take();
            require(digit(peek()), "InvalidJson", "missing exponent digits");
            while (digit(peek())) take();
        }
        if (fractional) {
            double result = 0;
            const auto end = std::from_chars(start, input_.data(), result);
            require(end.ec == std::errc{} && end.ptr == input_.data(), "InvalidJson", "number out of range");
            return Json(result);
        }
        int64_t result = 0;
        const auto end = std::from_chars(start, input_.data(), result);
        require(end.ec == std::errc{} && end.ptr == input_.data(), "InvalidJson", "integer out of range");
        return result;
    }
    wchar_t hexUnit() {
        wchar_t unit = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = take();
            int digitValue = -1;
            if (digit(ch)) digitValue = ch - '0';
            else if (ch >= 'a' && ch <= 'f') digitValue = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') digitValue = ch - 'A' + 10;
            require(digitValue >= 0, "InvalidJson", "invalid Unicode escape");
            unit = static_cast<wchar_t>(unit * 16 + digitValue);
        }
        return unit;
    }
    std::string string() {
        need('"');
        std::string result;
        for (;;) {
            const char ch = take();
            if (ch == '"') return result;
            require(static_cast<unsigned char>(ch) >= 32, "InvalidJson", "unescaped control character");
            if (ch != '\\') { result += ch; continue; }
            switch (take()) {
            case '"': result += '"'; break;
            case '/': result += '/'; break;
            case '\\': result += '\\'; break;
            case 'b': result += '\b'; break;
            case 'f': result += '\f'; break;
            case 'n': result += '\n'; break;
            case 'r': result += '\r'; break;
            case 't': result += '\t'; break;
            case 'u': {
                std::wstring decoded(1, hexUnit());
                if (decoded[0] >= 0xD800 && decoded[0] <= 0xDBFF) {
                    literal("\\u");
                    decoded += hexUnit();
                }
                result += utf8(decoded);
                break;
            }
            default: throw Error("InvalidJson", "unknown escape");
            }
        }
    }
    Json value(unsigned depth) {
        require(depth < 32, "Limit", "JSON nesting too deep");
        space();
        switch (peek()) {
        case '"': return string();
        case 'n': literal("null"); return {};
        case 'f': literal("false"); return false;
        case 't': literal("true"); return true;
        case '{': {
            take();
            Json::Object result;
            if (expect('}')) return result;
            do {
                auto key = string();
                need(':');
                const bool added = result.emplace(std::move(key), value(depth + 1)).second;
                require(added, "InvalidJson", "duplicate object key");
            } while (expect(','));
            need('}');
            return result;
        }
        case '[': {
            take();
            Json::Array result;
            if (expect(']')) return result;
            do { result.push_back(value(depth + 1)); } while (expect(','));
            need(']');
            return result;
        }
        default: return numberValue();
        }
    }

    std::string_view input_;
};

} // namespace

void Json::dumpTo(std::string& text) const {
    if (null()) { text += "null"; return; }
    if (const auto flag = std::get_if<bool>(&value_)) { text += *flag ? "true" : "false"; return; }
    if (const auto number = std::get_if<int64_t>(&value_)) { text += std::to_string(*number); return; }
    if (const auto number = std::get_if<double>(&value_)) {
        char output[64];
        const auto result = std::to_chars(output, output + sizeof(output), *number);
        require(result.ec == std::errc{}, "InvalidJson", "cannot encode number");
        const std::string_view encoded(output, result.ptr - output);
        text += encoded;
        if (encoded.find_first_of(".eE") == std::string_view::npos) text += ".0";
        return;
    }
    if (const auto string = std::get_if<std::string>(&value_)) { quote(text, *string); return; }
    if (const auto array = std::get_if<Array>(&value_)) {
        text += '[';
        bool first = true;
        for (const auto& item : *array) {
            if (!std::exchange(first, false)) text += ',';
            item.dumpTo(text);
        }
        text += ']';
        return;
    }
    text += '{';
    bool first = true;
    for (const auto& [key, item] : fields()) {
        if (!std::exchange(first, false)) text += ',';
        quote(text, key);
        text += ':';
        item.dumpTo(text);
    }
    text += '}';
}

std::string Json::dump() const {
    std::string result;
    dumpTo(result);
    require(result.size() <= maxDocument, "Limit", "JSON document too large");
    return result;
}

Json Json::parse(std::string_view bytes) {
    require(!bytes.empty() && bytes.size() <= maxDocument, "Limit", "invalid JSON document size");
    wide(bytes);
    return Parser(bytes).parse();
}

std::string textField(const Json& value, std::string_view key, size_t maxLength, bool allowEmpty) {
    const auto& text = value.at(key).string();
    require(text.size() <= maxLength && (allowEmpty || !text.empty()) && text.find('\0') == std::string::npos,
            "InvalidField", "invalid text field");
    return text;
}

int intField(const Json& value, std::string_view key, int min, int max) {
    const auto number = value.at(key).number();
    require(number >= min && number <= max, "InvalidField", "integer outside allowed range");
    return static_cast<int>(number);
}

bool hasField(const Json& value, std::string_view key) { return value.find(key) != nullptr; }

void version(const Json& value) {
    require(value.at("v").number() == 1, "Version", "unsupported protocol version");
}

Json request(const char* operation, Json arguments) {
    return Json::object({{"v", 1}, {"op", operation}, {"args", std::move(arguments)}});
}

Json success(Json data) { return Json::object({{"v", 1}, {"ok", true}, {"data", std::move(data)}}); }

Json failure(const std::string& code, const std::string& message) {
    return Json::object({{"v", 1}, {"ok", false}, {"code", code}, {"message", message}});
}

} // namespace s1
