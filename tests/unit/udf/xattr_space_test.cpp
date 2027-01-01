#include "rurifs/udf/xattr_space.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/extended_attribute.hpp"
#include "rurifs/udf/xattr_mapper.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

constexpr LogicalBlockAddress kLocation{.logical_block_number = 7, .partition_reference_number = 1};
constexpr std::size_t kRoomy = 2048;
constexpr std::size_t kHeaderSize = 24;

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

std::uint32_t le32(std::span<const std::byte> data, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

// `offset` の属性の Implementation Identifier が `identifier` か
bool identifier_at(std::span<const std::byte> space, std::size_t offset,
                   std::string_view identifier) {
  const std::span<const std::byte> recorded = space.subspan(offset + 17, identifier.size());
  return std::ranges::equal(recorded, identifier,
                            [](std::byte left, char right) { return left == std::byte(right); });
}

std::vector<XattrEntry> mapped(std::span<const std::byte> space) {
  Logger logger;
  ParseFailureLog failures{16};
  const ExtendedAttributeParser parser{logger};
  const XattrMapper mapper{logger};
  const std::vector<RawExtendedAttribute> raw =
      parser.parse(space, ExtendedAttributeSpace::kEmbedded, kLocation, failures, "/f");
  return mapper.map(raw, kLocation, failures, "/f");
}

ExtendedAttributeSpaces with(const ExtendedAttributeSpaces& spaces, std::string_view name,
                             std::optional<std::string_view> value, std::size_t room = kRoomy) {
  std::optional<std::span<const std::byte>> bytes;
  std::vector<std::byte> stored;
  if (value.has_value()) {
    stored = bytes_of(*value);
    bytes = std::span<const std::byte>{stored};
  }
  Result<ExtendedAttributeSpaces> result = with_xattr(spaces, name, bytes, room);
  const ExtendedAttributeSpaces* edited = result.value_or_null();
  return edited == nullptr ? ExtendedAttributeSpaces{} : *edited;
}

// `count` 個の小さな属性を持つ空間。`room` が 0 なら icb 側、大きければ embedded 側に置く
ExtendedAttributeSpaces spaces_with(std::size_t count, std::size_t room) {
  std::vector<XattrEntry> entries;
  entries.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    entries.push_back(XattrEntry{
        .name = "user.k" + std::to_string(index), .value = bytes_of("1"), .read_only = false});
  }
  return new_xattr_spaces(entries, room);
}

constexpr std::size_t kAttributeLimit = ExtendedAttributeParser::Limits{}.max_attributes;
constexpr std::size_t kEverything = std::size_t{1} << 20;

// TU-95-01
TEST(XattrSpaceTest, EncodesAnAttributeTheMapperReadsBack) {
  // Given
  const std::vector<std::byte> value = bytes_of("abc");

  // When
  const std::vector<std::byte> attribute = encode_xattr_attribute("user.a", value);

  // Then
  const std::vector<XattrEntry> entries = mapped(attribute);
  ASSERT_EQ(entries.size(), 1U);
  EXPECT_EQ(entries[0].name, "user.a");
  EXPECT_EQ(entries[0].value, value);
}

// TU-95-02
TEST(XattrSpaceTest, AddsToTheEmbeddedSpaceWithAHeader) {
  // When
  const ExtendedAttributeSpaces spaces = with({}, "user.a", "abc");

  // Then
  ASSERT_GE(spaces.embedded.size(), kHeaderSize);
  EXPECT_EQ(le32(spaces.embedded, 0) & 0xFFFFU, 262U);
  EXPECT_EQ(mapped(spaces.embedded).size(), 1U);
  EXPECT_TRUE(spaces.icb.empty());
}

// TU-95-03
TEST(XattrSpaceTest, ReplacesTheValueOfTheSameName) {
  // Given
  const ExtendedAttributeSpaces first = with({}, "user.a", "abc");

  // When
  const ExtendedAttributeSpaces spaces = with(first, "user.a", "xyzw");

  // Then
  const std::vector<XattrEntry> entries = mapped(spaces.embedded);
  ASSERT_EQ(entries.size(), 1U);
  EXPECT_EQ(entries[0].value, bytes_of("xyzw"));
}

// TU-95-04
TEST(XattrSpaceTest, RemovingTheLastAttributeEmptiesTheSpace) {
  // Given
  const ExtendedAttributeSpaces first = with({}, "user.a", "abc");

  // When
  const ExtendedAttributeSpaces spaces = with(first, "user.a", std::nullopt);

  // Then
  EXPECT_TRUE(spaces.embedded.empty());
}

// TU-95-05
TEST(XattrSpaceTest, KeepsTheBytesOfOtherAttributes) {
  // Given
  const std::vector<std::byte> finder =
      image::encode_implementation_use_attribute("*UDF Mac FinderInfo", bytes_of("finderinfo"));
  const std::vector<std::byte> times = image::encode_file_times_attribute(0, {});
  std::vector<std::byte> embedded = times;
  embedded.insert(embedded.end(), finder.begin(), finder.end());
  const std::vector<std::byte> mine = encode_xattr_attribute("user.a", bytes_of("abc"));
  embedded.insert(embedded.end(), mine.begin(), mine.end());

  // When
  const ExtendedAttributeSpaces spaces =
      with(ExtendedAttributeSpaces{.embedded = embedded, .icb = {}}, "user.a", std::nullopt);

  // Then
  std::vector<std::byte> expected = times;
  expected.insert(expected.end(), finder.begin(), finder.end());
  ASSERT_EQ(spaces.embedded.size(), kHeaderSize + expected.size());
  EXPECT_EQ(std::vector<std::byte>(spaces.embedded.begin() + kHeaderSize, spaces.embedded.end()),
            expected);
}

// TU-95-06
TEST(XattrSpaceTest, PutsTheAttributeInTheIcbSpaceWhenTheEmbeddedRoomIsExceeded) {
  // When
  const ExtendedAttributeSpaces spaces = with({}, "user.a", "abc", kHeaderSize);

  // Then
  EXPECT_TRUE(spaces.embedded.empty());
  EXPECT_EQ(mapped(spaces.icb).size(), 1U);
}

// TU-95-07
TEST(XattrSpaceTest, RemovesFromTheIcbSpace) {
  // Given
  const ExtendedAttributeSpaces first = with({}, "user.a", "abc", kHeaderSize);

  // When
  const ExtendedAttributeSpaces spaces = with(first, "user.a", std::nullopt);

  // Then
  EXPECT_TRUE(spaces.icb.empty());
}

// TU-95-08
TEST(XattrSpaceTest, PlacesImplementationUseAttributesBeforeApplicationUseAttributes) {
  // Given
  const std::vector<std::byte> application =
      image::encode_application_use_attribute("*app", bytes_of("data"));

  // When
  const ExtendedAttributeSpaces spaces =
      with(ExtendedAttributeSpaces{.embedded = application, .icb = {}}, "user.a", "abc");

  // Then
  const std::size_t mine = encode_xattr_attribute("user.a", bytes_of("abc")).size();
  ASSERT_EQ(spaces.embedded.size(), kHeaderSize + mine + application.size());
  EXPECT_EQ(le32(spaces.embedded, kHeaderSize), kImplementationUseAttributeType);
  EXPECT_EQ(le32(spaces.embedded, 16), kHeaderSize);
  EXPECT_EQ(le32(spaces.embedded, 20), kHeaderSize + mine);
}

// TU-95-09
TEST(XattrSpaceTest, RefusesSpacesBeyondThePerFileLimit) {
  // Given
  const std::vector<std::byte> value(kMaxExtendedAttributeBytes, std::byte{1});

  // When
  const Result<ExtendedAttributeSpaces> result =
      with_xattr({}, "user.a", std::span<const std::byte>{value}, kRoomy);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTooBig);
}

// TU-95-10
TEST(XattrSpaceTest, RefusesASpaceWhoseAttributeLengthExceedsIt) {
  // Given
  std::vector<std::byte> broken = encode_xattr_attribute("user.a", bytes_of("abc"));
  broken[8] = std::byte{0xF0};

  // When
  const Result<ExtendedAttributeSpaces> result = with_xattr(
      ExtendedAttributeSpaces{.embedded = broken, .icb = {}}, "user.b", std::nullopt, kRoomy);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-95-11
TEST(XattrSpaceTest, StampsTheHeaderLocation) {
  // Given
  ExtendedAttributeSpaces spaces = with({}, "user.a", "abc");

  // When
  stamp_attribute_header(spaces.embedded, 100);

  // Then
  const Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(spaces.embedded, 100);
  const std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  ASSERT_NE(descriptor, nullptr);
  EXPECT_NE(dynamic_cast<const ExtendedAttributeHeaderDescriptor*>(descriptor->get()), nullptr);
}

// TU-95-12
TEST(XattrSpaceTest, BuildsAnExtendedAttributeIcbEntry) {
  // Given
  const std::vector<AttributePiece> pieces{AttributePiece{
      .location = {.logical_block_number = 40, .partition_reference_number = 1}, .length = 4096}};

  // When
  const std::vector<std::byte> built = attribute_icb_entry(39, pieces, Timestamp{});

  // Then
  const Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(built, 39);
  const std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  ASSERT_NE(descriptor, nullptr);
  const auto* entry = dynamic_cast<const ExtendedFileEntry*>(descriptor->get());
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->icb_tag.file_type, 8U);
  EXPECT_EQ(entry->information_length, 4096U);
  ASSERT_EQ(entry->allocation_descriptors_or_embedded_data.size(), 16U);
  EXPECT_EQ(le32(entry->allocation_descriptors_or_embedded_data, 4), 40U);
}

// TU-95-13
TEST(XattrSpaceTest, SetsTheLocationOfAnAbsentGroupToAllOnes) {
  // When
  const ExtendedAttributeSpaces spaces = with({}, "user.a", "abc");

  // Then
  EXPECT_EQ(le32(spaces.embedded, 20), 0xFFFFFFFFU);
}

// TU-95-14
TEST(XattrSpaceTest, AlignsAnAttributeOfABlockOrMoreToBlockBoundaries) {
  // Given
  const std::vector<std::byte> small = encode_xattr_attribute("user.s", bytes_of("abc"));
  const ExtendedAttributeSpaces first = with({}, "user.s", "abc", 0);

  // When
  const ExtendedAttributeSpaces spaces = with(first, "user.big", std::string(3000, 'x'), 0);

  // Then
  const std::size_t big_offset = kLogicalBlockSize;
  const std::size_t big_length = std::size_t{2} * kLogicalBlockSize;
  ASSERT_EQ(spaces.icb.size(), big_offset + big_length);
  EXPECT_EQ(le32(spaces.icb, kHeaderSize + small.size() + 8),
            big_offset - kHeaderSize - small.size());
  EXPECT_EQ(le32(spaces.icb, big_offset + 8), big_length);
  EXPECT_TRUE(identifier_at(spaces.icb, kHeaderSize + small.size(), "*UDF FreeEASpace"));
  EXPECT_EQ(mapped(spaces.icb).size(), 2U);
}

// TU-95-15
TEST(XattrSpaceTest, SplitsAGapTooSmallForOneFreeSpaceAttribute) {
  // Given
  const std::string small_value(1932, 's');
  ASSERT_EQ(encode_xattr_attribute("user.s", bytes_of(small_value)).size(), 1996U);
  const ExtendedAttributeSpaces first = with({}, "user.s", small_value, 0);

  // When
  const ExtendedAttributeSpaces spaces = with(first, "user.big", std::string(3000, 'x'), 0);

  // Then
  const std::size_t gap_offset = kHeaderSize + 1996;
  EXPECT_EQ(le32(spaces.icb, gap_offset + 8), kLogicalBlockSize / 2);
  EXPECT_TRUE(identifier_at(spaces.icb, gap_offset, "*UDF FreeEASpace"));
  const std::size_t second_gap = gap_offset + (kLogicalBlockSize / 2);
  EXPECT_TRUE(identifier_at(spaces.icb, second_gap, "*UDF FreeEASpace"));
  const std::size_t big_offset = std::size_t{2} * kLogicalBlockSize;
  EXPECT_EQ(second_gap + le32(spaces.icb, second_gap + 8), big_offset);
  EXPECT_LT(le32(spaces.icb, second_gap + 8), kLogicalBlockSize);
  EXPECT_EQ(mapped(spaces.icb).size(), 2U);
}

// 長さ欄を `length` にした、共通部だけの属性（Attribute Type 1）
std::vector<std::byte> attribute_of_length(std::uint32_t length, std::size_t size) {
  std::vector<std::byte> attribute(size);
  attribute[0] = std::byte{1};
  for (std::size_t index = 0; index < 4; ++index) {
    attribute[8 + index] = static_cast<std::byte>((length >> (8 * index)) & 0xFFU);
  }
  return attribute;
}

ErrorCode refused_code(const ExtendedAttributeSpaces& spaces) {
  const Result<ExtendedAttributeSpaces> result = with_xattr(spaces, "user.b", std::nullopt, kRoomy);
  const Error* error = result.error_if_failed();
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

// TU-95-10
TEST(XattrSpaceTest, RefusesASpaceEndingInAPartialCommonPart) {
  EXPECT_EQ(refused_code({.embedded = std::vector<std::byte>(8), .icb = {}}),
            ErrorCode::kUnsupportedFormat);
}

// TU-95-10
TEST(XattrSpaceTest, RefusesAnAttributeShorterThanItsCommonPart) {
  EXPECT_EQ(refused_code({.embedded = attribute_of_length(8, 12), .icb = {}}),
            ErrorCode::kUnsupportedFormat);
}

// TU-95-10
TEST(XattrSpaceTest, RefusesAnAttributeLengthThatIsNotAMultipleOfFour) {
  EXPECT_EQ(refused_code({.embedded = attribute_of_length(14, 16), .icb = {}}),
            ErrorCode::kUnsupportedFormat);
}

// TU-95-10
TEST(XattrSpaceTest, RefusesABrokenIcbSpace) {
  EXPECT_EQ(refused_code({.embedded = {}, .icb = attribute_of_length(8, 12)}),
            ErrorCode::kUnsupportedFormat);
}

// TU-95-16
TEST(XattrSpaceTest, KeepsAShortImplementationUseAttribute) {
  // Given
  std::vector<std::byte> short_use = attribute_of_length(16, 16);
  short_use[0] = std::byte{0x00};
  short_use[1] = std::byte{0x08};

  // When
  const ExtendedAttributeSpaces spaces =
      with(ExtendedAttributeSpaces{.embedded = short_use, .icb = {}}, "user.a", std::nullopt);

  // Then
  ASSERT_EQ(spaces.embedded.size(), kHeaderSize + short_use.size());
  EXPECT_TRUE(std::ranges::equal(std::span{spaces.embedded}.subspan(kHeaderSize), short_use));
}

// TU-95-17
TEST(XattrSpaceTest, KeepsARurifsAttributeWhoseNameExceedsIt) {
  // Given
  std::vector<std::byte> broken = encode_xattr_attribute("user.abcdefgh", {});
  const std::string name(100, 'n');
  broken[50] = std::byte{100};

  // When
  const ExtendedAttributeSpaces spaces =
      with(ExtendedAttributeSpaces{.embedded = broken, .icb = {}}, name, std::nullopt);

  // Then
  EXPECT_EQ(spaces.embedded.size(), kHeaderSize + broken.size());
}

// TU-95-18
TEST(XattrSpaceTest, KeepsTheLengthOfALargeAttributeOfAnotherImplementation) {
  // Given
  const std::vector<std::byte> other =
      image::encode_implementation_use_attribute("*other", std::vector<std::byte>(2050));
  ASSERT_GE(other.size(), kLogicalBlockSize);

  // When
  const ExtendedAttributeSpaces spaces =
      with(ExtendedAttributeSpaces{.embedded = {}, .icb = other}, "user.a", std::nullopt);

  // Then
  EXPECT_EQ(le32(spaces.icb, kLogicalBlockSize + 8), other.size());
}

// TU-95-19
TEST(XattrSpaceTest, LeavesASpaceWithoutAHeaderUnstamped) {
  // Given
  std::vector<std::byte> space = encode_xattr_attribute("user.a", bytes_of("abc"));
  const std::vector<std::byte> before = space;

  // When
  stamp_attribute_header(space, 100);

  // Then
  EXPECT_EQ(space, before);
}

// TU-95-20
TEST(XattrSpaceTest, BuildsNewSpacesFromAttributes) {
  // Given
  const std::vector<XattrEntry> entries{
      XattrEntry{.name = "user.a", .value = bytes_of("abc"), .read_only = false},
      XattrEntry{.name = "user.b", .value = std::vector<std::byte>(3000), .read_only = false}};

  // When
  const ExtendedAttributeSpaces spaces = new_xattr_spaces(entries, kRoomy);

  // Then
  EXPECT_EQ(mapped(spaces.embedded).size(), 1U);
  EXPECT_EQ(mapped(spaces.icb).size(), 1U);
}

// TU-95-21
TEST(XattrSpaceTest, RefusesAnIcbSpaceWithMoreAttributesThanTheReaderReads) {
  // Given
  const ExtendedAttributeSpaces spaces = spaces_with(kAttributeLimit, 0);
  const std::vector<std::byte> value = bytes_of("1");

  // When
  Result<ExtendedAttributeSpaces> result =
      with_xattr(spaces, "user.added", std::span<const std::byte>{value}, 0);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTooBig);
}

// TU-95-22
TEST(XattrSpaceTest, RefusesAnEmbeddedSpaceWithMoreAttributesThanTheReaderReads) {
  // Given
  const ExtendedAttributeSpaces spaces = spaces_with(kAttributeLimit, kEverything);
  const std::vector<std::byte> value = bytes_of("1");

  // When
  Result<ExtendedAttributeSpaces> result =
      with_xattr(spaces, "user.added", std::span<const std::byte>{value}, kEverything);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTooBig);
}

// TU-95-23
TEST(XattrSpaceTest, AcceptsAnIcbSpaceWithAsManyAttributesAsTheReaderReads) {
  // Given
  const ExtendedAttributeSpaces spaces = spaces_with(kAttributeLimit - 1, 0);

  // When
  const ExtendedAttributeSpaces edited = with(spaces, "user.added", "1", 0);

  // Then
  EXPECT_EQ(mapped(edited.icb).size(), kAttributeLimit);
}

// TU-95-24
TEST(XattrSpaceTest, FindsTheValueOfANamedAttribute) {
  const ExtendedAttributeSpaces spaces = with({}, "user.a", "xyz", kEverything);
  Result<std::optional<std::vector<std::byte>>> found = find_xattr_value(spaces.embedded, "user.a");
  const std::optional<std::vector<std::byte>>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_TRUE(value->has_value());
  EXPECT_EQ(**value, bytes_of("xyz"));
}

// TU-95-25
TEST(XattrSpaceTest, FindsNoValueForAnAbsentName) {
  const ExtendedAttributeSpaces spaces = with({}, "user.a", "xyz", kEverything);
  Result<std::optional<std::vector<std::byte>>> found = find_xattr_value(spaces.embedded, "user.b");
  const std::optional<std::vector<std::byte>>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_FALSE(value->has_value());
}

// TU-95-26
TEST(XattrSpaceTest, RefusesToFindInASpaceThatCannotBeSplit) {
  const std::vector<std::byte> broken(8, std::byte{1});
  Result<std::optional<std::vector<std::byte>>> found = find_xattr_value(broken, "user.a");
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-95-27
TEST(XattrSpaceTest, RefusesAValueLongerThanItsAttribute) {
  std::vector<std::byte> attribute = encode_xattr_attribute("user.a", bytes_of("xyz"));
  attribute[48 + 2 + 4] = std::byte{0x7F};
  Result<std::optional<std::vector<std::byte>>> found = find_xattr_value(attribute, "user.a");
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

}  // namespace
}  // namespace rurifs
