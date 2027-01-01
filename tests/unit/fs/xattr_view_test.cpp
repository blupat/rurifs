#include "rurifs/fs/xattr_view.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/request_context.hpp"
#include "rurifs/udf/xattr_mapper.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kHeaderLocation = 40;

constexpr std::byte kValueFill{0x5A};

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

void append_le32(std::vector<std::byte>& out, std::uint32_t value) {
  for (std::size_t shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
  }
}

std::vector<std::byte> rurifs_attribute(std::string_view name, std::span<const std::byte> value) {
  std::vector<std::byte> use;
  append_le32(use, static_cast<std::uint32_t>(name.size()));
  append_le32(use, static_cast<std::uint32_t>(value.size()));
  const std::vector<std::byte> name_bytes = to_bytes(name);
  use.insert(use.end(), name_bytes.begin(), name_bytes.end());
  use.insert(use.end(), value.begin(), value.end());
  return image::encode_implementation_use_attribute(kRurifsXattrIdentifier, use);
}

std::vector<std::byte> ea_space(const std::vector<std::vector<std::byte>>& attributes) {
  std::vector<std::byte> space = image::build_extended_attribute_header(kHeaderLocation, 24, 0);
  for (const std::vector<std::byte>& attribute : attributes) {
    space.insert(space.end(), attribute.begin(), attribute.end());
  }
  return space;
}

std::shared_ptr<const Node> make_node(std::vector<std::byte> embedded, std::vector<std::byte> icb) {
  auto spaces = std::make_shared<ExtendedAttributeSpaces>();
  spaces->embedded = std::move(embedded);
  spaces->icb = std::move(icb);
  return std::make_shared<Node>(InodeAttr{}, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                std::move(spaces));
}

std::shared_ptr<const Node> make_node_without_spaces() {
  return std::make_shared<Node>(InodeAttr{}, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                nullptr);
}

std::shared_ptr<const Node> node_with_user_foo() {
  const std::vector<std::byte> value(3, kValueFill);
  return make_node(ea_space({rurifs_attribute("user.foo", value)}), {});
}

struct Harness {
  Logger logger;
  Statistics stats;
  AttrPolicy policy;
  std::shared_ptr<const Node> node;

  explicit Harness(std::shared_ptr<const Node> target) : node(std::move(target)) {}

  [[nodiscard]] XattrView view(bool has_cap_sys_admin = false) {
    return XattrView(*node, RequestContext{.uid = 0,
                                           .gid = 0,
                                           .has_cap_sys_admin = has_cap_sys_admin,
                                           .attr_policy = policy,
                                           .stats = stats,
                                           .log = logger});
  }
};

// TU-49-01
TEST(XattrViewTest, ListsANameWithItsTerminator) {
  Harness harness(node_with_user_foo());
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 9U);
  EXPECT_EQ(std::string(buffer.data(), *length), std::string("user.foo", 8) + '\0');
}

// TU-49-02
TEST(XattrViewTest, ReturnsTheRequiredSizeForAnEmptyListBuffer) {
  Harness harness(node_with_user_foo());

  const Result<std::size_t> written = harness.view().list({});

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 9U);
}

// TU-49-03
TEST(XattrViewTest, RejectsAListBufferThatIsTooSmall) {
  Harness harness(node_with_user_foo());
  std::vector<char> buffer(8, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const Error* const error = written.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBufferTooSmall);
}

// TU-49-04
TEST(XattrViewTest, ListsNothingForANodeWithoutAttributes) {
  Harness harness(make_node(ea_space({}), {}));
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 0U);
}

// TU-49-05
TEST(XattrViewTest, ListsNothingForANodeWithoutExtendedAttributeSpaces) {
  Harness harness(make_node_without_spaces());
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 0U);
}

// TU-49-06
TEST(XattrViewTest, GetsTheValueOfAStoredAttribute) {
  Harness harness(node_with_user_foo());
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view().get("user.foo", buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 3U);
  EXPECT_EQ(std::vector<std::byte>(buffer.begin(), buffer.begin() + 3),
            std::vector<std::byte>(3, kValueFill));
}

// TU-49-07
TEST(XattrViewTest, ReturnsTheRequiredSizeForAnEmptyValueBuffer) {
  Harness harness(node_with_user_foo());

  const Result<std::size_t> written = harness.view().get("user.foo", {});

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 3U);
}

// TU-49-08
TEST(XattrViewTest, RejectsAValueBufferThatIsTooSmall) {
  Harness harness(node_with_user_foo());
  std::vector<std::byte> buffer(2, std::byte{0});

  const Result<std::size_t> written = harness.view().get("user.foo", buffer);

  const Error* const error = written.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBufferTooSmall);
}

// TU-49-09
TEST(XattrViewTest, ReturnsNoXattrForAnUnknownName) {
  Harness harness(node_with_user_foo());
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view().get("user.bar", buffer);

  const Error* const error = written.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoXattr);
}

// TU-49-10
TEST(XattrViewTest, HidesATrustedNameFromAnUnprivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({rurifs_attribute("trusted.x", value)}), {}));
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 0U);
}

// TU-49-11
TEST(XattrViewTest, ReturnsNoXattrForATrustedNameFromAnUnprivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({rurifs_attribute("trusted.x", value)}), {}));
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view().get("trusted.x", buffer);

  const Error* const error = written.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoXattr);
}

// TU-49-12
TEST(XattrViewTest, ShowsATrustedNameToAPrivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({rurifs_attribute("trusted.x", value)}), {}));
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view(true).list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 10U);
  EXPECT_EQ(std::string(buffer.data(), *length), std::string("trusted.x", 9) + '\0');
}

// TU-49-13
TEST(XattrViewTest, GetsATrustedValueForAPrivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({rurifs_attribute("trusted.x", value)}), {}));
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view(true).get("trusted.x", buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 3U);
}

// TU-49-14
TEST(XattrViewTest, ListsTheEmbeddedSpaceBeforeTheIcbSpace) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({rurifs_attribute("user.a", value)}),
                            ea_space({rurifs_attribute("user.b", value)})));
  std::vector<char> buffer(32, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 14U);
  EXPECT_EQ(std::string(buffer.data(), *length),
            std::string("user.a", 6) + '\0' + std::string("user.b", 6) + '\0');
}

// TU-49-15
TEST(XattrViewTest, CollectsTrustedAttributesForEditors) {
  const std::vector<std::byte> value(3, kValueFill);
  const ExtendedAttributeSpaces spaces{.embedded = ea_space({rurifs_attribute("trusted.a", value)}),
                                       .icb = {}};
  Logger logger;

  const std::vector<XattrEntry> entries = collect_xattrs(&spaces, logger);

  ASSERT_EQ(entries.size(), 1U);
  EXPECT_EQ(entries[0].name, "trusted.a");
}

constexpr std::string_view kDosAttrib = "user.DOSATTRIB";
constexpr std::size_t kDosAttribBytes = 24;

InodeAttr attr_of(FileKind kind) {
  InodeAttr attr;
  attr.kind = kind;
  return attr;
}

FileTime at(std::chrono::year_month_day day, std::chrono::microseconds time_of_day) {
  return std::chrono::sys_days{day} + time_of_day;
}

std::shared_ptr<const Node> node_with(const InodeAttr& attr,
                                      std::shared_ptr<const ExtendedAttributeSpaces> spaces) {
  return std::make_shared<Node>(attr, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                std::move(spaces));
}

// 記録した属性の無いノードの user.DOSATTRIB。読めなければ空
std::vector<std::byte> dosattrib_of(const InodeAttr& attr) {
  Harness harness(node_with(attr, nullptr));
  std::vector<std::byte> buffer(64, kValueFill);
  const Result<std::size_t> written = harness.view().get(kDosAttrib, buffer);
  const std::size_t* const length = written.value_or_null();
  buffer.resize(length == nullptr ? 0 : *length);
  return buffer;
}

std::vector<std::byte> bytes_of(std::initializer_list<unsigned> values) {
  std::vector<std::byte> bytes;
  for (const unsigned value : values) {
    bytes.push_back(static_cast<std::byte>(value));
  }
  return bytes;
}

std::vector<std::byte> field(const std::vector<std::byte>& value, std::size_t offset,
                             std::size_t width) {
  if (value.size() != kDosAttribBytes) {
    return {};
  }
  const std::span<const std::byte> part = std::span{value}.subspan(offset, width);
  return {part.begin(), part.end()};
}

std::vector<std::byte> valid_fields(const std::vector<std::byte>& value) {
  return field(value, 8, 4);
}

std::vector<std::byte> dos_attributes(const std::vector<std::byte>& value) {
  return field(value, 12, 4);
}

std::vector<std::byte> creation_time(const std::vector<std::byte>& value) {
  return field(value, 16, 8);
}

void expect_no_creation_time(const std::vector<std::byte>& value) {
  EXPECT_EQ(valid_fields(value), bytes_of({0x01, 0, 0, 0}));
  EXPECT_EQ(creation_time(value), std::vector<std::byte>(8));
}

// TU-49-16
TEST(XattrViewTest, SynthesizesTheDosAttributesOfAHiddenFile) {
  // Given
  using namespace std::chrono_literals;
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.is_hidden = true;
  attr.times.create =
      at(std::chrono::year{2026} / 12 / 29, 1h + 2min + 3s + std::chrono::microseconds{456'789});

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(value, bytes_of({0,    0,    5,    0,    5,    0,    0,    0,  //
                             0x11, 0,    0,    0,    0x02, 0,    0,    0,  //
                             0xD2, 0xEA, 0x64, 0x37, 0x30, 0x97, 0xDD, 0x01}));
}

// TU-49-17
TEST(XattrViewTest, SynthesizesNoDosAttributeForAVisibleFile) {
  // Given
  const InodeAttr attr = attr_of(FileKind::kRegular);

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(dos_attributes(value), bytes_of({0, 0, 0, 0}));
}

// TU-49-18
TEST(XattrViewTest, SynthesizesTheDirectoryAttribute) {
  // Given
  const InodeAttr attr = attr_of(FileKind::kDirectory);

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(dos_attributes(value), bytes_of({0x10, 0, 0, 0}));
}

// TU-49-19
TEST(XattrViewTest, SynthesizesTheAttributesOfAHiddenDirectory) {
  // Given
  InodeAttr attr = attr_of(FileKind::kDirectory);
  attr.is_hidden = true;

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(dos_attributes(value), bytes_of({0x12, 0, 0, 0}));
}

// TU-49-20
TEST(XattrViewTest, DoesNotMarkAFileWithoutWritePermissionReadOnly) {
  // Given
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.mode = 0444;

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(dos_attributes(value), bytes_of({0, 0, 0, 0}));
}

// TU-49-21
TEST(XattrViewTest, LeavesOutAMissingCreationTime) {
  // Given
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.times.create = std::nullopt;

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  expect_no_creation_time(value);
}

// TU-49-22
TEST(XattrViewTest, LeavesOutACreationTimeMarkedOutOfRange) {
  // Given
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.times.create = at(std::chrono::year{2026} / 12 / 29, {});
  attr.times.create_invalid = true;

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  expect_no_creation_time(value);
}

// TU-49-23
TEST(XattrViewTest, LeavesOutACreationTimeBefore1601) {
  // Given
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.times.create = at(std::chrono::year{1601} / 1 / 1, std::chrono::microseconds{-1});

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  expect_no_creation_time(value);
}

// TU-49-24
TEST(XattrViewTest, CountsTheCreationTimeFrom1601) {
  // Given
  InodeAttr attr = attr_of(FileKind::kRegular);
  attr.times.create = at(std::chrono::year{1601} / 1 / 1, std::chrono::microseconds{1});

  // When
  const std::vector<std::byte> value = dosattrib_of(attr);

  // Then
  EXPECT_EQ(valid_fields(value), bytes_of({0x11, 0, 0, 0}));
  EXPECT_EQ(creation_time(value), bytes_of({10, 0, 0, 0, 0, 0, 0, 0}));
}

// TU-49-25
TEST(XattrViewTest, PrefersTheRecordedDosAttributes) {
  // Given
  const std::vector<std::byte> recorded(3, kValueFill);
  auto spaces = std::make_shared<ExtendedAttributeSpaces>();
  spaces->embedded = ea_space({rurifs_attribute(kDosAttrib, recorded)});
  Harness harness(node_with(attr_of(FileKind::kRegular), std::move(spaces)));
  std::vector<std::byte> buffer(64);

  // When
  const Result<std::size_t> written = harness.view().get(kDosAttrib, buffer);

  // Then
  ASSERT_NE(written.value_or_null(), nullptr);
  buffer.resize(*written.value_or_null());
  EXPECT_EQ(buffer, recorded);
}

// TU-49-26
TEST(XattrViewTest, ReturnsTheSizeOfTheSynthesizedDosAttributes) {
  // Given
  Harness harness(node_with(attr_of(FileKind::kRegular), nullptr));

  // When
  const Result<std::size_t> written = harness.view().get(kDosAttrib, {});

  // Then
  ASSERT_NE(written.value_or_null(), nullptr);
  EXPECT_EQ(*written.value_or_null(), kDosAttribBytes);
}

// TU-49-27
TEST(XattrViewTest, RejectsABufferTooSmallForTheSynthesizedDosAttributes) {
  // Given
  Harness harness(node_with(attr_of(FileKind::kRegular), nullptr));
  std::vector<std::byte> buffer(kDosAttribBytes - 1);

  // When
  const Result<std::size_t> written = harness.view().get(kDosAttrib, buffer);

  // Then
  ASSERT_NE(written.error_if_failed(), nullptr);
  EXPECT_EQ(written.error_if_failed()->code, ErrorCode::kBufferTooSmall);
}

// TU-49-28
TEST(XattrViewTest, SynthesizesNothingForOtherKinds) {
  for (const FileKind kind : {FileKind::kSymlink, FileKind::kBlockDevice, FileKind::kCharDevice,
                              FileKind::kFifo, FileKind::kSocket}) {
    // Given
    Harness harness(node_with(attr_of(kind), nullptr));
    std::vector<std::byte> buffer(64);

    // When
    const Result<std::size_t> written = harness.view().get(kDosAttrib, buffer);

    // Then
    ASSERT_NE(written.error_if_failed(), nullptr);
    EXPECT_EQ(written.error_if_failed()->code, ErrorCode::kNoXattr);
  }
}

// TU-49-29
TEST(XattrViewTest, DoesNotListTheSynthesizedDosAttributes) {
  // Given
  Harness harness(node_with(attr_of(FileKind::kRegular), nullptr));
  std::vector<char> buffer(64);

  // When
  const Result<std::size_t> written = harness.view().list(buffer);

  // Then
  ASSERT_NE(written.value_or_null(), nullptr);
  EXPECT_EQ(*written.value_or_null(), 0U);
}

// TU-49-30
TEST(XattrViewTest, SynthesizesNoOtherName) {
  // Given
  Harness harness(node_with(attr_of(FileKind::kRegular), nullptr));
  std::vector<std::byte> buffer(64);

  // When
  const Result<std::size_t> written = harness.view().get("user.foo", buffer);

  // Then
  ASSERT_NE(written.error_if_failed(), nullptr);
  EXPECT_EQ(written.error_if_failed()->code, ErrorCode::kNoXattr);
}

}  // namespace
}  // namespace rurifs
