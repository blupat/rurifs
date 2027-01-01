# ユニットテストの実行ファイル。
#
# 実行ファイル名を `*_test` にし、`<build>/tests/unit` 直下へ出力するのは
# structural-coverage スキルの探索規則に合わせるためである。

include(GoogleTest)

add_executable(
  rurifs_unit_test
  block/block_cache_test.cpp
  block/read_order_test.cpp
  block/block_read_outcome_test.cpp
  block/chunk_test.cpp
  block/metadata_prefetcher_test.cpp
  block/recorded_range_map_test.cpp
  block/retrying_block_reader_test.cpp
  common/checksum_test.cpp
  common/error_test.cpp
  common/file_mode_test.cpp
  common/logger_test.cpp
  common/mount_table_test.cpp
  common/parse_failure_test.cpp
  common/posix_socket_calls_test.cpp
  common/result_test.cpp
  common/statistics_test.cpp
  common/types_test.cpp
  common/unmount_report_test.cpp
  common/version_test.cpp
  device/device_io_lock_test.cpp
  device/device_opener_test.cpp
  device/media_info_test.cpp
  device/media_probe_test.cpp
  device/optical_device_test.cpp
  device/posix_file_calls_test.cpp
  device/posix_system_calls_test.cpp
  device/ready_waiter_test.cpp
  device/scsi_optical_device_test.cpp
  device/sense_data_test.cpp
  device/medium_watch_test.cpp
  device/recovered_blocks_test.cpp
  device/cached_writes_test.cpp
  device/unit_attention_budget_test.cpp
  dump/capacity_test.cpp
  dump/descriptor_layout_test.cpp
  dump/dump_cli_test.cpp
  dump/journal_report_test.cpp
  dump/json_reporter_test.cpp
  dump/json_writer_test.cpp
  dump/reporter_test.cpp
  dump/text_reporter_test.cpp
  dump/tree_view_test.cpp
  fs/attr_policy_test.cpp
  fs/dirty_layer_test.cpp
  fs/disc_state_test.cpp
  fs/extent_edit_test.cpp
  fs/file_editor_test.cpp
  fs/journal_format_test.cpp
  fs/journal_recovery_test.cpp
  fs/journal_replayer_test.cpp
  fs/journal_store_test.cpp
  fs/journal_test.cpp
  fs/replay_selection_test.cpp
  fs/namespace_editor_test.cpp
  fs/flush_failures_test.cpp
  fs/flush_plan_test.cpp
  fs/flush_selection_test.cpp
  fs/flusher_failure_test.cpp
  fs/flusher_gap_test.cpp
  fs/flusher_lost_write_test.cpp
  fs/flusher_space_test.cpp
  fs/flusher_test.cpp
  fs/file_system_test.cpp
  fs/space_account_test.cpp
  fs/tree_writer_test.cpp
  fs/read_ahead_test.cpp
  fs/unrecorded_check_test.cpp
  fs/inode_allocator_test.cpp
  fs/metadata_tree_test.cpp
  fs/snapshot_source_test.cpp
  fs/posix_acl_test.cpp
  fs/xattr_editor_test.cpp
  fs/xattr_view_test.cpp
  fuse/errno_map_test.cpp
  fuse/fuse_adapter_test.cpp
  fuse/mount_diagnostics_test.cpp
  fuse/mount_journal_test.cpp
  fuse/mount_lifecycle_test.cpp
  fuse/mount_lifecycle_recovery_test.cpp
  fuse/mount_options_test.cpp
  fuse/unmount_endpoint_test.cpp
  format/disc_formatter_test.cpp
  format/format_cli_test.cpp
  format/format_progress_test.cpp
  support/icb_builder_test.cpp
  support/image_builder_test.cpp
  support/udf_crc_test.cpp
  support/udf_unicode_test.cpp
  udf/allocation_descriptor_reader_test.cpp
  udf/byte_reader_test.cpp
  udf/block_placer_test.cpp
  udf/block_set_test.cpp
  udf/crc_ccitt_test.cpp
  udf/journal_key_test.cpp
  udf/descriptor_test.cpp
  udf/descriptor_writer_test.cpp
  udf/disc_layout_test.cpp
  udf/format_image_test.cpp
  udf/logical_formatter_test.cpp
  udf/metadata_committer_extension_test.cpp
  udf/metadata_committer_gap_test.cpp
  udf/metadata_committer_journal_test.cpp
  udf/metadata_committer_load_test.cpp
  udf/metadata_committer_test.cpp
  udf/metadata_committer_partial_test.cpp
  udf/metadata_committer_scattered_test.cpp
  udf/metadata_committer_reclaim_test.cpp
  udf/metadata_committer_write_once_test.cpp
  udf/metadata_committer_xattr_test.cpp
  udf/metadata_reads_test.cpp
  udf/directory_tree_builder_test.cpp
  udf/extended_attribute_reader_test.cpp
  udf/icb_reader_test.cpp
  udf/format_support_test.cpp
  udf/free_space_test.cpp
  udf/track_space_test.cpp
  udf/free_space_reader_test.cpp
  udf/extended_attribute_test.cpp
  udf/xattr_mapper_test.cpp
  udf/xattr_space_test.cpp
  udf/osta_compressed_unicode_test.cpp
  udf/partition_mapper_test.cpp
  udf/reclaim_candidates_test.cpp
  udf/pathname_test.cpp
  udf/tree_build_pipeline_test.cpp
  udf/volume_probe_test.cpp
  umount/posix_umount_calls_test.cpp
  umount/umount_cli_test.cpp
  virtual_disc/drive_formatter_test.cpp
  virtual_disc/drive_write_buffer_test.cpp
  virtual_disc/image_buffer_test.cpp
  virtual_disc/image_device_opener_test.cpp
  virtual_disc/image_file_test.cpp
  virtual_disc/image_optical_device_test.cpp
  virtual_disc/media_state_file_test.cpp)

target_link_libraries(
  rurifs_unit_test PRIVATE rurifs_dump_cli rurifs_format_cli rurifs_umount_cli rurifs_fuse
                             rurifs_virtual_disc
                             rurifs_image_support
                             GTest::gtest GTest::gtest_main)
# TU-63-01 が kVersion と比べる値。src/CMakeLists.txt が rurifs_common に渡す値と同じ。
target_compile_definitions(rurifs_unit_test PRIVATE RURIFS_EXPECTED_VERSION="${PROJECT_VERSION}")

# プロファイルの出力先 (LLVM_PROFILE_FILE) はここでは設定しない。
# structural-coverage スキルの run_coverage.sh が ctest へ環境変数として渡す
# (architecture.md A-19)。
gtest_discover_tests(rurifs_unit_test DISCOVERY_TIMEOUT 60)
