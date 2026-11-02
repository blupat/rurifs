#ifndef BLURAYFS_DUMP_JSON_REPORTER_HPP
#define BLURAYFS_DUMP_JSON_REPORTER_HPP

#include <cstdint>
#include <ostream>

#include "blurayfs/dump/reporter.hpp"

namespace blurayfs {

class JsonReporter final : public Reporter {
 public:
  static constexpr std::uint64_t kSchemaVersion = 4;

  void render(const DumpResult& result, const DumpOptions& options, std::ostream& out) override;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DUMP_JSON_REPORTER_HPP
