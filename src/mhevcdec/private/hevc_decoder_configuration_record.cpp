// TU header --------------------------------------------
#include "mhevcdec/public/hevc_decoder_configuration_record.h"

// c++ system headers -----------------------------------
#include <cstring>
#include <utility>

// public project headers -------------------------------
#include "mbase/public/assert.h"
#include "mbase/public/log.h"

namespace mhevcdec {

void HevcDecoderConfigurationRecord::swap(HevcDecoderConfigurationRecord& other) noexcept {
  using std::swap;
  swap(configurationVersion,                 other.configurationVersion);
  swap(general_profile_space,                other.general_profile_space);
  swap(general_tier_flag,                    other.general_tier_flag);
  swap(general_profile_idc,                  other.general_profile_idc);
  swap(general_profile_compatibility_flags,  other.general_profile_compatibility_flags);
  swap(general_constraint_indicator_flags,   other.general_constraint_indicator_flags);
  swap(general_level_idc,                    other.general_level_idc);
  swap(min_spatial_segmentation_idc,         other.min_spatial_segmentation_idc);
  swap(parallelismType,                      other.parallelismType);
  swap(chromaFormat,                         other.chromaFormat);
  swap(bitDepthLumaMinus8,                   other.bitDepthLumaMinus8);
  swap(bitDepthChromaMinus8,                 other.bitDepthChromaMinus8);
  swap(avgFrameRate,                         other.avgFrameRate);
  swap(constantFrameRate,                    other.constantFrameRate);
  swap(numTemporalLayers,                    other.numTemporalLayers);
  swap(temporalIdNested,                     other.temporalIdNested);
  swap(lengthSizeMinusOne,                   other.lengthSizeMinusOne);
  swap(numOfArrays,                          other.numOfArrays);
  swap(vps,                                  other.vps);
  swap(sps,                                  other.sps);
  swap(pps,                                  other.pps);
  swap(vs_ctx_,                              other.vs_ctx_);
  swap(vps_data,                             other.vps_data);
  swap(sps_data,                             other.sps_data);
  swap(pps_data,                             other.pps_data);
}

std::optional<HevcDecoderConfigurationRecord> HevcDecoderConfigurationRecord::Parse(void const* data, uint32_t size) {
  if (size < 8 + 23) {
    MBASE_LOG_ERROR("Data too small for HevcDecoderConfigurationRecord: size={}", size);
    return std::nullopt;
  }

  auto* bytes = static_cast<uint8_t const*>(data);

  uint32_t const box_type =
      (uint32_t(bytes[4]) << 24) | (uint32_t(bytes[5]) << 16)
    | (uint32_t(bytes[6]) <<  8) |  uint32_t(bytes[7]);
  // 'hvcC' four-char code as a big-endian uint32.
  constexpr uint32_t kHvcCFourCC =
    (uint32_t('h') << 24) | (uint32_t('v') << 16) | (uint32_t('c') << 8) | uint32_t('C');
  if (box_type != kHvcCFourCC) {
    MBASE_LOG_ERROR("Invalid box type for HevcDecoderConfigurationRecord: box_type=0x{:08X}", box_type);
    return std::nullopt;
  }

  uint32_t offset = 8;

  auto read_u8 = [&]() -> uint8_t {
    MBASE_ASSERT(offset + 1 <= size);
    return bytes[offset++];
  };
  auto read_u16 = [&]() -> uint16_t {
    MBASE_ASSERT(offset + 2 <= size);
    uint16_t value = (bytes[offset] << 8) | bytes[offset + 1];
    offset += 2;
    return value;
  };
  auto read_u32 = [&]() -> uint32_t {
    MBASE_ASSERT(offset + 4 <= size);
    uint32_t value = (bytes[offset] << 24) | (bytes[offset + 1] << 16) | (bytes[offset + 2] << 8) | bytes[offset + 3];
    offset += 4;
    return value;
  };

  HevcDecoderConfigurationRecord record{};

  record.configurationVersion = read_u8();

  uint8_t profile_space_and_flags = read_u8();
  record.general_profile_space = (profile_space_and_flags >> 6) & 0x3;
  record.general_tier_flag = (profile_space_and_flags >> 5) & 0x1;
  record.general_profile_idc = profile_space_and_flags & 0x1F;

  record.general_profile_compatibility_flags = read_u32();
  record.general_constraint_indicator_flags = (static_cast<uint64_t>(read_u32()) << 32) | read_u16();
  record.general_level_idc = read_u8();
  record.min_spatial_segmentation_idc = read_u16() & 0x0FFF;
  record.parallelismType = read_u8() & 0x3;
  record.chromaFormat = read_u8() & 0x3;
  record.bitDepthLumaMinus8 = read_u8() & 0x7;
  record.bitDepthChromaMinus8 = read_u8() & 0x7;
  record.avgFrameRate = read_u16();

  uint8_t misc = read_u8();
  record.constantFrameRate = (misc >> 6) & 0x3;
  record.numTemporalLayers = (misc >> 3) & 0x7;
  record.temporalIdNested = (misc >> 2) & 0x1;
  record.lengthSizeMinusOne = misc & 0x3;

  record.numOfArrays = read_u8();

  record.vs_ctx_ = vidsynt_hevc_context_new();

  bool nal_unit_parsing_failed = false;

  for (uint32_t i = 0; i < record.numOfArrays; ++i) {
    bool array_completeness = (read_u8() >> 7) & 0x1;
    uint16_t nal_unit_count = read_u16();

    for (uint32_t j = 0; j < nal_unit_count; ++j) {
      uint16_t nal_unit_length = read_u16();
      MBASE_ASSERT(offset + nal_unit_length <= size);
      // nal_unit_data: bytes[offset .. offset + nal_unit_length - 1]

      VidsyntHevcNalu const* nal_unit = nullptr;
      VidsyntResult result = vidsynt_hevc_parse_nalu_from_bytes(record.vs_ctx_, bytes + offset, nal_unit_length, &nal_unit);
      if (result != VidsyntResult::Success) {
        // May be an SEI NAL unit which vidsynt does not support parsing; remember and later if we have all VPS/SPS/PPS we don't treat this as an error.
        nal_unit_parsing_failed = true;

        MBASE_LOG_WARN("Failed to parse NAL unit: result={}", static_cast<uint32_t>(result));

        // Continue parsing other NAL units in the configuration record; we may be able to get the VPS/SPS/PPS even if some other NAL units fail to parse.
        offset += nal_unit_length;
        continue;
      }

      VidsyntHevcNaluType nal_unit_type = vidsynt_hevc_nalu_get_type(nal_unit);
      MBASE_LOG_DEBUG("NAL unit: array_completeness={}, nal_unit_type={}", array_completeness, static_cast<uint32_t>(nal_unit_type));

      switch (nal_unit_type) {
      case VIDSYNT_HEVC_NALU_VPS_NUT:
      case VIDSYNT_HEVC_NALU_SPS_NUT:
      case VIDSYNT_HEVC_NALU_PPS_NUT:
        break;
      default:
        MBASE_LOG_DEBUG("Skipping unexpected NAL unit type: {}", static_cast<uint32_t>(nal_unit_type));
        continue;
      }

      switch (nal_unit_type) {
        case VIDSYNT_HEVC_NALU_VPS_NUT:
          record.vps_data.resize(nal_unit_length);
          std::memcpy(record.vps_data.data(), bytes + offset, nal_unit_length);
          MBASE_ASSERT(vidsynt_hevc_nalu_get_vps(record.vs_ctx_, nal_unit, &record.vps) == VidsyntResult::Success);
          break;
        case VIDSYNT_HEVC_NALU_SPS_NUT:
          record.sps_data.resize(nal_unit_length);
          std::memcpy(record.sps_data.data(), bytes + offset, nal_unit_length);
          MBASE_ASSERT(vidsynt_hevc_nalu_get_sps(record.vs_ctx_, nal_unit, &record.sps) == VidsyntResult::Success);
          break;
        case VIDSYNT_HEVC_NALU_PPS_NUT:
          record.pps_data.resize(nal_unit_length);
          std::memcpy(record.pps_data.data(), bytes + offset, nal_unit_length);
          MBASE_ASSERT(vidsynt_hevc_nalu_get_pps(record.vs_ctx_, nal_unit, &record.pps) == VidsyntResult::Success);
          break;
        default:
          MBASE_LOG_WARN("Unexpected NAL unit type: {}", static_cast<uint32_t>(nal_unit_type));
          break;
      }

      offset += nal_unit_length;
    }
  }

  if (nal_unit_parsing_failed) {
    if (record.vps && record.sps && record.pps) {
      MBASE_LOG_WARN("Some NAL units failed to parse, but VPS/SPS/PPS were successfully parsed; ignoring parsing failures");
    } else {
      MBASE_LOG_ERROR("Some NAL units failed to parse and we don't have all of VPS/SPS/PPS; treating this as an error");
      return std::nullopt;
    }
  }

  return record;
}

} // namespace mhevcdec
