#ifndef RURIFS_DUMP_JSON_REPORTER_HPP
#define RURIFS_DUMP_JSON_REPORTER_HPP

#include <cstdint>
#include <ostream>

#include "rurifs/dump/reporter.hpp"

namespace rurifs {

class JsonReporter final : public Reporter {
 public:
  static constexpr std::uint64_t kSchemaVersion = 5;

  void render(const DumpResult& result, const DumpOptions& options, std::ostream& out) override;
};

}  // namespace rurifs

#endif  // RURIFS_DUMP_JSON_REPORTER_HPP
