// FM4ever Setup: a small JSON reader for content\inventory.json (no JSON library is in the
// SDK's installed set).
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fm4setup {

struct JsonValue {
  enum class Type { kNull, kBool, kNumber, kString, kArray, kObject };
  Type type = Type::kNull;
  bool boolean = false;
  double number = 0;
  std::string string;
  std::vector<JsonValue> array;
  std::vector<std::pair<std::string, JsonValue>> object;

  // Defined below, where JsonValue is complete: libstdc++ checks std::pair<std::string, JsonValue> for
  // completeness when the implicit members are made inside the class (the Linux build).
  JsonValue();
  JsonValue(const JsonValue&);
  JsonValue(JsonValue&&) noexcept;
  JsonValue& operator=(const JsonValue&);
  JsonValue& operator=(JsonValue&&) noexcept;
  ~JsonValue();

  bool IsString() const { return type == Type::kString; }
  bool IsNumber() const { return type == Type::kNumber; }
  bool IsArray() const { return type == Type::kArray; }
  bool IsObject() const { return type == Type::kObject; }
  const JsonValue* Find(std::string_view key) const;
  std::string Str(std::string_view key, std::string fallback = {}) const;
  double Num(std::string_view key, double fallback = 0) const;
  bool Bool(std::string_view key, bool fallback = false) const;
};

inline JsonValue::JsonValue() = default;
inline JsonValue::JsonValue(const JsonValue&) = default;
inline JsonValue::JsonValue(JsonValue&&) noexcept = default;
inline JsonValue& JsonValue::operator=(const JsonValue&) = default;
inline JsonValue& JsonValue::operator=(JsonValue&&) noexcept = default;
inline JsonValue::~JsonValue() = default;

// Parses UTF-8 JSON text. On failure returns false and says where in *error.
bool ParseJson(std::string_view text, JsonValue& out, std::string* error);

}  // namespace fm4setup
