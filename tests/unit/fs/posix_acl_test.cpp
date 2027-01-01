#include "rurifs/fs/posix_acl.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kUserId = 1000;

std::vector<AclEntry> named_acl() {
  return {AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
          AclEntry{.tag = kAclUser, .permissions = 6, .id = kUserId},
          AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
          AclEntry{.tag = kAclMask, .permissions = 6, .id = 0},
          AclEntry{.tag = kAclOther, .permissions = 4, .id = 0}};
}

std::vector<AclEntry> base_acl() {
  return {AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
          AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
          AclEntry{.tag = kAclOther, .permissions = 4, .id = 0}};
}

std::optional<ErrorCode> code_of(const std::vector<std::byte>& value) {
  const Result<std::vector<AclEntry>> parsed = parse_acl(value);
  const Error* error = parsed.error_if_failed();
  return error == nullptr ? std::nullopt : std::make_optional(error->code);
}

bool parses(const std::vector<std::byte>& value) {
  const Result<std::vector<AclEntry>> parsed = parse_acl(value);
  return parsed.error_if_failed() == nullptr;
}

std::uint16_t permissions_of(const std::vector<AclEntry>& entries, std::uint16_t tag) {
  for (const AclEntry& entry : entries) {
    if (entry.tag == tag) {
      return entry.permissions;
    }
  }
  return 0xFFFF;
}

std::vector<AclEntry> without(std::vector<AclEntry> entries, std::uint16_t tag) {
  std::erase_if(entries, [tag](const AclEntry& entry) { return entry.tag == tag; });
  return entries;
}

// TU-96-01
TEST(PosixAclTest, ParsesTheEntries) {
  // Given
  const std::vector<std::byte> value = encode_acl(named_acl());

  // When
  const Result<std::vector<AclEntry>> parsed = parse_acl(value);

  // Then
  const std::vector<AclEntry>* entries = parsed.value_or_null();
  ASSERT_NE(entries, nullptr);
  EXPECT_EQ(*entries, named_acl());
}

// TU-96-02
TEST(PosixAclTest, RefusesAnotherVersion) {
  // Given
  std::vector<std::byte> value = encode_acl(base_acl());
  value[0] = std::byte{1};

  // When / Then
  EXPECT_FALSE(parses(value));
  EXPECT_EQ(code_of(value), ErrorCode::kInvalidOption);
}

// TU-96-03
TEST(PosixAclTest, RefusesALengthThatIsNotWholeEntries) {
  // Given
  std::vector<std::byte> value = encode_acl(base_acl());
  value.pop_back();

  // When / Then
  EXPECT_FALSE(parses(value));
}

// TU-96-03
TEST(PosixAclTest, RefusesAValueShorterThanTheHeader) {
  // Given
  const std::vector<std::byte> value{std::byte{2}, std::byte{0}};

  // When / Then
  EXPECT_FALSE(parses(value));
}

// TU-96-04
TEST(PosixAclTest, RefusesAnAclWithoutOther) {
  EXPECT_FALSE(parses(encode_acl(without(base_acl(), kAclOther))));
}

// TU-96-04
TEST(PosixAclTest, RefusesAnAclWithoutOwner) {
  EXPECT_FALSE(parses(encode_acl(without(base_acl(), kAclUserObj))));
}

// TU-96-04
TEST(PosixAclTest, RefusesAnAclWithoutOwningGroup) {
  EXPECT_FALSE(parses(encode_acl(without(base_acl(), kAclGroupObj))));
}

// TU-96-05
TEST(PosixAclTest, EncodesWhatItParses) {
  // When
  const Result<std::vector<AclEntry>> parsed = parse_acl(encode_acl(base_acl()));

  // Then
  const std::vector<AclEntry>* entries = parsed.value_or_null();
  ASSERT_NE(entries, nullptr);
  EXPECT_EQ(encode_acl(*entries), encode_acl(base_acl()));
}

// TU-96-06
TEST(PosixAclTest, ABaseAclIsEquivalentToTheMode) { EXPECT_TRUE(is_mode_equivalent(base_acl())); }

// TU-96-07
TEST(PosixAclTest, ANamedEntryIsNotEquivalentToTheMode) {
  EXPECT_FALSE(is_mode_equivalent(named_acl()));
}

// TU-96-08
TEST(PosixAclTest, TakesTheGroupBitsFromTheMask) {
  EXPECT_EQ(permission_bits_of(named_acl()), 0764U);
}

// TU-96-09
TEST(PosixAclTest, TakesTheGroupBitsFromTheOwningGroupWithoutAMask) {
  EXPECT_EQ(permission_bits_of(base_acl()), 0754U);
}

// TU-96-10
TEST(PosixAclTest, ChmodChangesTheMaskAndKeepsTheOwningGroup) {
  // When
  const std::vector<AclEntry> changed = with_permission_bits(named_acl(), 0640);

  // Then
  EXPECT_EQ(permissions_of(changed, kAclUserObj), 6U);
  EXPECT_EQ(permissions_of(changed, kAclMask), 4U);
  EXPECT_EQ(permissions_of(changed, kAclOther), 0U);
  EXPECT_EQ(permissions_of(changed, kAclGroupObj), 5U);
}

// TU-96-11
TEST(PosixAclTest, ChmodChangesTheOwningGroupWithoutAMask) {
  // When
  const std::vector<AclEntry> changed = with_permission_bits(base_acl(), 0640);

  // Then
  EXPECT_EQ(permissions_of(changed, kAclGroupObj), 4U);
}

// TU-96-12
TEST(PosixAclTest, InheritsWithTheMaskLimitedByTheMode) {
  // Given
  std::uint32_t mode = 0100670;

  // When
  const std::vector<AclEntry> inherited = inherited_acl(named_acl(), mode);

  // Then
  EXPECT_EQ(permissions_of(inherited, kAclUserObj), 6U);
  EXPECT_EQ(permissions_of(inherited, kAclMask), 6U);
  EXPECT_EQ(permissions_of(inherited, kAclOther), 0U);
  EXPECT_EQ(permissions_of(inherited, kAclUser), 6U);
  EXPECT_EQ(mode, 0100660U);
}

// TU-96-13
TEST(PosixAclTest, InheritsWithTheOwningGroupLimitedByTheMode) {
  // Given
  std::uint32_t mode = 0777;

  // When
  const std::vector<AclEntry> inherited = inherited_acl(base_acl(), mode);

  // Then
  EXPECT_EQ(permissions_of(inherited, kAclGroupObj), 5U);
  EXPECT_EQ(mode, 0754U);
}

}  // namespace
}  // namespace rurifs
