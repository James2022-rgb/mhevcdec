#pragma once

// c++ system headers -----------------------------------
#include <cstdint>
#include <optional>
#include <vector>

// external headers -------------------------------------
#include "vidsynt.h"

// public project headers -------------------------------
#include "mbase/public/access.h"

namespace mhevcdec {

/// Parsed `HEVCDecoderConfigurationRecord` (ISO/IEC 14496-15) -- the hvcC
/// box payload found at the head of an HEVC track in an MP4 / ISOBMFF
/// container. Owns a `VidsyntHevcContext` whose arena holds the parsed
/// VPS / SPS / PPS pointers (`vps`, `sps`, `pps`); destroying the record
/// invalidates them, so consumers (typically a `HevcDecodeSession`)
/// take the record by move and keep it alive for the session's lifetime.
struct HevcDecoderConfigurationRecord final {
  HevcDecoderConfigurationRecord() = default;
  ~HevcDecoderConfigurationRecord() {
    if (vs_ctx_) {
      vidsynt_hevc_context_free(vs_ctx_);
      vs_ctx_ = nullptr;
    }
  }
  MBASE_DISALLOW_COPY(HevcDecoderConfigurationRecord);
  HevcDecoderConfigurationRecord(HevcDecoderConfigurationRecord&& rhs) noexcept {
    swap(rhs);
  }
  HevcDecoderConfigurationRecord& operator=(HevcDecoderConfigurationRecord&& rhs) noexcept {
    if (this != &rhs) {
      HevcDecoderConfigurationRecord tmp{};
      tmp.swap(*this);  // destroy current contents via tmp's dtor
      swap(rhs);
    }
    return *this;
  }

  void swap(HevcDecoderConfigurationRecord& other) noexcept;

  uint8_t  configurationVersion = 0;
  uint8_t  general_profile_space = 0;
  uint8_t  general_tier_flag = 0;
  uint8_t  general_profile_idc = 0;
  uint32_t general_profile_compatibility_flags = 0;
  uint64_t general_constraint_indicator_flags = 0;
  uint8_t  general_level_idc = 0;
  uint16_t min_spatial_segmentation_idc = 0;
  uint8_t  parallelismType = 0;
  uint8_t  chromaFormat = 0;
  uint8_t  bitDepthLumaMinus8 = 0;
  uint8_t  bitDepthChromaMinus8 = 0;
  uint16_t avgFrameRate = 0;
  uint8_t  constantFrameRate = 0;
  uint8_t  numTemporalLayers = 0;
  uint8_t  temporalIdNested = 0;
  uint8_t  lengthSizeMinusOne = 0;
  uint8_t  numOfArrays = 0;

  std::vector<uint8_t> vps_data;
  std::vector<uint8_t> sps_data;
  std::vector<uint8_t> pps_data;

  // Pointers to the VPS/SPS/PPS obtained from parsing the NAL units.
  // These are owned by `vs_ctx_` and become invalid when it is freed.
  VidsyntHevcVideoParameterSet const*    vps = nullptr;
  VidsyntHevcSequenceParameterSet const* sps = nullptr;
  VidsyntHevcPictureParameterSet const*  pps = nullptr;

  // The vidsynt context is exposed for downstream slice-header parsing
  // and POC computation against the same parsed VPS/SPS/PPS.
  VidsyntHevcContext* vs_ctx_ = nullptr;

  /// Parses the bytes of an MP4 `hvcC` box (4-byte size + 4-byte
  /// 'hvcC' tag + payload). Returns `std::nullopt` on malformed input
  /// or when the embedded VPS/SPS/PPS NAL units cannot be parsed.
  static std::optional<HevcDecoderConfigurationRecord> Parse(void const* data, uint32_t size);
};

} // namespace mhevcdec
