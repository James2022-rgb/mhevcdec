#pragma once

// c++ system headers -----------------------------------
#include <cstdint>
#include <memory>
#include <vector>

// public project headers -------------------------------
#include "mhevcdec/public/hevc_decoder_configuration_record.h"
#include "mhevcdec/public/hevc_dpb_tracker.h"
#include "mnexus/public/types.h"

// external headers -------------------------------------
#include "vidsynt.h"

namespace mnexus { class IDevice; }

namespace mhevcdec {

/// Per-sample state produced by `HevcDecodeSession::ParseAndUpload`.
/// Sufficient input for an immediate decode submission via
/// `DecodeOnVideoQueue`, or for a caller-recorded decode CL that needs
/// to be coupled with QFOT release / display copy.
struct ParsedFrameData final {
  uint32_t                                    bitstream_size = 0;
  std::vector<uint64_t>                       slice_offsets;
  mnexus::DecodeVideoH265PictureInfo          picture_info{};
  std::vector<mnexus::VideoReferenceSlotInfo> active_refs;
  uint8_t                                     setup_slot_index = 0;
  int32_t                                     poc              = 0;
  bool                                        is_idr           = false;
  bool                                        is_irap          = false;
  bool                                        is_rasl          = false;  ///< NAL type RASL_N (8) or RASL_R (9)
  bool                                        is_reference     = true;
  uint32_t                                    decode_sample_no = 0;  ///< filled by caller for diagnostics
  uint32_t                                    ring_slot        = 0;  ///< bitstream ring slot holding this AU
};

/// Owns all the mnexus + vidsynt state needed to decode one HEVC
/// stream's samples: the Vulkan video session + parameters, the DPB
/// texture (an array image with one layer per session DPB slot, plus
/// one extra layer reserved as a non-reference scratch destination),
/// the bitstream ring buffer, the POC computer, and the CPU-side DPB
/// tracker. No L-SMASH dependency -- callers fetch AU bytes from
/// whatever container demuxer they like (`mdemux::Mp4HevcVideoDemuxer`
/// is the MP4 case) and pass them into `ParseAndUpload`.
class HevcDecodeSession final {
public:
  /// Builds the entire decode pipeline against `device` from a parsed
  /// hvcC `record`. Returns `nullptr` on capability or allocation
  /// failure. Takes `record` by move because the session keeps
  /// `record_.vs_ctx_` (the vidsynt context owning VPS/SPS/PPS) alive
  /// for as long as the session itself.
  static std::unique_ptr<HevcDecodeSession> Create(
    mnexus::IDevice* device,
    HevcDecoderConfigurationRecord record);

  ~HevcDecodeSession();
  HevcDecodeSession(HevcDecodeSession const&) = delete;
  HevcDecodeSession& operator=(HevcDecodeSession const&) = delete;

  /// Parse + upload one access unit. Pure: no L-SMASH. Caller supplies
  /// the bytes already fetched from whatever demuxer it likes.
  /// Internally:
  ///   - converts the length-prefixed AU to Annex B
  ///   - parses the slice header (vidsynt) and computes POC
  ///   - builds RPS-driven `active_refs` from the DPB tracker
  ///   - allocates a setup DPB slot (always a real slot -- every
  ///     picture is treated as a reference; the NAL-derived
  ///     `is_reference` flag is unreliable since HEVC `_N` types are
  ///     only "non-reference for higher sub-layers" and CAN still be
  ///     referenced by same-sub-layer pictures)
  ///   - waits on the ring slot's last decode if reused, then memcpies
  ///     the Annex B bytes into the chosen ring slot
  ///   - fills the `picture_info` for mnexus (with `is_reference=1`
  ///     forced so Vulkan keeps the slot active)
  /// On IDR, calls `ResetSessionState()` first so the session DPB and
  /// POC computer match the new CVS.
  ParsedFrameData ParseAndUpload(uint8_t const* au_data, uint32_t au_size);

  /// Records and submits a decode-only CL on the dedicated video
  /// decode queue WITHOUT waiting for completion. Stamps the ring
  /// slot's last-decode submission id so a later `ParseAndUpload`
  /// that wraps onto the same slot blocks correctly.
  void DecodeOnVideoQueue(ParsedFrameData const& parsed);

  /// Reset POC computer + DPB tracker + arm the next BeginVideoCoding
  /// to issue ControlVideoCodingReset. Used by `ParseAndUpload` on IDR
  /// and by callers that want to seek to an arbitrary IRAP entry point.
  void ResetSessionState();

  // ---- Accessors (for callers that record their own decode CL) -----
  mnexus::TextureHandle dpb_texture() const { return dpb_texture_handle_; }
  mnexus::VideoSessionHandle session() const { return video_session_handle_; }
  mnexus::VideoSessionParametersHandle session_parameters() const { return video_session_parameters_handle_; }
  mnexus::BufferHandle bitstream_buffer(uint32_t ring_slot) const { return bitstream_ring_handles_[ring_slot]; }
  uint32_t bitstream_buffer_size() const { return bitstream_buffer_size_; }
  uint32_t max_dpb_slots() const { return max_dpb_slots_; }
  uint8_t  length_size_minus_one() const { return record_.lengthSizeMinusOne; }
  uint32_t frame_width() const { return frame_width_; }
  uint32_t frame_height() const { return frame_height_; }
  /// 8 (Main) or 10 (Main10). Picked from the parsed hvcC's
  /// `bitDepthLumaMinus8`. The DPB texture and any plane-copy
  /// destination textures need to match: 8-bit -> R8 / R8G8;
  /// 10-bit -> R16 / R16G16 (data is stored in the upper 10 bits
  /// with the lower 6 bits zero, per Vulkan's `R10X6` packing).
  uint8_t  bit_depth() const { return bit_depth_; }
  HevcDpbTracker& dpb_tracker() { return *dpb_tracker_; }

  /// Returns the pending-session-reset flag and clears it. Callers
  /// that record their own decode CL invoke this BEFORE recording the
  /// first DecodeVideoH265 in the CL so they can issue a
  /// `ControlVideoCodingReset` once per fresh CVS.
  bool ConsumeSessionResetPending();

  /// Bookkeeping helper for callers that record + submit their own
  /// decode CL: stamp the ring slot's last-decode submission id so the
  /// next `ParseAndUpload` that lands on this slot waits correctly.
  void RecordRingSlotDecode(uint32_t ring_slot, mnexus::IntraQueueSubmissionId id);

  /// Number of bitstream ring slots. Callers that need to know it
  /// (e.g. for diagnostic logs) read it through this accessor.
  uint32_t bitstream_ring_size() const;

private:
  HevcDecodeSession() = default;

  /// Build a `VideoReferenceSlotInfo` for an active-reference slot
  /// in our dpb texture.
  mnexus::VideoReferenceSlotInfo MakeRefSlotInfo(int slot_idx, int32_t poc) const;

  mnexus::IDevice* device_ = nullptr;

  HevcDecoderConfigurationRecord record_{};
  VidsyntHevcPocComputer*        poc_computer_ = nullptr;

  mnexus::TextureHandle                dpb_texture_handle_              = {};
  mnexus::VideoSessionHandle           video_session_handle_            = {};
  mnexus::VideoSessionParametersHandle video_session_parameters_handle_ = {};

  uint32_t frame_width_              = 0;
  uint32_t frame_height_             = 0;
  uint32_t max_dpb_slots_            = 0;
  uint8_t  bit_depth_                = 8;     // 8 (Main) or 10 (Main10)
  uint64_t bitstream_size_alignment_ = 1;

  // Bigger ring = more in-flight decodes before host has to wait for
  // the GPU to free up a slot. Catch-up bursts (B-frame intermediate
  // refs, post-seek IRAP catch-up) hammer this on a tight ring; 4
  // wrapped often enough to add a visible host stall on top of the
  // already-async decode submission. 8 slots x ~8 MB each = 64 MB
  // worst case (typical Main10 4K AUs fit in well under 1 MB so the
  // buffers are mostly empty space, but keep the per-slot ceiling
  // generous so giant intra-coded I-frames don't ever overrun).
  static constexpr uint32_t                    kBitstreamRingSize = 8;
  std::vector<mnexus::BufferHandle>            bitstream_ring_handles_;
  std::vector<mnexus::IntraQueueSubmissionId>  bitstream_ring_last_decode_id_;
  uint32_t                                     bitstream_ring_index_  = 0;
  uint32_t                                     bitstream_buffer_size_ = 0;

  std::unique_ptr<HevcDpbTracker> dpb_tracker_;

  bool need_session_reset_ = true;
};

} // namespace mhevcdec
