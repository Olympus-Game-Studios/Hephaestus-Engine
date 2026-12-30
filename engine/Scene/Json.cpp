#include "Json.h"

#include <charconv>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
void AppendUtf8(std::string& out, unsigned int codepoint) {
    if (codepoint <= 0x7F) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((codepoint >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((codepoint >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | ((codepoint >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}
}

JsonParser::JsonParser(std::string_view source)
    : m_Begin(source.data()), m_Cursor(source.data()), m_End(source.data() + source.size()) {
}

bool JsonParser::Parse(JsonValue& outValue, std::string& outError) {
    outError.clear();
    SkipWhitespace();
    if (!ParseValue(outValue)) {
        outError = m_Error.empty() ? std::string("Malformed json.") : m_Error;
        return false;
    }
    SkipWhitespace();
    if (m_Cursor != m_End) {
        outError = "Unexpected trailing characters in json.";
        return false;
    }
    return true;
}

void JsonParser::SkipWhitespace() {
    // The C-locale isspace set, without a locale-dependent call per character.
    while (m_Cursor < m_End && (*m_Cursor == ' ' || (*m_Cursor >= '\t' && *m_Cursor <= '\r'))) {
        ++m_Cursor;
    }
}

bool JsonParser::SetError(const std::string& error) {
    if (m_Error.empty()) {
        m_Error = error;
    }
    return false;
}

bool JsonParser::ParseValue(JsonValue& value) {
    SkipWhitespace();
    if (m_Cursor == m_End) {
        return SetError("Unexpected end of input.");
    }

    char ch = *m_Cursor;
    switch (ch) {
        case '"': return ParseString(value);
        case '{': return ParseObject(value);
        case '[': return ParseArray(value);
        case 't': return ParseLiteral("true", JsonValue::Type::Bool, value, true);
        case 'f': return ParseLiteral("false", JsonValue::Type::Bool, value, false);
        case 'n': return ParseLiteral("null", JsonValue::Type::Null, value, false);
        default:
            if (ch == '-' || (ch >= '0' && ch <= '9')) {
                return ParseNumber(value);
            }
            break;
    }

    return SetError("Unexpected token while parsing json.");
}

bool JsonParser::ParseLiteral(const char* literal, JsonValue::Type type, JsonValue& value, bool boolValue) {
    const char* cursor = m_Cursor;
    while (*literal) {
        if (cursor >= m_End || *cursor != *literal) {
            return SetError("Unexpected token while parsing json.");
        }
        ++cursor;
        ++literal;
    }
    m_Cursor = cursor;
    value.type = type;
    value.boolValue = boolValue;
    return true;
}

bool JsonParser::ParseString(JsonValue& value) {
    std::string result;
    if (!ParseStringInternal(result)) {
        return false;
    }
    value.type = JsonValue::Type::String;
    value.stringValue = std::move(result);
    return true;
}

bool JsonParser::ParseStringInternal(std::string& out) {
    if (m_Cursor == m_End || *m_Cursor != '"') {
        return SetError("Expected '""' at beginning of string.");
    }
    ++m_Cursor;
    out.clear();

    while (m_Cursor != m_End) {
        // Append unescaped runs in one call instead of character by character.
        const char* run = m_Cursor;
        while (m_Cursor != m_End && *m_Cursor != '"' && *m_Cursor != '\\') {
            ++m_Cursor;
        }
        out.append(run, m_Cursor);
        if (m_Cursor == m_End) {
            break;
        }
        char ch = *m_Cursor++;
        if (ch == '"') {
            return true;
        }
        if (ch == '\\') {
            if (m_Cursor == m_End) {
                return SetError("Unexpected end of input in string.");
            }
            char escape = *m_Cursor++;
            switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (m_End - m_Cursor < 4) {
                        return SetError("Invalid unicode escape sequence.");
                    }
                    unsigned int codepoint = 0;
                    for (int i = 0; i < 4; ++i) {
                        char hex = *m_Cursor++;
                        codepoint <<= 4;
                        if (hex >= '0' && hex <= '9') codepoint += static_cast<unsigned int>(hex - '0');
                        else if (hex >= 'a' && hex <= 'f') codepoint += static_cast<unsigned int>(10 + hex - 'a');
                        else if (hex >= 'A' && hex <= 'F') codepoint += static_cast<unsigned int>(10 + hex - 'A');
                        else return SetError("Invalid unicode escape sequence.");
                    }
                    AppendUtf8(out, codepoint);
                    break;
                }
                default:
                    return SetError("Invalid escape sequence in string.");
            }
        } else {
            out.push_back(ch);
        }
    }
    return SetError("Unexpected end of input in string.");
}

bool JsonParser::ParseNumber(JsonValue& value) {
    // from_chars parses in place, is locale-independent and rounds like strtod in the C locale.
    double number = 0.0;
    auto [end, error] = std::from_chars(m_Cursor, m_End, number, std::chars_format::general);
    if (error == std::errc::result_out_of_range) {
        // Keep strtod's result for out-of-range literals (inf or 0) rather than rejecting the document.
        const std::string token(m_Cursor, end);
        number = std::strtod(token.c_str(), nullptr);
    } else if (error != std::errc() || end == m_Cursor) {
        return SetError("Invalid number format.");
    }
    m_Cursor = end;
    value.type = JsonValue::Type::Number;
    value.numberValue = number;
    return true;
}

bool JsonParser::ParseArray(JsonValue& value) {
    if (*m_Cursor != '[') {
        return SetError("Expected '[' at beginning of array.");
    }
    ++m_Cursor;
    value.type = JsonValue::Type::Array;
    value.arrayValue.clear();

    SkipWhitespace();
    if (m_Cursor < m_End && *m_Cursor == ']') {
        ++m_Cursor;
        return true;
    }

    while (m_Cursor < m_End) {
        // Parse in place: the element's subtree is never moved.
        if (!ParseValue(value.arrayValue.emplace_back())) {
            return false;
        }
        SkipWhitespace();
        if (m_Cursor < m_End && *m_Cursor == ',') {
            ++m_Cursor;
            SkipWhitespace();
            continue;
        }
        if (m_Cursor < m_End && *m_Cursor == ']') {
            ++m_Cursor;
            return true;
        }
        return SetError("Expected ',' or ']' in array.");
    }
    return SetError("Unexpected end of input in array.");
}

bool JsonParser::ParseObject(JsonValue& value) {
    if (*m_Cursor != '{') {
        return SetError("Expected '{' at beginning of object.");
    }
    ++m_Cursor;
    value.type = JsonValue::Type::Object;
    value.objectValue.clear();

    SkipWhitespace();
    if (m_Cursor < m_End && *m_Cursor == '}') {
        ++m_Cursor;
        return true;
    }

    while (m_Cursor < m_End) {
        SkipWhitespace();
        std::string key;
        if (!ParseStringInternal(key)) {
            return false;
        }
        SkipWhitespace();
        if (m_Cursor >= m_End || *m_Cursor != ':') {
            return SetError("Expected ':' after object key.");
        }
        ++m_Cursor;
        SkipWhitespace();
        // A repeated key keeps its first value, as unordered_map::emplace did.
        auto [slot, inserted] = value.objectValue.emplace(std::move(key));
        JsonValue duplicate;
        if (!ParseValue(inserted ? slot->second : duplicate)) {
            return false;
        }
        SkipWhitespace();
        if (m_Cursor < m_End && *m_Cursor == ',') {
            ++m_Cursor;
            SkipWhitespace();
            continue;
        }
        if (m_Cursor < m_End && *m_Cursor == '}') {
            ++m_Cursor;
            return true;
        }
        return SetError("Expected ',' or '}' in object.");
    }
    return SetError("Unexpected end of input in object.");
}
