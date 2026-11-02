#include "blurayfs/fs/xattr_view.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/attr_policy.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fs/request_context.hpp"
#include "blurayfs/udf/xattr_mapper.hpp"
#include "support/image/icb_builder.hpp"

namespace blurayfs {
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

std::vector<std::byte> blurayfs_attribute(std::string_view name, std::span<const std::byte> value) {
  std::vector<std::byte> use;
  append_le32(use, static_cast<std::uint32_t>(name.size()));
  append_le32(use, static_cast<std::uint32_t>(value.size()));
  const std::vector<std::byte> name_bytes = to_bytes(name);
  use.insert(use.end(), name_bytes.begin(), name_bytes.end());
  use.insert(use.end(), value.begin(), value.end());
  return image::encode_implementation_use_attribute(kBlurayfsXattrIdentifier, use);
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
  return make_node(ea_space({blurayfs_attribute("user.foo", value)}), {});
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
  Harness harness(make_node(ea_space({blurayfs_attribute("trusted.x", value)}), {}));
  std::vector<char> buffer(16, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 0U);
}

// TU-49-11
TEST(XattrViewTest, ReturnsNoXattrForATrustedNameFromAnUnprivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({blurayfs_attribute("trusted.x", value)}), {}));
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view().get("trusted.x", buffer);

  const Error* const error = written.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoXattr);
}

// TU-49-12
TEST(XattrViewTest, ShowsATrustedNameToAPrivilegedRequest) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({blurayfs_attribute("trusted.x", value)}), {}));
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
  Harness harness(make_node(ea_space({blurayfs_attribute("trusted.x", value)}), {}));
  std::vector<std::byte> buffer(8, std::byte{0});

  const Result<std::size_t> written = harness.view(true).get("trusted.x", buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 3U);
}

// TU-49-14
TEST(XattrViewTest, ListsTheEmbeddedSpaceBeforeTheIcbSpace) {
  const std::vector<std::byte> value(3, kValueFill);
  Harness harness(make_node(ea_space({blurayfs_attribute("user.a", value)}),
                            ea_space({blurayfs_attribute("user.b", value)})));
  std::vector<char> buffer(32, 'X');

  const Result<std::size_t> written = harness.view().list(buffer);

  const std::size_t* const length = written.value_or_null();
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(*length, 14U);
  EXPECT_EQ(std::string(buffer.data(), *length),
            std::string("user.a", 6) + '\0' + std::string("user.b", 6) + '\0');
}

}  // namespace
}  // namespace blurayfs
