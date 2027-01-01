#ifndef RURIFS_UDF_LOGICAL_FORMATTER_HPP
#define RURIFS_UDF_LOGICAL_FORMATTER_HPP

#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/format_image.hpp"

namespace rurifs {

class LogicalFormatter {
 public:
  [[nodiscard]] static Result<void> format(DeviceSession& session, MediaType media,
                                           const FormatIdentity& identity);
};

}  // namespace rurifs

#endif  // RURIFS_UDF_LOGICAL_FORMATTER_HPP
