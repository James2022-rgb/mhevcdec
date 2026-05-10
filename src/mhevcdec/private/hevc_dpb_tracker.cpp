// TU header --------------------------------------------
#include "mhevcdec/public/hevc_dpb_tracker.h"

// public project headers -------------------------------
#include "mbase/public/log.h"

namespace mhevcdec {

void HevcDpbTracker::Reset() {
  for (auto& slot : slots_) {
    slot.occupied = false;
    slot.poc      = 0;
  }
}

int HevcDpbTracker::FindSlotByPoc(int32_t poc) const {
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].occupied && slots_[i].poc == poc) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

uint8_t HevcDpbTracker::AllocateSetupSlot(int32_t current_poc) const {
  // 1: reuse a slot that already holds this POC. Hits when the
  // playground re-decodes a cached target through OnRender each app
  // frame, or when LoadFrame walks back to an already-decoded sample.
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].occupied && slots_[i].poc == current_poc) {
      return static_cast<uint8_t>(i);
    }
  }
  // 2: any vacant slot.
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (!slots_[i].occupied) {
      return static_cast<uint8_t>(i);
    }
  }
  // 3: tracker is full -- evict the oldest (= lowest-POC) slot.
  // Earlier versions of this code tried a "keep_alive" eviction
  // protection driven by the current picture's RPS, which both
  // overprotected (kept pictures the encoder no longer needed) and
  // underprotected (the encoder's RPS does not always list every
  // picture that will be needed by some future slice). The simple
  // lowest-POC strategy matches what other working HEVC decoders
  // (e.g. folgos) do and decodes ponytail.mp4 cleanly.
  size_t  best_idx = 0;
  int32_t best_poc = slots_[0].poc;
  for (size_t i = 1; i < slots_.size(); ++i) {
    if (slots_[i].poc < best_poc) {
      best_poc = slots_[i].poc;
      best_idx = i;
    }
  }
  return static_cast<uint8_t>(best_idx);
}

void HevcDpbTracker::MarkOccupied(uint8_t slot, int32_t poc) {
  slots_[slot].occupied = true;
  slots_[slot].poc      = poc;
}

} // namespace mhevcdec
