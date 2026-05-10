// TU header --------------------------------------------
#include "mhevcdec/public/hevc_au_parser.h"

// c++ system headers -----------------------------------
#include <vector>

// public project headers -------------------------------
#include "mbase/public/assert.h"

namespace mhevcdec {

bool IsIrapAU(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one) {
  uint8_t const length_size = static_cast<uint8_t>(length_size_minus_one + 1);
  uint32_t pos = 0;
  while (pos + length_size <= size) {
    uint32_t nal_len = 0;
    for (uint8_t i = 0; i < length_size; ++i) {
      nal_len = (nal_len << 8) | data[pos++];
    }
    if (pos + nal_len > size) break;
    uint8_t const nal_type = static_cast<uint8_t>((data[pos] >> 1) & 0x3F);
    if (nal_type < 32) {  // VCL NAL
      return (nal_type >= 16 && nal_type <= 23);
    }
    pos += nal_len;
  }
  return false;
}

namespace {

/// EBSP -> RBSP: strip emulation-prevention bytes (00 00 03 -> 00 00).
/// Operates on the SEI message stream after the 2-byte NAL header.
std::vector<uint8_t> EbspToRbsp(uint8_t const* data, uint32_t size) {
  std::vector<uint8_t> out;
  out.reserve(size);
  uint32_t i = 0;
  while (i < size) {
    if (i + 2 < size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 3) {
      out.push_back(0);
      out.push_back(0);
      i += 3;
    } else {
      out.push_back(data[i]);
      ++i;
    }
  }
  return out;
}

uint16_t ReadU16Be(uint8_t const* p) {
  return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8) | p[1]);
}
uint32_t ReadU32Be(uint8_t const* p) {
  return (static_cast<uint32_t>(p[0]) << 24)
       | (static_cast<uint32_t>(p[1]) << 16)
       | (static_cast<uint32_t>(p[2]) << 8)
       |  static_cast<uint32_t>(p[3]);
}

void ParseSeiMessageStream(std::vector<uint8_t> const& rbsp, HdrStaticSeiMetadata& out) {
  uint32_t pos = 0;
  uint32_t const total = static_cast<uint32_t>(rbsp.size());
  while (pos < total) {
    // payload_type: u(8) bytes summed until the byte != 0xFF.
    uint32_t payload_type = 0;
    while (pos < total && rbsp[pos] == 0xFF) {
      payload_type += 0xFF;
      ++pos;
    }
    if (pos >= total) break;
    payload_type += rbsp[pos++];

    // payload_size: same pattern.
    uint32_t payload_size = 0;
    while (pos < total && rbsp[pos] == 0xFF) {
      payload_size += 0xFF;
      ++pos;
    }
    if (pos >= total) break;
    payload_size += rbsp[pos++];

    if (pos + payload_size > total) break;
    uint8_t const* payload = rbsp.data() + pos;

    if (payload_type == 137 && payload_size >= 24) {
      // mastering_display_colour_volume (8 x u16 + 2 x u32 = 24 bytes,
      // big-endian, in GBR order per ISO/IEC 23008-2 D.2.28).
      out.mdcv_present                            = true;
      out.display_primaries_g_x                   = ReadU16Be(payload + 0);
      out.display_primaries_g_y                   = ReadU16Be(payload + 2);
      out.display_primaries_b_x                   = ReadU16Be(payload + 4);
      out.display_primaries_b_y                   = ReadU16Be(payload + 6);
      out.display_primaries_r_x                   = ReadU16Be(payload + 8);
      out.display_primaries_r_y                   = ReadU16Be(payload + 10);
      out.white_point_x                           = ReadU16Be(payload + 12);
      out.white_point_y                           = ReadU16Be(payload + 14);
      // 0.0001 nit units on the wire.
      out.max_display_mastering_luminance         = ReadU32Be(payload + 16) / 10000u;
      out.min_display_mastering_luminance_x10000  = ReadU32Be(payload + 20);
    } else if (payload_type == 144 && payload_size >= 4) {
      // content_light_level_info: 2 x u16 (MaxCLL, MaxFALL) in nits.
      out.clli_present                = true;
      out.max_content_light_level     = ReadU16Be(payload + 0);
      out.max_pic_average_light_level = ReadU16Be(payload + 2);
    }

    pos += payload_size;
  }
}

}  // namespace

HdrStaticSeiMetadata ExtractHdrStaticSeiMetadata(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one) {
  HdrStaticSeiMetadata out;
  uint8_t const length_size = static_cast<uint8_t>(length_size_minus_one + 1);
  uint32_t pos = 0;
  while (pos + length_size <= size) {
    uint32_t nal_len = 0;
    for (uint8_t i = 0; i < length_size; ++i) {
      nal_len = (nal_len << 8) | data[pos++];
    }
    if (pos + nal_len > size) break;

    uint8_t const nal_type = static_cast<uint8_t>((data[pos] >> 1) & 0x3F);
    if (nal_type == 39 /* PREFIX_SEI_NUT */) {
      // Skip the 2-byte NAL header and feed the rest through
      // EBSP -> RBSP before parsing SEI messages.
      if (nal_len > 2) {
        auto rbsp = EbspToRbsp(data + pos + 2, nal_len - 2);
        ParseSeiMessageStream(rbsp, out);
      }
    }
    pos += nal_len;
  }
  return out;
}

bool IsRaslAU(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one) {
  uint8_t const length_size = static_cast<uint8_t>(length_size_minus_one + 1);
  uint32_t pos = 0;
  while (pos + length_size <= size) {
    uint32_t nal_len = 0;
    for (uint8_t i = 0; i < length_size; ++i) {
      nal_len = (nal_len << 8) | data[pos++];
    }
    if (pos + nal_len > size) break;
    uint8_t const nal_type = static_cast<uint8_t>((data[pos] >> 1) & 0x3F);
    if (nal_type < 32) {  // VCL NAL
      return (nal_type == 8 || nal_type == 9);  // RASL_N / RASL_R
    }
    pos += nal_len;
  }
  return false;
}

AnnexBAu ConvertToAnnexB(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one) {
  uint8_t const length_size = static_cast<uint8_t>(length_size_minus_one + 1);
  MBASE_ASSERT(length_size >= 1 && length_size <= 4);

  AnnexBAu out;
  out.annex_b.reserve(size + size / 16);

  uint32_t pos = 0;
  while (pos + length_size <= size) {
    uint32_t nal_len = 0;
    for (uint8_t i = 0; i < length_size; ++i) {
      nal_len = (nal_len << 8) | data[pos++];
    }
    MBASE_ASSERT(pos + nal_len <= size);

    uint8_t const nal_byte0 = data[pos];
    uint8_t const nal_unit_type = static_cast<uint8_t>((nal_byte0 >> 1) & 0x3F);
    bool const is_vcl = (nal_unit_type <= 31);

    // The Vulkan Video bitstream buffer is meant to carry VCL NAL
    // units only; parameter sets are uploaded to the
    // VkVideoSessionParametersKHR via the hvcC path, and SEI / AUD /
    // EOS / EOB add nothing to the decode side. HDR10 captures
    // routinely emit one or two PREFIX_SEIs (mastering display, MaxCLL,
    // ...) before each VCL picture, which various drivers either
    // mis-parse or refuse outright.
    if (!is_vcl) {
      pos += nal_len;
      continue;
    }

    uint64_t const start_code_offset = out.annex_b.size();
    out.annex_b.push_back(0x00);
    out.annex_b.push_back(0x00);
    out.annex_b.push_back(0x01);
    out.annex_b.insert(out.annex_b.end(), data + pos, data + pos + nal_len);

    out.slice_offsets.push_back(start_code_offset);
    if (out.first_slice_nalu.empty()) {
      out.first_slice_nalu.assign(data + pos, data + pos + nal_len);
    }
    pos += nal_len;
  }

  return out;
}

} // namespace mhevcdec
