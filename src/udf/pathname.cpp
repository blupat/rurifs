#include "rurifs/udf/pathname.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/udf/byte_reader.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"

namespace rurifs {
namespace {

void append_component(std::string& path, std::string_view name) {
  if (!path.empty() && path.back() != '/') {
    path.push_back('/');
  }
  path.append(name);
}

constexpr std::size_t kMaxComponentBytes = 255;

void put_component(std::vector<std::byte>& out, std::uint8_t type,
                   std::span<const std::byte> identifier) {
  out.push_back(static_cast<std::byte>(type));
  out.push_back(static_cast<std::byte>(identifier.size()));
  out.push_back(std::byte{0});
  out.push_back(std::byte{0});
  out.insert(out.end(), identifier.begin(), identifier.end());
}

Error invalid_path(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

// 要素 1 つを Path Component にして out へ足す。空の要素は書かない。
Result<void> encode_component(std::string_view name, std::vector<std::byte>& out) {
  if (name.empty()) {
    return {};
  }
  if (name == ".") {
    put_component(out, 4, {});
    return {};
  }
  if (name == "..") {
    put_component(out, 3, {});
    return {};
  }
  const Result<std::vector<std::byte>> encoded = OstaCompressedUnicode::encode_cs0(name);
  const std::vector<std::byte>* identifier = encoded.value_or_null();
  if (identifier == nullptr) {
    return *encoded.error_if_failed();
  }
  if (identifier->size() > kMaxComponentBytes) {
    return invalid_path(ErrorCode::kNameTooLong, "path component too long");
  }
  put_component(out, 5, *identifier);
  return {};
}

}  // namespace

Result<PathComponentHeader> read_component_header(ByteReader& reader) {
  const Result<std::uint8_t> type = reader.u8();
  const std::uint8_t* component_type = type.value_or_null();
  if (component_type == nullptr) {
    return *type.error_if_failed();
  }
  const Result<std::uint8_t> length = reader.u8();
  const std::uint8_t* id_length = length.value_or_null();
  if (id_length == nullptr) {
    return *length.error_if_failed();
  }
  const Result<std::uint16_t> version = reader.le16();
  const std::uint16_t* file_version = version.value_or_null();
  if (file_version == nullptr) {
    return *version.error_if_failed();
  }
  return PathComponentHeader{
      .component_type = *component_type, .id_length = *id_length, .file_version = *file_version};
}

Result<std::string> decode_pathname(std::span<const std::byte> raw) {
  std::string path;
  ByteReader reader{raw};

  while (true) {
    // `read_component_header()` が失敗するのは残りが 4 バイトに満たないときだけである。
    // 残りのバイト数を別に検査せず、この読み出しの失敗を列の終わりとして扱う。
    const Result<PathComponentHeader> header = read_component_header(reader);
    const PathComponentHeader* head = header.value_or_null();
    if (head == nullptr) {
      return path;
    }
    const Result<std::span<const std::byte>> id = reader.bytes(head->id_length);
    const std::span<const std::byte>* component_id = id.value_or_null();
    if (component_id == nullptr) {
      return *id.error_if_failed();
    }
    if (head->component_type == 2) {
      path = "/";  // 階層のルート。ここまでに組み立てた分は捨てる
      continue;
    }
    if (head->component_type == 3) {
      append_component(path, "..");
      continue;
    }
    if (head->component_type == 4) {
      append_component(path, ".");
      continue;
    }
    if (head->component_type != 5) {
      // 種別 1 は解釈が規定されておらず、それ以外は未知の種別である。
      // どちらもリンク全体を復元できないものとして扱う (F-02)。
      return Error{.code = ErrorCode::kUnsupportedPathComponent,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "unsupported path component type"};
    }
    // 長さは固定部の Component Identifier Length が持つため、dstring として
    // 末尾から長さを読むことはしない。
    const Result<std::string> decoded = OstaCompressedUnicode::decode_cs0(*component_id);
    const std::string* name = decoded.value_or_null();
    if (name == nullptr) {
      return *decoded.error_if_failed();
    }
    append_component(path, *name);
  }
}

Result<std::vector<std::byte>> encode_pathname(std::string_view path) {
  if (path.empty()) {
    return invalid_path(ErrorCode::kInvalidOption, "empty symbolic link target");
  }
  std::vector<std::byte> out;
  if (path.front() == '/') {
    put_component(out, 2, {});
  }
  std::size_t begin = 0;
  while (begin <= path.size()) {
    const std::size_t end = std::min(path.find('/', begin), path.size());
    const Result<void> added = encode_component(path.substr(begin, end - begin), out);
    const Error* refused = added.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    begin = end + 1;
  }
  return out;
}

}  // namespace rurifs
