// TU header --------------------------------------------
#include "mhevcdec/public/hevc_decode_session.h"

// c++ system headers -----------------------------------
#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

// public project headers -------------------------------
#include "mbase/public/assert.h"
#include "mbase/public/log.h"
#include "mnexus/public/mnexus.h"

// project headers --------------------------------------
#include "mhevcdec/public/hevc_au_parser.h"

namespace mhevcdec {

std::unique_ptr<HevcDecodeSession> HevcDecodeSession::Create(
    mnexus::IDevice* device,
    HevcDecoderConfigurationRecord record) {
  MBASE_ASSERT(device != nullptr);
  // Pick Main vs Main10 from the parsed bit depths. mnexus only knows
  // the 4:2:0 Main / Main10 combos today; 8-bit chroma + 10-bit luma
  // (or vice versa) is not a real HEVC mode for these profiles, so
  // require both to match.
  MBASE_ASSERT_MSG(record.bitDepthLumaMinus8 == record.bitDepthChromaMinus8,
    "HevcDecodeSession: luma and chroma bit depths must match (Main / Main10 only).");
  MBASE_ASSERT_MSG(record.bitDepthLumaMinus8 == 0 || record.bitDepthLumaMinus8 == 2,
    "HevcDecodeSession: only 8-bit (Main) or 10-bit (Main10) supported.");
  bool const is_10bit = (record.bitDepthLumaMinus8 == 2);
  mnexus::VideoH265Profile const profile  = is_10bit
    ? mnexus::VideoH265Profile::kMain10 : mnexus::VideoH265Profile::kMain;
  mnexus::VideoBitDepth   const bit_depth = is_10bit
    ? mnexus::VideoBitDepth::k10 : mnexus::VideoBitDepth::k8;

  mnexus::VideoDecodeH265Capabilities caps;
  bool const supported = device->QueryVideoDecodeH265Capabilities(profile, bit_depth, caps);
  if (!supported) {
    MBASE_LOG_ERROR("HevcDecodeSession::Create: H.265 {} not supported by device.",
                    is_10bit ? "Main10 10-bit" : "Main 8-bit");
    return nullptr;
  }

  uint8_t const idc = mnexus::VideoH265LevelToSpecIdc(caps.max_level);
  MBASE_LOG_INFO("H.265 decode supported: profile={}, bit_depth={}, max_level_idc={}, max_coded_width={}, max_coded_height={}",
                 is_10bit ? "Main10" : "Main", is_10bit ? 10 : 8,
                 idc, caps.common.max_coded_extent.width, caps.common.max_coded_extent.height);
  MBASE_LOG_INFO("  picture_format={} max_dpb_slots={} max_active_refs={} dpb_and_output_coincide={} dpb_and_output_distinct={}",
                 mnexus::ToString(static_cast<MnFormat>(caps.picture_format)),
                 caps.common.max_dpb_slots, caps.common.max_active_reference_pictures,
                 (caps.decode_common.dpb_and_output_coincide ? "yes" : "no"),
                 (caps.decode_common.dpb_and_output_distinct ? "yes" : "no"));

  MBASE_ASSERT(record.sps != nullptr);
  MBASE_ASSERT(record.sps->pic_width_in_luma_samples  <= caps.common.max_coded_extent.width);
  MBASE_ASSERT(record.sps->pic_height_in_luma_samples <= caps.common.max_coded_extent.height);
  MBASE_ASSERT(caps.common.max_dpb_slots >= 1);

  auto session = std::unique_ptr<HevcDecodeSession>(new HevcDecodeSession{});
  session->device_                    = device;
  session->frame_width_               = record.sps->pic_width_in_luma_samples;
  session->frame_height_              = record.sps->pic_height_in_luma_samples;
  session->max_dpb_slots_             = caps.common.max_dpb_slots;
  session->bit_depth_                 = static_cast<uint8_t>(8 + record.bitDepthLumaMinus8);
  session->bitstream_size_alignment_  = std::max<uint64_t>(1, caps.common.min_bitstream_buffer_size_alignment);

  // The DPB texture has one array layer per session DPB slot. Every
  // decoded picture lands in some slot (we treat all pictures as
  // references; HEVC `_N` types are only "non-reference for higher
  // sub-layers" and CAN still be referenced within their own
  // sub-layer, so dropping them is unsafe).
  // No kSampled usage: the DPB is never sampled directly. Consumers
  // CopyTextureToTexture its planes into separate display textures
  // (which DO carry kSampled). With kSampled here, Vulkan validation
  // layers treat the DPB as a candidate for sampled-image bindings
  // and trigger spurious VUID-vkCmdDraw-None-09600 errors when other
  // graphics CLs are submitted while a DPB layer is in
  // VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR.
  session->dpb_texture_handle_ = device->CreateTexture(
    mnexus::TextureDesc {
      .usage = mnexus::TextureUsageFlagBits::kVideoDecodeDst | mnexus::TextureUsageFlagBits::kVideoDecodeDpb | mnexus::TextureUsageFlagBits::kTransferSrc,
      .format = caps.picture_format,
      .dimension = mnexus::TextureDimension::k2DArray,
      .width  = session->frame_width_,
      .height = session->frame_height_,
      .depth = 1,
      .mip_level_count = 1,
      .array_layer_count = caps.common.max_dpb_slots,
    }
  );
  MBASE_ASSERT(session->dpb_texture_handle_.IsValid());

  mnexus::VideoSessionDecodeH265Desc session_desc {
    .profile = profile,
    .bit_depth = bit_depth,
    .picture_format = caps.picture_format,
    .reference_picture_format = caps.picture_format,
    .max_coded_extent = { session->frame_width_, session->frame_height_ },
    .max_dpb_slots = caps.common.max_dpb_slots,
    .max_active_reference_pictures = caps.common.max_active_reference_pictures,
  };
  session->video_session_handle_ = device->CreateVideoSessionDecodeH265(session_desc);
  MBASE_ASSERT(session->video_session_handle_.IsValid());

  mnexus::VideoSessionParametersDecodeH265Desc session_parameters_desc {
    .session = session->video_session_handle_,
    .vps_data = record.vps_data.data(),
    .vps_size = static_cast<uint32_t>(record.vps_data.size()),
    .sps_data = record.sps_data.data(),
    .sps_size = static_cast<uint32_t>(record.sps_data.size()),
    .pps_data = record.pps_data.data(),
    .pps_size = static_cast<uint32_t>(record.pps_data.size()),
  };
  session->video_session_parameters_handle_ = device->CreateVideoSessionParametersDecodeH265(session_parameters_desc);
  MBASE_ASSERT(session->video_session_parameters_handle_.IsValid());

  // Bitstream ring. Each slot holds one AU; the host memcpy in
  // ParseAndUpload races against in-flight decode reads of the same
  // slot, so we wait on the slot's last-decode submission before
  // overwriting.
  uint32_t const target_buffer_bytes = 8u * 1024u * 1024u;
  session->bitstream_buffer_size_ = static_cast<uint32_t>(
    ((target_buffer_bytes + session->bitstream_size_alignment_ - 1) / session->bitstream_size_alignment_)
      * session->bitstream_size_alignment_
  );
  session->bitstream_ring_handles_.resize(kBitstreamRingSize);
  session->bitstream_ring_last_decode_id_.assign(kBitstreamRingSize, mnexus::IntraQueueSubmissionId{ 0 });
  for (uint32_t i = 0; i < kBitstreamRingSize; ++i) {
    session->bitstream_ring_handles_[i] = device->CreateBuffer(mnexus::BufferDesc {
      .usage = mnexus::BufferUsageFlagBits::kVideoDecodeSrc | mnexus::BufferUsageFlagBits::kMappable,
      .size_in_bytes = session->bitstream_buffer_size_,
    });
    MBASE_ASSERT(session->bitstream_ring_handles_[i].IsValid());
  }

  // Tracker mirrors every session DPB slot; no scratch reservation.
  session->dpb_tracker_ = std::make_unique<HevcDpbTracker>(session->max_dpb_slots_);

  // Move the record in last so its vidsynt context (record_.vs_ctx_)
  // outlives every code path above that read raw fields.
  session->record_ = std::move(record);

  // Test-bed-side POC computer (independent of any mnexus-side one).
  session->poc_computer_ = vidsynt_hevc_poc_computer_new(session->record_.vs_ctx_);
  MBASE_ASSERT(session->poc_computer_ != nullptr);

  MBASE_LOG_INFO("HevcDecodeSession created: {}x{}, max_dpb_slots={}",
                 session->frame_width_, session->frame_height_, session->max_dpb_slots_);
  return session;
}

HevcDecodeSession::~HevcDecodeSession() {
  if (device_ == nullptr) return;

  for (auto handle : bitstream_ring_handles_) {
    device_->DestroyBuffer(handle);
  }
  bitstream_ring_handles_.clear();

  if (video_session_parameters_handle_.IsValid()) {
    device_->DestroyVideoSessionParameters(video_session_parameters_handle_);
  }
  if (video_session_handle_.IsValid()) {
    device_->DestroyVideoSession(video_session_handle_);
  }
  if (dpb_texture_handle_.IsValid()) {
    device_->DestroyTexture(dpb_texture_handle_);
  }
  // poc_computer_ is owned by record_.vs_ctx_'s arena; destroyed
  // when record_ destructs.
}

void HevcDecodeSession::ResetSessionState() {
  vidsynt_hevc_poc_reset(poc_computer_);
  dpb_tracker_->Reset();
  need_session_reset_ = true;
}

bool HevcDecodeSession::ConsumeSessionResetPending() {
  bool const pending = need_session_reset_;
  need_session_reset_ = false;
  return pending;
}

void HevcDecodeSession::RecordRingSlotDecode(uint32_t ring_slot, mnexus::IntraQueueSubmissionId id) {
  bitstream_ring_last_decode_id_[ring_slot] = id;
}

uint32_t HevcDecodeSession::bitstream_ring_size() const {
  return kBitstreamRingSize;
}

mnexus::VideoReferenceSlotInfo HevcDecodeSession::MakeRefSlotInfo(int slot_idx, int32_t poc) const {
  mnexus::VideoReferenceSlotInfo info{};
  info.slot_index        = slot_idx;
  info.picture           = dpb_texture_handle_;
  info.array_layer       = static_cast<uint32_t>(slot_idx);
  info.pic_order_cnt_val = poc;
  return info;
}

ParsedFrameData HevcDecodeSession::ParseAndUpload(uint8_t const* au_data, uint32_t au_size) {
  // Convert the length-prefixed AU into Annex B form Vulkan Video
  // expects, plus per-VCL slice offsets and the first slice NAL bytes
  // for the slice-header parse below.
  AnnexBAu au = ConvertToAnnexB(au_data, au_size, record_.lengthSizeMinusOne);

  MBASE_ASSERT(!au.slice_offsets.empty());
  MBASE_ASSERT(!au.first_slice_nalu.empty());
  MBASE_ASSERT_MSG(au.annex_b.size() <= bitstream_buffer_size_,
    "Bitstream buffer too small for this AU.");

  ParsedFrameData parsed{};
  parsed.bitstream_size = static_cast<uint32_t>(au.annex_b.size());
  parsed.slice_offsets  = std::move(au.slice_offsets);
  parsed.ring_slot      = bitstream_ring_index_;
  bitstream_ring_index_ = (bitstream_ring_index_ + 1u) % kBitstreamRingSize;

  mnexus::QueueSelection queue_selection;
  device_->GetQueueSelection(queue_selection);
  MBASE_ASSERT(queue_selection.dedicated_video_decode.has_value());

  // Wait until the GPU is done reading the slot we are about to
  // overwrite. The host memcpy in `WriteMappedBuffer` races against
  // an in-flight decode reading the same slot otherwise.
  if (bitstream_ring_last_decode_id_[parsed.ring_slot].Get() != 0) {
    device_->QueueWaitIdle(
      queue_selection.dedicated_video_decode.value(),
      bitstream_ring_last_decode_id_[parsed.ring_slot]);
  }

  // `WriteMappedBuffer` is a pure memcpy + flush; it does NOT touch
  // the queue's timeline (unlike `QueueWriteBuffer`'s mappable path).
  device_->WriteMappedBuffer(
    bitstream_ring_handles_[parsed.ring_slot],
    0,
    au.annex_b.data(),
    parsed.bitstream_size
  );

  // Parse the picture's slice header on the session's vidsynt context
  // (the same one that owns the parsed VPS/SPS/PPS, so we satisfy
  // vidsynt's per-context cache lookup for set_active_*).
  {
    VidsyntResult const r_sps = vidsynt_hevc_context_set_active_sps(record_.vs_ctx_, record_.sps);
    VidsyntResult const r_pps = vidsynt_hevc_context_set_active_pps(record_.vs_ctx_, record_.pps);
    MBASE_ASSERT_MSG(r_sps == VidsyntResult::Success, "vidsynt_hevc_context_set_active_sps failed.");
    MBASE_ASSERT_MSG(r_pps == VidsyntResult::Success, "vidsynt_hevc_context_set_active_pps failed.");
  }

  VidsyntHevcNalu const* picture_nalu = nullptr;
  {
    VidsyntResult const r = vidsynt_hevc_parse_nalu_from_bytes(
      record_.vs_ctx_, au.first_slice_nalu.data(), au.first_slice_nalu.size(), &picture_nalu);
    MBASE_ASSERT_MSG(r == VidsyntResult::Success, "vidsynt_hevc_parse_nalu_from_bytes (slice) failed.");
  }
  VidsyntHevcSliceSegmentHeader const* slice_header = nullptr;
  {
    VidsyntResult const r = vidsynt_hevc_nalu_get_slice_header(record_.vs_ctx_, picture_nalu, &slice_header);
    MBASE_ASSERT_MSG(r == VidsyntResult::Success, "vidsynt_hevc_nalu_get_slice_header failed.");
  }

  VidsyntHevcNaluType const nal_type = vidsynt_hevc_nalu_get_type(picture_nalu);
  parsed.is_idr       = (vidsynt_hevc_nalu_type_is_idr(nal_type)       != 0);
  parsed.is_irap      = (vidsynt_hevc_nalu_type_is_irap(nal_type)      != 0);
  parsed.is_rasl      = (vidsynt_hevc_nalu_type_is_rasl(nal_type)      != 0);
  // Force is_reference=true for ALL pictures: HEVC `_N` NAL types are
  // only "non-reference for higher sub-layers" and CAN still be the
  // target of a same-sub-layer slice's RPS, so trusting the NAL type
  // would lose pictures the encoder still needs.
  parsed.is_reference = true;

  // POC computer state. Reset only on IDR (= start of a new CVS).
  // CRA encountered MID-DECODE does NOT reset -- it continues the
  // existing CVS as a normal IRAP. CRA reached VIA SEEK is handled by
  // the caller, which calls `ResetSessionState` before re-running
  // ParseAndUpload from the IRAP.
  if (parsed.is_idr) {
    ResetSessionState();
  }
  {
    VidsyntResult const r = vidsynt_hevc_poc_compute(poc_computer_, record_.sps, record_.pps, slice_header, &parsed.poc);
    MBASE_ASSERT_MSG(r == VidsyntResult::Success, "vidsynt_hevc_poc_compute failed.");
  }

  // Build the RefPicSet*Curr* arrays + active references list from
  // the slice's RPS. The RPS lives EITHER in the SPS table (indexed
  // by `short_term_ref_pic_set_idx`) OR inline in the slice header
  // (`short_term_ref_pic_set` field, when sps_flag == 0). For IDR
  // there is no RPS at all.
  bool const sps_rps =
    !parsed.is_idr && (slice_header->short_term_ref_pic_set_sps_flag != 0u);

  std::array<uint8_t, 8> ref_curr_before{};  ref_curr_before.fill(0xFFu);
  std::array<uint8_t, 8> ref_curr_after{};   ref_curr_after.fill(0xFFu);
  std::array<uint8_t, 8> ref_lt_curr{};      ref_lt_curr.fill(0xFFu);

  if (!parsed.is_idr) {
    VidsyntHevcShortTermRefPicSet const* strps_ptr = nullptr;
    if (sps_rps) {
      uint8_t const rps_idx = slice_header->short_term_ref_pic_set_idx;
      MBASE_ASSERT_MSG(rps_idx < record_.sps->short_term_ref_pic_set_count,
        "short_term_ref_pic_set_idx out of range of SPS's short_term_ref_pic_sets.");
      strps_ptr = &record_.sps->short_term_ref_pic_sets[rps_idx];
    } else {
      strps_ptr = &slice_header->short_term_ref_pic_set;
    }
    VidsyntHevcShortTermRefPicSet const& strps = *strps_ptr;

    MBASE_ASSERT_MSG(!strps.flags.inter_ref_pic_set_prediction_flag,
      "inter_ref_pic_set_prediction (STRPS derived from another RPS) is not yet supported.");

    uint32_t before_count = 0;
    uint32_t after_count  = 0;

    int32_t prev_delta = 0;
    for (uint32_t i = 0; i < strps.num_negative_pics; ++i) {
      int32_t const delta = -static_cast<int32_t>(strps.delta_poc_s0_minus1[i] + 1) + prev_delta;
      prev_delta = delta;
      bool const used_curr = ((strps.used_by_curr_pic_s0_flag >> i) & 1u) != 0u;
      int32_t const ref_poc = parsed.poc + delta;

      if (!used_curr) continue;  // Foll: kept alive in DPB by lowest-POC eviction; not bound as a ref here.
      int const slot_idx = dpb_tracker_->FindSlotByPoc(ref_poc);
      if (slot_idx < 0) {
        MBASE_LOG_WARN("HevcDecodeSession::ParseAndUpload: Curr ref POC {} not found in DPB tracker (skipping).", ref_poc);
        continue;
      }
      MBASE_ASSERT_MSG(before_count < ref_curr_before.size(),
        "RefPicSetStCurrBefore overflow (>8 negative-delta Curr refs).");
      ref_curr_before[before_count++] = static_cast<uint8_t>(slot_idx);
      parsed.active_refs.push_back(MakeRefSlotInfo(slot_idx, ref_poc));
    }

    prev_delta = 0;
    for (uint32_t i = 0; i < strps.num_positive_pics; ++i) {
      int32_t const delta = static_cast<int32_t>(strps.delta_poc_s1_minus1[i] + 1) + prev_delta;
      prev_delta = delta;
      bool const used_curr = ((strps.used_by_curr_pic_s1_flag >> i) & 1u) != 0u;
      int32_t const ref_poc = parsed.poc + delta;

      if (!used_curr) continue;
      int const slot_idx = dpb_tracker_->FindSlotByPoc(ref_poc);
      if (slot_idx < 0) {
        MBASE_LOG_WARN("HevcDecodeSession::ParseAndUpload: Curr ref POC {} not found in DPB tracker (skipping).", ref_poc);
        continue;
      }
      MBASE_ASSERT_MSG(after_count < ref_curr_after.size(),
        "RefPicSetStCurrAfter overflow (>8 positive-delta Curr refs).");
      ref_curr_after[after_count++] = static_cast<uint8_t>(slot_idx);
      parsed.active_refs.push_back(MakeRefSlotInfo(slot_idx, ref_poc));
    }
  }

  // Pick the destination DPB slot:
  // - Reference pictures get a real slot via the tracker (range
  //   [0, max_dpb_slots-1)).
  // - Non-reference pictures always go to the reserved last slot
  //   (max_dpb_slots-1), kept outside the tracker.
  // Every picture is treated as a reference (see is_reference forced
  // above), so the tracker always allocates a real slot. Lowest-POC
  // eviction (inside AllocateSetupSlot) handles the full-tracker
  // case the same way folgos's working HEVC decoder does.
  parsed.setup_slot_index = dpb_tracker_->AllocateSetupSlot(parsed.poc);

  // Compose the picture_info for mnexus.
  parsed.picture_info.pic_order_cnt_val               = parsed.poc;
  parsed.picture_info.idr_pic_flag                    = parsed.is_idr;
  parsed.picture_info.irap_pic_flag                   = parsed.is_irap;
  parsed.picture_info.is_reference                    = parsed.is_reference;
  parsed.picture_info.short_term_ref_pic_set_sps_flag = sps_rps;
  parsed.picture_info.sps_video_parameter_set_id      = record_.sps->sps_video_parameter_set_id;
  parsed.picture_info.pps_seq_parameter_set_id        = record_.pps->pps_seq_parameter_set_id;
  parsed.picture_info.pps_pic_parameter_set_id        = record_.pps->pps_pic_parameter_set_id;
  std::memcpy(parsed.picture_info.ref_pic_set_st_curr_before, ref_curr_before.data(), ref_curr_before.size());
  std::memcpy(parsed.picture_info.ref_pic_set_st_curr_after,  ref_curr_after.data(),  ref_curr_after.size());
  std::memcpy(parsed.picture_info.ref_pic_set_lt_curr,        ref_lt_curr.data(),     ref_lt_curr.size());
  // For inline-RPS slices, the driver needs to skip past the RPS bits
  // when seeking past the slice header. SPS-based slices report 0.
  parsed.picture_info.num_bits_for_st_ref_pic_set_in_slice =
    sps_rps ? 0 : slice_header->num_bits_for_st_ref_pic_set_in_slice;

  return parsed;
}

void HevcDecodeSession::DecodeOnVideoQueue(ParsedFrameData const& parsed) {
  mnexus::QueueSelection queue_selection;
  device_->GetQueueSelection(queue_selection);
  MBASE_ASSERT(queue_selection.dedicated_video_decode.has_value());
  mnexus::QueueId const& video_decode_queue = queue_selection.dedicated_video_decode.value();

  auto const setup_subresource = mnexus::TextureSubresourceRange::SingleSubresource(
    mnexus::TextureAspectFlagBits::kPlane0 | mnexus::TextureAspectFlagBits::kPlane1,
    0, parsed.setup_slot_index
  );

  mnexus::ICommandList* cl = device_->CreateCommandList({.queue_family_index = video_decode_queue.queue_family_index });
  {
    MNEXUS_SCOPED_DEBUG_REGION(cl, "VideoDecodeCatchUp");

    cl->TextureBarrier(
      dpb_texture_handle_,
      setup_subresource,
      mnexus::ResourceBarrierStageFlagBits::kVideoDecode,
      mnexus::ResourceBarrierState::kVideoDecodeDpb
    );

    std::vector<mnexus::VideoReferenceSlotInfo> bound_slots;
    bound_slots.reserve(1 + parsed.active_refs.size());
    {
      mnexus::VideoReferenceSlotInfo setup_bind{};
      setup_bind.slot_index        = -1;
      setup_bind.picture           = dpb_texture_handle_;
      setup_bind.array_layer       = parsed.setup_slot_index;
      setup_bind.pic_order_cnt_val = parsed.poc;
      bound_slots.push_back(setup_bind);
    }
    for (auto const& ref : parsed.active_refs) {
      bound_slots.push_back(ref);
    }

    mnexus::BeginVideoCodingDesc begin_desc{};
    begin_desc.session    = video_session_handle_;
    begin_desc.parameters = video_session_parameters_handle_;
    begin_desc.bound_reference_slots = mnexus::container::ArrayProxy<const mnexus::VideoReferenceSlotInfo>{
      bound_slots.data(), static_cast<uint32_t>(bound_slots.size())
    };
    cl->BeginVideoCoding(begin_desc);

    if (ConsumeSessionResetPending()) {
      cl->ControlVideoCodingReset();
    }

    mnexus::DecodeVideoH265Desc decode_desc{};
    decode_desc.src_buffer            = bitstream_ring_handles_[parsed.ring_slot];
    decode_desc.src_buffer_offset     = 0;
    decode_desc.src_buffer_range      = bitstream_buffer_size_;
    decode_desc.slice_segment_offsets = mnexus::container::ArrayProxy<uint64_t const>{
      parsed.slice_offsets.data(), static_cast<uint32_t>(parsed.slice_offsets.size())
    };
    decode_desc.setup_reference.slot_index        = static_cast<int32_t>(parsed.setup_slot_index);
    decode_desc.setup_reference.picture           = dpb_texture_handle_;
    decode_desc.setup_reference.array_layer       = parsed.setup_slot_index;
    decode_desc.setup_reference.pic_order_cnt_val = parsed.poc;
    decode_desc.active_references = mnexus::container::ArrayProxy<const mnexus::VideoReferenceSlotInfo>{
      parsed.active_refs.data(), static_cast<uint32_t>(parsed.active_refs.size())
    };
    decode_desc.picture_info = parsed.picture_info;
    cl->DecodeVideoH265(decode_desc);

    cl->EndVideoCoding();
  }
  cl->End();
  mnexus::IntraQueueSubmissionId const id = device_->QueueSubmitCommandList(video_decode_queue, cl);
  bitstream_ring_last_decode_id_[parsed.ring_slot] = id;
}

} // namespace mhevcdec
