# ユニットテストの実行ファイル。
#
# 実行ファイル名を `*_test` にし、`<build>/tests/unit` 直下へ出力するのは
# structural-coverage スキルの探索規則に合わせるためである。

include(GoogleTest)

add_executable(
  blurayfs_unit_test
  block/block_cache_test.cpp
  block/read_order_test.cpp
  block/block_read_outcome_test.cpp
  block/chunk_test.cpp
  block/metadata_prefetcher_test.cpp
  block/recorded_range_map_test.cpp
  block/retrying_block_reader_test.cpp
  common/error_test.cpp
  common/file_mode_test.cpp
  common/logger_test.cpp
  common/parse_failure_test.cpp
  common/result_test.cpp
  common/statistics_test.cpp
  common/types_test.cpp
  common/version_test.cpp
  device/device_io_lock_test.cpp
  device/image_optical_device_test.cpp
  device/media_info_test.cpp
  device/media_probe_test.cpp
  device/optical_device_test.cpp
  device/posix_system_calls_test.cpp
  device/ready_waiter_test.cpp
  device/scsi_optical_device_test.cpp
  device/sense_data_test.cpp
  device/medium_watch_test.cpp
  device/unit_attention_budget_test.cpp
  dump/descriptor_layout_test.cpp
  dump/dump_cli_test.cpp
  dump/json_reporter_test.cpp
  dump/json_writer_test.cpp
  dump/reporter_test.cpp
  dump/text_reporter_test.cpp
  dump/tree_view_test.cpp
  fs/attr_policy_test.cpp
  fs/file_system_test.cpp
  fs/read_ahead_test.cpp
  fs/unrecorded_check_test.cpp
  fs/inode_allocator_test.cpp
  fs/metadata_tree_test.cpp
  fs/snapshot_source_test.cpp
  fs/xattr_view_test.cpp
  fuse/errno_map_test.cpp
  fuse/fuse_adapter_test.cpp
  fuse/mount_diagnostics_test.cpp
  fuse/mount_lifecycle_test.cpp
  fuse/mount_options_test.cpp
  support/icb_builder_test.cpp
  support/image_builder_test.cpp
  support/udf_crc_test.cpp
  support/udf_unicode_test.cpp
  udf/allocation_descriptor_reader_test.cpp
  udf/byte_reader_test.cpp
  udf/crc_ccitt_test.cpp
  udf/descriptor_test.cpp
  udf/directory_tree_builder_test.cpp
  udf/extended_attribute_reader_test.cpp
  udf/icb_reader_test.cpp
  udf/format_support_test.cpp
  udf/extended_attribute_test.cpp
  udf/xattr_mapper_test.cpp
  udf/osta_compressed_unicode_test.cpp
  udf/partition_mapper_test.cpp
  udf/pathname_test.cpp
  udf/tree_build_pipeline_test.cpp
  udf/volume_probe_test.cpp)

target_link_libraries(
  blurayfs_unit_test PRIVATE blurayfs_dump_cli blurayfs_fuse blurayfs_image_support
                             GTest::gtest GTest::gtest_main)
# TU-63-01 が kVersion と比べる値。src/CMakeLists.txt が blurayfs_common に渡す値と同じ。
target_compile_definitions(blurayfs_unit_test PRIVATE BLURAYFS_EXPECTED_VERSION="${PROJECT_VERSION}")

# プロファイルの出力先 (LLVM_PROFILE_FILE) はここでは設定しない。
# structural-coverage スキルの run_coverage.sh が ctest へ環境変数として渡す
# (architecture.md A-19)。
gtest_discover_tests(blurayfs_unit_test DISCOVERY_TIMEOUT 60)
