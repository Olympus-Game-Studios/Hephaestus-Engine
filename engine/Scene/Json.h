#pragma once

#include <cstddef>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

struct JsonValue;

/**
 * JSON object members in document (insertion) order, with the subset of the
 * std::unordered_map interface the engine uses. A flat vector replaces the
 * former per-value hash map: MSVC's unordered_map allocates even when empty and
 * its move constructor is not noexcept, so every parsed number, string and
 * array element cost heap allocations and vector growth deep-copied subtrees.
 * Keys are unique; like unordered_map::emplace, inserting an existing key keeps
 * the first value.
 */
class JsonObject {
public:
    using value_type = std::pair<std::string, JsonValue>;
    using iterator = std::vector<value_type>::iterator;
    using const_iterator = std::vector<value_type>::const_iterator;
    using size_type = std::size_t;

    // shortcut: lookups scan linearly; fine for authored objects (tens of keys), add an index if a
    // format ever needs objects with thousands of keys looked up one by one.
    iterator find(std::string_view key);
    const_iterator find(std::string_view key) const;
    size_type count(std::string_view key) const;
    bool contains(std::string_view key) const { return count(key) != 0; }

    JsonValue& operator[](std::string key);
    JsonValue& at(std::string_view key);
    const JsonValue& at(std::string_view key) const;

    template <typename Key, typename... Args>
    std::pair<iterator, bool> emplace(Key&& key, Args&&... args);

    size_type erase(std::string_view key);
    iterator erase(const_iterator position);

    // Bodies follow JsonValue: the member type is incomplete inside this class.
    iterator begin();
    iterator end();
    const_iterator begin() const;
    const_iterator end() const;
    size_type size() const;
    bool empty() const;
    void clear();
    void reserve(size_type count);

private:
    std::vector<value_type> m_items;
};

struct JsonValue {
    enum class Type {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    Type type = Type::Null;
    bool boolValue = false;
    double numberValue = 0.0;
    std::string stringValue;
    std::vector<JsonValue> arrayValue;
    JsonObject objectValue;

    bool IsNull() const { return type == Type::Null; }
    bool IsBool() const { return type == Type::Bool; }
    bool IsNumber() const { return type == Type::Number; }
    bool IsString() const { return type == Type::String; }
    bool IsArray() const { return type == Type::Array; }
    bool IsObject() const { return type == Type::Object; }

    bool AsBool(bool fallback = false) const { return IsBool() ? boolValue : fallback; }
    double AsNumber(double fallback = 0.0) const { return IsNumber() ? numberValue : fallback; }
    const std::string& AsString() const { return stringValue; }
    const std::vector<JsonValue>& AsArray() const { return arrayValue; }
    const JsonObject& AsObject() const { return objectValue; }

    const JsonValue* Find(std::string_view key) const {
        if (!IsObject()) {
            return nullptr;
        }
        auto it = objectValue.find(key);
        return it != objectValue.end() ? &it->second : nullptr;
    }
};

inline JsonObject::iterator JsonObject::begin() { return m_items.begin(); }
inline JsonObject::iterator JsonObject::end() { return m_items.end(); }
inline JsonObject::const_iterator JsonObject::begin() const { return m_items.begin(); }
inline JsonObject::const_iterator JsonObject::end() const { return m_items.end(); }
inline JsonObject::size_type JsonObject::size() const { return m_items.size(); }
inline bool JsonObject::empty() const { return m_items.empty(); }
inline void JsonObject::clear() { m_items.clear(); }
inline void JsonObject::reserve(size_type count) { m_items.reserve(count); }
inline JsonObject::iterator JsonObject::erase(const_iterator position) { return m_items.erase(position); }
inline JsonObject::size_type JsonObject::count(std::string_view key) const { return find(key) != end() ? 1 : 0; }

inline JsonObject::iterator JsonObject::find(std::string_view key) {
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        if (it->first == key) return it;
    }
    return m_items.end();
}

inline JsonObject::const_iterator JsonObject::find(std::string_view key) const {
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        if (it->first == key) return it;
    }
    return m_items.end();
}

inline JsonValue& JsonObject::operator[](std::string key) {
    auto it = find(key);
    if (it != m_items.end()) return it->second;
    return m_items.emplace_back(std::move(key), JsonValue{}).second;
}

inline JsonValue& JsonObject::at(std::string_view key) {
    auto it = find(key);
    if (it == m_items.end()) throw std::out_of_range("JsonObject::at: missing key");
    return it->second;
}

inline const JsonValue& JsonObject::at(std::string_view key) const {
    auto it = find(key);
    if (it == m_items.end()) throw std::out_of_range("JsonObject::at: missing key");
    return it->second;
}

template <typename Key, typename... Args>
std::pair<JsonObject::iterator, bool> JsonObject::emplace(Key&& key, Args&&... args) {
    auto it = find(std::string_view(key));
    if (it != m_items.end()) return {it, false};
    m_items.emplace_back(std::piecewise_construct, std::forward_as_tuple(std::forward<Key>(key)),
                         std::forward_as_tuple(std::forward<Args>(args)...));
    return {std::prev(m_items.end()), true};
}

inline JsonObject::size_type JsonObject::erase(std::string_view key) {
    auto it = find(key);
    if (it == m_items.end()) return 0;
    m_items.erase(it);
    return 1;
}

class JsonParser {
public:
    explicit JsonParser(std::string_view source);

    bool Parse(JsonValue& outValue, std::string& outError);

private:
    const char* m_Begin;
    const char* m_Cursor;
    const char* m_End;
    std::string m_Error;

    bool ParseValue(JsonValue& value);
    bool ParseString(JsonValue& value);
    bool ParseObject(JsonValue& value);
    bool ParseArray(JsonValue& value);
    bool ParseNumber(JsonValue& value);
    bool ParseLiteral(const char* literal, JsonValue::Type type, JsonValue& value, bool boolValue);
    bool ParseStringInternal(std::string& out);
    void SkipWhitespace();
    bool SetError(const std::string& error);
};
