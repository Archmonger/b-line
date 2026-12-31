// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace xenithium::arch::muse {

// Direct-peer defaults are unchanged. Host staging needs an explicit lane count.
inline int prefill_lane_count(int cards, bool staged, bool eligible, const char *setting) {
  if (!eligible || (cards != 2 && cards != 4) || (staged && cards != 2)) return 0;
  if (!setting || !*setting) return staged ? 0 : cards;
  return std::clamp(std::atoi(setting), 0, 8);
}

// Both ranks have already submitted their copies. Wait on the host for the
// sender, then order the local copy before the consumer on its in-order queue.
template <class Queue, class Event>
inline void stage_prefill_lane(Queue &q, Event &incoming, const std::uint8_t *host,
                               std::uint8_t *local, std::size_t bytes) {
  incoming.wait_and_throw();
  q.memcpy(local, host, bytes);
}

}  // namespace xenithium::arch::muse
