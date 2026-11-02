#ifndef BLURAYFS_COMMON_RESULT_HPP
#define BLURAYFS_COMMON_RESULT_HPP

#include <type_traits>
#include <utility>
#include <variant>

#include "blurayfs/common/error.hpp"

namespace blurayfs {

template <typename T>
class [[nodiscard]] Result {
 public:
  using value_type = T;

  Result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}

  Result(Error error) : storage_(std::in_place_index<1>, std::move(error)) {}

  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }

  [[nodiscard]] bool has_value() const noexcept { return storage_.index() == 0; }

  [[nodiscard]] const T* value_or_null() const& noexcept { return std::get_if<0>(&storage_); }

  [[nodiscard]] T* value_or_null() & noexcept { return std::get_if<0>(&storage_); }

  [[nodiscard]] const Error* error_if_failed() const& noexcept { return std::get_if<1>(&storage_); }

  [[nodiscard]] const T* value_or_null() && = delete;
  [[nodiscard]] const T* value_or_null() const&& = delete;
  [[nodiscard]] const Error* error_if_failed() && = delete;
  [[nodiscard]] const Error* error_if_failed() const&& = delete;

 private:
  static_assert(std::is_nothrow_move_constructible_v<T>,
                "Result<T> の T はムーブ構築が noexcept でなければならない");

  std::variant<T, Error> storage_;
};

template <>
class [[nodiscard]] Result<void> {
 public:
  using value_type = void;

  Result() noexcept = default;

  Result(Error error) : storage_(std::in_place_index<1>, std::move(error)) {}

  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }

  [[nodiscard]] bool has_value() const noexcept { return storage_.index() == 0; }

  [[nodiscard]] const Error* error_if_failed() const& noexcept { return std::get_if<1>(&storage_); }

  [[nodiscard]] const Error* error_if_failed() && = delete;
  [[nodiscard]] const Error* error_if_failed() const&& = delete;

 private:
  // 成功を `std::monostate` で表す。`std::optional<Error>` にしないのは、
  // `Result<T>` と持ち方をそろえるためである。両者の `error_if_failed()` が
  // 同じ `std::get_if<1>` で書けて、片方だけ実装を誤ることがない。
  std::variant<std::monostate, Error> storage_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_RESULT_HPP
