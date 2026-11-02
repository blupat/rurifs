#include "blurayfs/dump/json_writer.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace blurayfs {
namespace {

template <typename Build>
[[nodiscard]] std::string written_by(Build build) {
  std::ostringstream out;
  JsonWriter writer(out);
  build(writer);
  return out.str();
}

// スコープ型の API に値を裸で書く手段は無い。配列に 1 つだけ書いてから
// 前後の `[` `]` を落とし、値そのものを突き合わせる。
template <typename Build>
[[nodiscard]] std::string value_written_by(Build build) {
  const std::string json = written_by([&build](JsonWriter& writer) {
    ArrayScope array = writer.array();
    build(array);
  });
  return json.substr(1, json.size() - 2);
}

// TU-18-01
TEST(JsonWriterTest, WritesAnEmptyObject) {
  const std::string json =
      written_by([](JsonWriter& writer) { ObjectScope root = writer.object(); });

  EXPECT_EQ(json, "{}");
}

// TU-18-02
TEST(JsonWriterTest, WritesAnEmptyArray) {
  const std::string json = written_by([](JsonWriter& writer) { ArrayScope root = writer.array(); });

  EXPECT_EQ(json, "[]");
}

// TU-18-03
TEST(JsonWriterTest, WritesOneKeyAndStringValue) {
  const std::string json = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    root.entry("k", std::string_view{"v"});
  });

  EXPECT_EQ(json, R"({"k":"v"})");
}

// TU-18-04
TEST(JsonWriterTest, SeparatesTwoMembersWithAComma) {
  const std::string json = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    root.entry("a", std::uint64_t{1});
    root.entry("b", std::uint64_t{2});
  });

  EXPECT_EQ(json, R"({"a":1,"b":2})");
}

// TU-18-05
TEST(JsonWriterTest, ClosesNestedObjectsAndArraysInOrder) {
  const std::string json = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    {
      ArrayScope list = root.array("list");
      {
        ObjectScope item = list.object();
        item.entry("n", std::uint64_t{1});
      }
      {
        ObjectScope empty = list.object();
      }
      {
        ArrayScope inner = list.array();
        inner.value(std::uint64_t{2});
      }
    }
    root.entry("tail", true);
  });

  EXPECT_EQ(json, R"({"list":[{"n":1},{},[2]],"tail":true})");
}

// TU-18-06
TEST(JsonWriterTest, EscapesQuotesAndBackslashes) {
  const std::string value =
      value_written_by([](ArrayScope& array) { array.value(std::string_view{R"(a"b\c)"}); });

  EXPECT_EQ(value, R"("a\"b\\c")");
}

// TU-18-07
TEST(JsonWriterTest, EscapesControlCharactersAsUnicodeSequences) {
  // 短縮形を持つ 0x09 / 0x0A / 0x0D 以外の制御文字。
  // 0x0F は下位ニブルが 10 以上になる経路を通す。
  const std::string source{'\x00', '\x01', '\x0f', '\x1f'};
  const std::string value =
      value_written_by([&source](ArrayScope& array) { array.value(std::string_view{source}); });

  EXPECT_EQ(value, R"("\u0000\u0001\u000f\u001f")");
}

// TU-18-08
TEST(JsonWriterTest, UsesShortEscapesForNewlineTabAndReturn) {
  const std::string value =
      value_written_by([](ArrayScope& array) { array.value(std::string_view{"a\nb\tc\rd"}); });

  EXPECT_EQ(value, R"("a\nb\tc\rd")");
}

// TU-18-09
TEST(JsonWriterTest, WritesTheLargestUnsignedValueWithoutLoss) {
  const std::string value = value_written_by(
      [](ArrayScope& array) { array.value(std::numeric_limits<std::uint64_t>::max()); });

  EXPECT_EQ(value, "18446744073709551615");
}

// TU-18-10
TEST(JsonWriterTest, WritesNegativeSignedValues) {
  const std::string value =
      value_written_by([](ArrayScope& array) { array.value(std::int64_t{-42}); });

  EXPECT_EQ(value, "-42");

  const std::string json = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    root.entry("n", std::int64_t{-42});
  });

  EXPECT_EQ(json, R"({"n":-42})");
}

// TU-18-11
TEST(JsonWriterTest, WritesBooleanLiterals) {
  const std::string json = written_by([](JsonWriter& writer) {
    ArrayScope root = writer.array();
    root.value(true);
    root.value(false);
  });

  EXPECT_EQ(json, "[true,false]");
}

// TU-18-12
TEST(JsonWriterTest, WritesNull) {
  const std::string in_object = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    root.null_entry("k");
  });

  EXPECT_EQ(in_object, R"({"k":null})");

  const std::string in_array = value_written_by([](ArrayScope& array) { array.null_value(); });

  EXPECT_EQ(in_array, "null");
}

// TU-18-13
TEST(JsonWriterTest, SeparatesArrayElementsWithoutKeys) {
  const std::string json = written_by([](JsonWriter& writer) {
    ArrayScope root = writer.array();
    root.value(std::string_view{"a"});
    root.value(std::int64_t{-1});
    root.null_value();
  });

  EXPECT_EQ(json, R"(["a",-1,null])");
}

// TU-18-14
TEST(JsonWriterTest, EscapesNonAsciiBytesOneByteAtATime) {
  // U+00E9 (2 バイト) と U+4E2D (3 バイト) の UTF-8 表現。
  const std::string value = value_written_by(
      [](ArrayScope& array) { array.value(std::string_view{"\xc3\xa9\xe4\xb8\xad"}); });

  EXPECT_EQ(value, R"("\u00c3\u00a9\u00e4\u00b8\u00ad")");
}

// TU-18-20
TEST(JsonWriterTest, EscapesTheDeleteCharacter) {
  const std::string value =
      value_written_by([](ArrayScope& array) { array.value(std::string_view{"\x7f"}); });

  EXPECT_EQ(value, R"("\u007f")");
}

// TU-18-19
TEST(JsonWriterTest, AcceptsAStringLiteralAsAStringValue) {
  // `const char*` は bool へ標準変換されるため、多重定義がないと `true` になる。
  const std::string value = value_written_by([](ArrayScope& array) { array.value("text"); });

  EXPECT_EQ(value, R"("text")");

  const std::string json = written_by([](JsonWriter& writer) {
    ObjectScope root = writer.object();
    root.entry("k", "text");
  });

  EXPECT_EQ(json, R"({"k":"text"})");
}

}  // namespace
}  // namespace blurayfs
