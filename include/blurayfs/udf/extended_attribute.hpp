#ifndef BLURAYFS_UDF_EXTENDED_ATTRIBUTE_HPP
#define BLURAYFS_UDF_EXTENDED_ATTRIBUTE_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"

namespace blurayfs {

// Attribute Type のうち、本実装が名前で扱うもの。
inline constexpr std::uint32_t kAlternatePermissionsAttributeType = 3;
inline constexpr std::uint32_t kFileTimesAttributeType = 5;
inline constexpr std::uint32_t kDeviceSpecificationAttributeType = 12;
inline constexpr std::uint32_t kImplementationUseAttributeType = 2048;
inline constexpr std::uint32_t kApplicationUseAttributeType = 65536;

// File Times Extended Attribute の File Time Existence で生成日時の有無を表すビット。
inline constexpr std::uint32_t kFileTimeExistenceCreation = 0x01;

struct DeviceNumbers {
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
};

class ExtendedAttributeParser {
 public:
  struct Limits {
    // 1 つの Extended Attributes Space から取り出す Extended Attribute の件数の上限。
    // 壊れた媒体が際限なく属性を並べていても走査が終わるようにする。
    std::uint32_t max_attributes = 1024;
  };

  explicit ExtendedAttributeParser(Logger& logger) noexcept;
  ExtendedAttributeParser(Logger& logger, Limits limits) noexcept;

  [[nodiscard]] std::vector<RawExtendedAttribute> parse(std::span<const std::byte> space,
                                                        ExtendedAttributeSpace origin,
                                                        const LogicalBlockAddress& location,
                                                        ParseFailureLog& failures,
                                                        std::string_view path) const;

 private:
  Logger& logger_;
  Limits limits_;
};

[[nodiscard]] std::optional<DeviceNumbers> device_numbers_of(const RawExtendedAttribute& attribute);

[[nodiscard]] Result<std::optional<Timestamp>> creation_time_of(
    const RawExtendedAttribute& attribute);

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_EXTENDED_ATTRIBUTE_HPP
