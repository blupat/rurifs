#include "blurayfs/common/result.hpp"

#include <type_traits>
#include <utility>

namespace blurayfs {
namespace {

static_assert(std::is_nothrow_move_constructible_v<Error>,
              "Error のムーブ構築は noexcept でなければならない");

template <typename R>
concept ValueOrNullOnLvalue = requires(R& result) { result.value_or_null(); };

template <typename R>
concept ValueOrNullOnRvalue = requires(R& result) { std::move(result).value_or_null(); };

template <typename R>
concept ValueOrNullOnConstRvalue = requires(const R& result) { std::move(result).value_or_null(); };

template <typename R>
concept ErrorIfFailedOnLvalue = requires(R& result) { result.error_if_failed(); };

template <typename R>
concept ErrorIfFailedOnRvalue = requires(R& result) { std::move(result).error_if_failed(); };

template <typename R>
concept ErrorIfFailedOnConstRvalue =
    requires(const R& result) { std::move(result).error_if_failed(); };

static_assert(!ValueOrNullOnRvalue<Result<int>>, "右辺値に value_or_null() は無い");
static_assert(!ValueOrNullOnConstRvalue<Result<int>>, "const 右辺値に value_or_null() は無い");
static_assert(ValueOrNullOnLvalue<Result<int>>, "左辺値には value_or_null() がある");

static_assert(!ErrorIfFailedOnRvalue<Result<int>>, "右辺値に error_if_failed() は無い");
static_assert(!ErrorIfFailedOnConstRvalue<Result<int>>, "const 右辺値に error_if_failed() は無い");
static_assert(ErrorIfFailedOnLvalue<Result<int>>, "左辺値には error_if_failed() がある");

static_assert(!ErrorIfFailedOnRvalue<Result<void>>, "右辺値に error_if_failed() は無い");
static_assert(!ErrorIfFailedOnConstRvalue<Result<void>>, "const 右辺値に error_if_failed() は無い");
static_assert(ErrorIfFailedOnLvalue<Result<void>>, "左辺値には error_if_failed() がある");

}  // namespace
}  // namespace blurayfs
