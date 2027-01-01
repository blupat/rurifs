#ifndef RURIFS_UDF_METADATA_READS_HPP
#define RURIFS_UDF_METADATA_READS_HPP

#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"

namespace rurifs {

class MetadataReads {
 public:
  explicit MetadataReads(DeviceSession& session) noexcept;

  void prepare(std::vector<Lba> lbas);
  // 1 ブロックを渡して手放す
  [[nodiscard]] Result<std::vector<std::byte>> take(Lba lba);

 private:
  void read_batch(std::span<const Lba> lbas);

  DeviceSession& session_;
  std::unordered_map<Lba, std::vector<std::byte>> held_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_METADATA_READS_HPP
