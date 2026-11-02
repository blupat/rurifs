#ifndef BLURAYFS_DUMP_JSON_WRITER_HPP
#define BLURAYFS_DUMP_JSON_WRITER_HPP

#include <cstdint>
#include <ostream>
#include <string_view>

namespace blurayfs {

class ObjectScope;
class ArrayScope;

class JsonWriter {
 public:
  explicit JsonWriter(std::ostream& out) noexcept;

  [[nodiscard]] ObjectScope object();

  [[nodiscard]] ArrayScope array();

 private:
  friend class ObjectScope;
  friend class ArrayScope;

  void write_value(std::string_view text);

  // `const char*` は `bool` へ標準変換されるため、この多重定義がないと
  // `write_value("text")` が `write_value(true)` に解決されてしまう。
  void write_value(const char* text);

  void write_value(std::uint64_t number);

  void write_value(std::int64_t number);

  void write_value(bool flag);

  void write_null();

  void write_quoted(std::string_view text);

  void write_raw(char character);

  std::ostream& out_;
};

class ObjectScope {
 public:
  ~ObjectScope();

  ObjectScope(const ObjectScope&) = delete;
  ObjectScope(ObjectScope&&) = delete;
  ObjectScope& operator=(const ObjectScope&) = delete;
  ObjectScope& operator=(ObjectScope&&) = delete;

  void entry(std::string_view key, std::string_view text);

  void entry(std::string_view key, const char* text);

  void entry(std::string_view key, std::uint64_t number);

  void entry(std::string_view key, std::int64_t number);

  void entry(std::string_view key, bool flag);

  void null_entry(std::string_view key);

  [[nodiscard]] ObjectScope object(std::string_view key);

  [[nodiscard]] ArrayScope array(std::string_view key);

 private:
  friend class JsonWriter;
  friend class ArrayScope;

  explicit ObjectScope(JsonWriter& writer);

  void write_key(std::string_view key);

  JsonWriter& writer_;
  bool empty_ = true;
};

class ArrayScope {
 public:
  ~ArrayScope();

  ArrayScope(const ArrayScope&) = delete;
  ArrayScope(ArrayScope&&) = delete;
  ArrayScope& operator=(const ArrayScope&) = delete;
  ArrayScope& operator=(ArrayScope&&) = delete;

  void value(std::string_view text);

  void value(const char* text);

  void value(std::uint64_t number);

  void value(std::int64_t number);

  void value(bool flag);

  void null_value();

  [[nodiscard]] ObjectScope object();

  [[nodiscard]] ArrayScope array();

 private:
  friend class JsonWriter;
  friend class ObjectScope;

  explicit ArrayScope(JsonWriter& writer);

  void write_separator();

  JsonWriter& writer_;
  bool empty_ = true;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DUMP_JSON_WRITER_HPP
