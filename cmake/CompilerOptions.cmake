# 全ターゲットに共通するコンパイルオプションを定義する。
#
# 構成ごとの差分は CMakePresets.json が選び、警告のフラグの中身はこのファイルが持つ。
# 警告をエラーにするかは CMAKE_COMPILE_WARNING_AS_ERROR で決め、既定はルートの CMakeLists.txt が持つ。

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 20)
  message(
    FATAL_ERROR
      "rurifs requires Clang 20 or later, but the C++ compiler is "
      "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} (${CMAKE_CXX_COMPILER}). "
      "Set it on the first configure, e.g. 'CXX=clang++-20 cmake --preset release'. "
      "To change the compiler later, remove the build directory first.")
endif()

# 共通の警告設定とインクルードパスを運ぶインターフェースライブラリ。
# 直接フラグを足すのではなくターゲット経由にすることで、
# 適用先を target_link_libraries の一覧として読めるようにする。
add_library(rurifs_compiler_options INTERFACE)

# 数値変換の警告は clang-tidy の bugprone-narrowing-conversions が担う。
# ここではコンパイラでしか検出できないものに絞る。
target_compile_options(
  rurifs_compiler_options
  INTERFACE -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wnull-dereference)

target_include_directories(rurifs_compiler_options
                           INTERFACE "${PROJECT_SOURCE_DIR}/include")
