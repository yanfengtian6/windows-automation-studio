#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace s1 {

struct Error : std::runtime_error {
    std::string code;
    Error(std::string code, const std::string& message) : std::runtime_error(message), code(std::move(code)) {}
};

inline void require(bool valid, const char* code, const char* message) {
    if (!valid) throw Error(code, message);
}

class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json, std::less<>>;
    Json() = default;
    Json(bool value) : value_(value) {}
    Json(int value) : value_(static_cast<int64_t>(value)) {}
    Json(int64_t value) : value_(value) {}
    Json(double value);
    Json(const char* value) : value_(std::string(value)) {}
    Json(std::string value) : value_(std::move(value)) {}
    Json(Array value) : value_(std::move(value)) {}
    Json(Object value) : value_(std::move(value)) {}

    static Json object(std::initializer_list<Object::value_type> fields = {}) { return Object(fields); }
    static Json array(std::initializer_list<Json> values = {}) { return Array(values); }
    const Object& fields() const { return read<Object>("expected object"); }
    const Array& items() const { return read<Array>("expected array"); }
    Array& items();
    const std::string& string() const { return read<std::string>("expected string"); }
    int64_t number() const { return read<int64_t>("expected integer"); }
    double real() const;
    bool isNumber() const { return std::holds_alternative<int64_t>(value_) || std::holds_alternative<double>(value_); }
    bool isInteger() const { return std::holds_alternative<int64_t>(value_); }
    bool isString() const { return std::holds_alternative<std::string>(value_); }
    bool isBool() const { return std::holds_alternative<bool>(value_); }
    bool boolean() const { return read<bool>("expected boolean"); }
    bool null() const { return std::holds_alternative<std::monostate>(value_); }
    const Json& at(std::string_view key) const;
    const Json* find(std::string_view key) const;
    Json& operator[](const std::string& key);
    bool operator==(const Json& other) const { return value_ == other.value_; }
    bool operator!=(const Json& other) const { return !(*this == other); }
    std::string dump() const;
    static Json parse(std::string_view bytes);

private:
    template<class T>
    const T& read(const char* message) const {
        const auto value = std::get_if<T>(&value_);
        require(value != nullptr, "InvalidJson", message);
        return *value;
    }
    void dumpTo(std::string& text) const;
    std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object> value_;
};

inline constexpr size_t maxDocument = 256 * 1024;
std::wstring wide(std::string_view bytes);
std::string utf8(std::wstring_view text);

std::string textField(const Json& value, std::string_view key, size_t maxLength, bool allowEmpty = false);
int intField(const Json& value, std::string_view key, int min, int max);
bool hasField(const Json& value, std::string_view key);
void version(const Json& value);
Json request(const char* operation, Json arguments = Json::object());
Json success(Json data = Json::object());
Json failure(const std::string& code, const std::string& message);

} // namespace s1
