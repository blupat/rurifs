#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_FAILING_READS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_FAILING_READS_HPP

#include <cstdint>

#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs::fixture {

// lba のブロックを読めなくする。ECC ブロックをまとめて読む READ(10) と、そのブロックだけを読む
// READ(10) を、それぞれ times 回失敗させる。
inline void fail_reads_of(ImageOpticalDevice& device, Lba lba, std::uint32_t times) {
  for (const Lba first : {lba - (lba % kLogicalBlocksPerEccBlock), lba}) {
    device.add_injection_rule(InjectionRule{.opcode = std::uint8_t{0x28},
                                            .lba = first,
                                            .skip_count = 0,
                                            .fire_count = times,
                                            .sense = SenseData{0x03, 0x0C, 0x00}});
  }
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_FAILING_READS_HPP
