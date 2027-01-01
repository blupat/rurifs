#ifndef RURIFS_TESTS_SUPPORT_E2E_DOS_ATTRIBUTES_HPP
#define RURIFS_TESTS_SUPPORT_E2E_DOS_ATTRIBUTES_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// マウントしたファイルの user.DOSATTRIB を読む、E2E テストの支援コード。

namespace rurifs::e2e {

using FileTime = std::chrono::sys_time<std::chrono::microseconds>;

inline constexpr const char* kDosAttribName = "user.DOSATTRIB";
inline constexpr std::size_t kDosAttribBytes = 24;

// `value` の作成日時。24 バイトでなければ値なし
inline std::optional<FileTime> creation_time_of(std::span<const char> value) {
  if (value.size() != kDosAttribBytes) {
    return std::nullopt;
  }
  std::uint64_t ticks = 0;
  for (std::size_t index = 0; index < 8; ++index) {
    ticks |= std::uint64_t{static_cast<unsigned char>(value[16 + index])} << (8 * index);
  }
  const FileTime epoch = std::chrono::sys_days{std::chrono::year{1601} / 1 / 1};
  return epoch + std::chrono::microseconds{ticks / 10};
}

inline FileTime now_in_microseconds() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

}  // namespace rurifs::e2e

#endif  // RURIFS_TESTS_SUPPORT_E2E_DOS_ATTRIBUTES_HPP
