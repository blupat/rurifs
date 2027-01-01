#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_COMMAND_LOG_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_COMMAND_LOG_HPP

// 装置に渡したコマンドの順番と位置を覚える支援コード。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/optical_device.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs::fixture {

inline constexpr std::uint8_t kRead10Opcode = 0x28;
inline constexpr std::uint8_t kWrite12Opcode = 0xAA;

struct Command {
  std::uint8_t opcode = 0;
  Lba lba = 0;
  std::uint32_t blocks = 0;  // READ(10) が読むブロック数
};

// 渡したコマンドを順に覚える装置
class CommandLog final : public OpticalDevice {
 public:
  explicit CommandLog(OpticalDevice& inner) noexcept : inner_(inner) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    Lba lba = 0;
    for (const std::byte part : cdb.subspan(2, 4)) {
      lba = (lba << 8U) | std::to_integer<Lba>(part);
    }
    const auto opcode = std::to_integer<std::uint8_t>(cdb[0]);
    const std::uint32_t blocks = opcode != kRead10Opcode
                                     ? 0
                                     : (std::to_integer<std::uint32_t>(cdb[7]) << 8U) |
                                           std::to_integer<std::uint32_t>(cdb[8]);
    commands.push_back(Command{.opcode = opcode, .lba = lba, .blocks = blocks});
    return inner_.execute(cdb, data, timeout);
  }
  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

  // `opcode` のコマンドの LBA
  [[nodiscard]] std::vector<Lba> lbas_of(std::uint8_t opcode) const {
    std::vector<Lba> lbas;
    for (const Command& command : commands) {
      if (command.opcode == opcode) {
        lbas.push_back(command.lba);
      }
    }
    return lbas;
  }

  // Metadata Partition の先頭から後ろへの書き込みの LBA
  [[nodiscard]] std::vector<Lba> metadata_writes() const {
    std::vector<Lba> lbas = lbas_of(kWrite12Opcode);
    std::erase_if(lbas, [](Lba lba) { return lba < kMetadataLba; });
    return lbas;
  }

  std::vector<Command> commands;

 private:
  OpticalDevice& inner_;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_COMMAND_LOG_HPP
