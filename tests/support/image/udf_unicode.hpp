// 仮想ディスクイメージ生成器のための OSTA Compressed Unicode (CS0) 符号化。
//
// **`src/udf/osta_unicode.hpp` と意図的に対をなす。共通化してはならない。**
//
// `src/udf/` が持つのは復号だけであり、ここにあるのは符号化である。
// 符号化と復号を独立に書くことで、「生成器が書いた値をパーサが読める」ことが
// 実装の共有ではなく規格への一致によって保証される。
#ifndef BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_UNICODE_HPP
#define BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_UNICODE_HPP

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace blurayfs::image {

// 符号位置がすべて 8 bit に収まるときの圧縮 ID。
inline constexpr std::uint8_t kCompressionId8 = 8;

// 8 bit に収まらない符号位置を含むときの圧縮 ID。以降は UTF-16BE で並ぶ。
inline constexpr std::uint8_t kCompressionId16 = 16;

// UTF-8 文字列を CS0 (圧縮 ID + 符号位置列) へ符号化する。
//
// 符号位置がすべて `0xFF` 以下なら圧縮 ID 8、そうでなければ圧縮 ID 16 を選ぶ。
// 空文字列には圧縮 ID を付けず、空のバイト列を返す（長さ 0 の CS0 は規格上
// 圧縮 ID を持たないため）。
//
// text: 妥当な UTF-8。生成器の入力は常にテストコードが与えるため検査しない
[[nodiscard]] std::vector<std::byte> encode_cs0(std::string_view text);

// UTF-8 文字列を固定長の dstring へ符号化する。
//
// 領域の先頭に CS0 を置き、残りをゼロで埋め、末尾 1 バイトに CS0 の長さを書く。
//
// text: 妥当な UTF-8
// field_size: dstring 領域の大きさ。CS0 の長さ + 1 以上でなければならない
[[nodiscard]] std::vector<std::byte> encode_dstring(std::string_view text, std::size_t field_size);

}  // namespace blurayfs::image

#endif  // BLURAYFS_TESTS_SUPPORT_IMAGE_UDF_UNICODE_HPP
