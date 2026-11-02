#include "blurayfs/dump/json_writer.hpp"

#include <cstdint>
#include <ostream>
#include <string_view>
#include <type_traits>

namespace blurayfs {

namespace {

// これ未満のコードポイントを制御文字として扱う (RFC 8259 7)。
constexpr std::uint8_t kControlCharacterLimit = 0x20;

constexpr std::uint8_t kPrintableAsciiLimit = 0x7F;

[[nodiscard]] bool needs_unicode_escape(char character) noexcept {
  const auto code = static_cast<unsigned char>(character);
  if (code < kControlCharacterLimit) {
    return true;
  }
  return code >= kPrintableAsciiLimit;
}

[[nodiscard]] char hex_digit(std::uint8_t nibble) noexcept {
  if (nibble < 10) {
    return static_cast<char>('0' + nibble);
  }
  return static_cast<char>('a' + (nibble - 10));
}

void write_unicode_escape(std::ostream& out, char character) {
  const auto code = static_cast<std::uint8_t>(character);
  out << "\\u00" << hex_digit(static_cast<std::uint8_t>(code >> 4U))
      << hex_digit(static_cast<std::uint8_t>(code & 0x0FU));
}

void write_escaped(std::ostream& out, char character) {
  switch (character) {
    case '"':
      out << R"(\")";
      return;
    case '\\':
      out << R"(\\)";
      return;
    case '\n':
      out << R"(\n)";
      return;
    case '\r':
      out << R"(\r)";
      return;
    case '\t':
      out << R"(\t)";
      return;
    default:
      break;
  }
  if (needs_unicode_escape(character)) {
    write_unicode_escape(out, character);
    return;
  }
  out << character;
}

template <typename Scope>
concept AcceptsKeyedEntry = requires(Scope& scope) { scope.entry("k", std::uint64_t{1}); };

template <typename Scope>
concept AcceptsBareValue = requires(Scope& scope) { scope.value(std::uint64_t{1}); };

static_assert(!AcceptsKeyedEntry<ArrayScope>, "ArrayScope はキー付きの要素を受け付けない");
static_assert(AcceptsKeyedEntry<ObjectScope>, "ObjectScope はキー付きの要素を受け付ける");

static_assert(!AcceptsBareValue<ObjectScope>, "ObjectScope はキー無しの値を受け付けない");
static_assert(AcceptsBareValue<ArrayScope>, "ArrayScope はキー無しの値を受け付ける");

static_assert(!std::is_copy_constructible_v<ObjectScope>, "ObjectScope はコピー構築できない");
static_assert(!std::is_move_constructible_v<ObjectScope>, "ObjectScope はムーブ構築できない");
static_assert(!std::is_copy_constructible_v<ArrayScope>, "ArrayScope はコピー構築できない");
static_assert(!std::is_move_constructible_v<ArrayScope>, "ArrayScope はムーブ構築できない");

}  // namespace

JsonWriter::JsonWriter(std::ostream& out) noexcept : out_(out) {}

ObjectScope JsonWriter::object() { return ObjectScope{*this}; }

ArrayScope JsonWriter::array() { return ArrayScope{*this}; }

void JsonWriter::write_value(std::string_view text) { write_quoted(text); }

void JsonWriter::write_value(const char* text) { write_value(std::string_view{text}); }

void JsonWriter::write_value(std::uint64_t number) { out_ << number; }

void JsonWriter::write_value(std::int64_t number) { out_ << number; }

void JsonWriter::write_value(bool flag) { out_ << (flag ? "true" : "false"); }

void JsonWriter::write_null() { out_ << "null"; }

void JsonWriter::write_quoted(std::string_view text) {
  out_ << '"';
  for (const char character : text) {
    write_escaped(out_, character);
  }
  out_ << '"';
}

void JsonWriter::write_raw(char character) { out_ << character; }

ObjectScope::ObjectScope(JsonWriter& writer) : writer_(writer) { writer_.write_raw('{'); }

ObjectScope::~ObjectScope() { writer_.write_raw('}'); }

void ObjectScope::entry(std::string_view key, std::string_view text) {
  write_key(key);
  writer_.write_value(text);
}

void ObjectScope::entry(std::string_view key, const char* text) {
  write_key(key);
  writer_.write_value(text);
}

void ObjectScope::entry(std::string_view key, std::uint64_t number) {
  write_key(key);
  writer_.write_value(number);
}

void ObjectScope::entry(std::string_view key, std::int64_t number) {
  write_key(key);
  writer_.write_value(number);
}

void ObjectScope::entry(std::string_view key, bool flag) {
  write_key(key);
  writer_.write_value(flag);
}

void ObjectScope::null_entry(std::string_view key) {
  write_key(key);
  writer_.write_null();
}

ObjectScope ObjectScope::object(std::string_view key) {
  write_key(key);
  return ObjectScope{writer_};
}

ArrayScope ObjectScope::array(std::string_view key) {
  write_key(key);
  return ArrayScope{writer_};
}

void ObjectScope::write_key(std::string_view key) {
  if (!empty_) {
    writer_.write_raw(',');
  }
  empty_ = false;
  writer_.write_quoted(key);
  writer_.write_raw(':');
}

ArrayScope::ArrayScope(JsonWriter& writer) : writer_(writer) { writer_.write_raw('['); }

ArrayScope::~ArrayScope() { writer_.write_raw(']'); }

void ArrayScope::value(std::string_view text) {
  write_separator();
  writer_.write_value(text);
}

void ArrayScope::value(const char* text) {
  write_separator();
  writer_.write_value(text);
}

void ArrayScope::value(std::uint64_t number) {
  write_separator();
  writer_.write_value(number);
}

void ArrayScope::value(std::int64_t number) {
  write_separator();
  writer_.write_value(number);
}

void ArrayScope::value(bool flag) {
  write_separator();
  writer_.write_value(flag);
}

void ArrayScope::null_value() {
  write_separator();
  writer_.write_null();
}

ObjectScope ArrayScope::object() {
  write_separator();
  return ObjectScope{writer_};
}

ArrayScope ArrayScope::array() {
  write_separator();
  return ArrayScope{writer_};
}

void ArrayScope::write_separator() {
  if (!empty_) {
    writer_.write_raw(',');
  }
  empty_ = false;
}

}  // namespace blurayfs
