cmake_minimum_required(VERSION 3.24)
project(rurifs VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

if(NOT DEFINED CMAKE_COMPILE_WARNING_AS_ERROR)
  set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
endif()

include(CompilerOptions)
include(GNUInstallDirs)

option(BUILD_TESTING "Build the tests" ON)

find_package(FUSE3 REQUIRED)

add_subdirectory(src)

if(BUILD_TESTING)
  enable_testing()
  find_package(GTest REQUIRED)
  add_subdirectory(tests)
endif()

install(TARGETS rurifs rurifs-format rurifs-umount RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_custom_target(
  uninstall
  COMMAND ${CMAKE_COMMAND} -DRURIFS_INSTALL_MANIFEST=${CMAKE_BINARY_DIR}/install_manifest.txt -P
          ${PROJECT_SOURCE_DIR}/cmake/Uninstall.cmake)
