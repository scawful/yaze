#ifndef YAZE_TEST_UTILS_OOSS_TRANSITION_FIXTURE_H_
#define YAZE_TEST_UTILS_OOSS_TRANSITION_FIXTURE_H_
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace yaze::test {
// OOSS v1 callers and the lookup they actually execute. The cabin clamp
// moves both the solver and the table by 36 bytes.
inline void PutOossResolver(std::vector<uint8_t>& bytes, uint8_t capacity,
                            bool cabin_clamp = false) {
  const uint8_t sub = cabin_clamp ? 0x76 : 0x52;
  const uint8_t table = cabin_clamp ? 0xee : 0xca;
  auto put = [&](size_t offset, std::initializer_list<uint8_t> data) {
    std::copy(data.begin(), data.end(), bytes.begin() + 0x361e00 + offset);
  };
  put(0, {'O', 'O', 'S', 'S', 1, 0, capacity, 0, table, 0x9e, 0x6c, 0});
  put(0x0c,
      {8, 0xc2, 0x30, 0xda, 0x5a, 0x8a, 0x29, 3, 0, 0x1a, 0x20, sub, 0x9e});
  put(0x1f, {8, 0xc2, 0x30, 0xda, 0x5a, 0xa9, 4, 0, 0x20, sub, 0x9e});
  put(0x30, {8, 0xc2, 0x30, 0xda, 0x5a, 0xa9, 3, 0, 0x20, sub, 0x9e});
  put(0x41, {8, 0xc2, 0x30, 0xda, 0x5a});
  if (cabin_clamp)
    put(0x46, {0xa5, 0xa0, 0x48});
  put(cabin_clamp ? 0x49 : 0x46, {0xa9, 0, 0, 0x20, sub, 0x9e});
  put(sub, {0xa8, 0xa2,
            0,    0,
            0xbf, table,
            0x9e, 0x6c,
            0xc9, 0xff,
            0xff, 0xf0,
            0x46, 0xc5,
            0xa0, 0xd0,
            0x3a, 0xe2,
            0x20, 0x98,
            0xdf, static_cast<uint8_t>(table + 2),
            0x9e, 0x6c,
            0xc2, 0x20,
            0xd0, 0x2f,
            0xbf, static_cast<uint8_t>(table + 3),
            0x9e, 0x6c});
}
}  // namespace yaze::test
#endif  // YAZE_TEST_UTILS_OOSS_TRANSITION_FIXTURE_H_
