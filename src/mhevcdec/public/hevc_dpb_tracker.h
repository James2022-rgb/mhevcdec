#pragma once

// c++ system headers -----------------------------------
#include <cstdint>
#include <vector>

namespace mhevcdec {

/// CPU-side mirror of the Vulkan video session DPB-slot occupancy. We
/// keep this independent of the actual session because mnexus does not
/// expose its session DPB state, and downstream RPS resolution + setup
/// slot allocation needs a `POC -> slot index` lookup.
///
/// Slot indices are in `[0, tracked_slot_count)`.
class HevcDpbTracker {
public:
  struct Slot final {
    bool    occupied = false;
    int32_t poc      = 0;
  };

  explicit HevcDpbTracker(uint32_t tracked_slot_count)
    : slots_(tracked_slot_count) {}

  /// Mark every slot as vacant. Called on IDR or when a session reset
  /// is about to be issued (e.g. the seek-rewind path).
  void Reset();

  /// Find the slot currently holding `poc`. Returns `-1` if none.
  int FindSlotByPoc(int32_t poc) const;

  /// Pick a slot to host the reconstructed picture being decoded.
  ///
  /// Order of preference:
  ///   1. A slot that already holds `current_poc` (re-decode of an
  ///      already-cached sample -- e.g. per-app-frame redecode of the
  ///      currently-displayed target).
  ///   2. Any vacant slot.
  ///   3. The lowest-POC occupied slot (= oldest in display order).
  ///      Earlier versions tried RPS-driven keep-alive protection but
  ///      neither the over-aggressive nor the conservative variant
  ///      worked reliably across hierarchical-B streams; the simple
  ///      lowest-POC eviction matches what other working HEVC
  ///      decoders (e.g. folgos) do.
  uint8_t AllocateSetupSlot(int32_t current_poc) const;

  /// Mark `slot` as occupied with `poc`. Caller invokes this after a
  /// successful decode submission.
  void MarkOccupied(uint8_t slot, int32_t poc);

  /// Number of tracked slots. Useful for diagnostic logging.
  uint32_t size() const { return static_cast<uint32_t>(slots_.size()); }

  /// Direct read access for diagnostic dumps.
  Slot const& at(uint32_t i) const { return slots_[i]; }

private:
  std::vector<Slot> slots_;
};

} // namespace mhevcdec
