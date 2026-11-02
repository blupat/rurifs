// 仮想ディスクイメージ生成器のための CRC-CCITT と Tag Checksum。
//
// **`src/udf/crc_ccitt.hpp` と意図的に重複している。共通化してはならない。**
//
// 生成器とパーサが同じ実装を共有すると、その実装が誤っていた場合に
// 「誤った値で書き、同じ誤りで読む」ため、テストが常に通ってしまう。
// 検証の基準を製品コードから独立させるために、ここでは別に実装する。
//
// 独立性を実装レベルでも保つため、`src/udf/` がテーブル参照で計算するのに対し、
// こちらはビット単位で計算する。両者が一致すれば、片方の写し間違いは検出できる。
#ifndef BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_CRC_HPP
#define BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_CRC_HPP

#include <cstddef>
#include <cstdint>
#include <span>

namespace blurayfs::image {

// Descriptor Tag の大きさ (バイト)。
inline constexpr std::size_t kTagSize = 16;

// タグ内で Tag Checksum 自身が占める位置。総和から除外する。
inline constexpr std::size_t kTagChecksumOffset = 4;

// CRC-CCITT (生成多項式 x^16 + x^12 + x^5 + 1、初期値 0、反転なし)。
//
// テーブルを使わずビット単位で計算する（`src/udf/` との独立性を保つため）。
[[nodiscard]] std::uint16_t crc_ccitt(std::span<const std::byte> data);

// Descriptor Tag の Checksum。
//
// バイト 4 (Checksum 自身) を除く 16 バイトの総和の下位 8 bit。
//
// tag: 先頭 16 バイトがタグである領域。16 バイト未満で呼んではならない
[[nodiscard]] std::uint8_t tag_checksum(std::span<const std::byte> tag);

}  // namespace blurayfs::image

#endif  // BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_CRC_HPP
