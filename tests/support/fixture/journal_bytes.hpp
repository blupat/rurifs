#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_JOURNAL_BYTES_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_JOURNAL_BYTES_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/fs/journal_format.hpp"

namespace rurifs::fixture {

// レコードの部分をつなげた、ファイルに書かれるバイト列
inline std::vector<std::byte> joined(const EncodedRecord& encoded) {
  std::vector<std::byte> bytes;
  for (const std::span<const std::byte> piece : encoded.pieces()) {
    bytes.insert(bytes.end(), piece.begin(), piece.end());
  }
  return bytes;
}

// レコードを符号化してつなげる。一時オブジェクトのレコードも渡せる
inline std::vector<std::byte> change_bytes(std::uint64_t sequence, const ChangeRecord& record) {
  return joined(encode_change(sequence, record));
}

inline std::vector<std::byte> disc_bytes(std::uint64_t sequence, const DiscRecord& record) {
  return joined(encode_disc(sequence, record));
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_JOURNAL_BYTES_HPP
