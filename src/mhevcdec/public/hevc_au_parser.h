#pragma once

// c++ system headers -----------------------------------
#include <cstdint>
#include <vector>

namespace mhevcdec {

/// Container-agnostic HEVC access-unit byte helpers. The input format
/// matches the on-disk encoding used by ISOBMFF / MP4: each NAL unit
/// is preceded by a `length_size_minus_one + 1` byte big-endian length
/// prefix. No L-SMASH dependency; callers fetch sample bytes from
/// whatever demuxer they prefer and pass a raw pointer.
///
/// HEVC NAL unit type encoding: `nal_unit_type` is bits 1..6 of the
/// NAL header byte (the first byte after the size prefix); VCL NAL
/// types are `0..31`, IRAP VCLs are `16..23` (BLA_W_LP .. RSV_IRAP_VCL23).

/// Returns true if `(data, size)` is an IRAP access unit -- i.e. its
/// first VCL NAL unit's type is in `[16, 23]`. Returns false for
/// non-IRAP VCLs and for AUs that contain no VCL NAL (degenerate).
bool IsIrapAU(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one);

/// Returns true if `(data, size)`'s first VCL NAL unit is a RASL
/// picture (NAL types 8 or 9 -- `RASL_N` / `RASL_R`). RASL pictures
/// reference the previous GOP and become undecodable after a
/// random-access entry to a CRA, so callers usually drop them
/// without parsing the slice header.
bool IsRaslAU(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one);

/// HDR static metadata extracted from PREFIX_SEI NAL units within a
/// single access unit. mdcv = `mastering_display_colour_volume`
/// (SEI payload type 137); clli = `content_light_level_info` (SEI
/// payload type 144). All fields zero-initialized; use `*_present`
/// to tell "absent" from "set to zero".
struct HdrStaticSeiMetadata final {
  bool     mdcv_present                     = false;
  uint16_t display_primaries_g_x            = 0;
  uint16_t display_primaries_g_y            = 0;
  uint16_t display_primaries_b_x            = 0;
  uint16_t display_primaries_b_y            = 0;
  uint16_t display_primaries_r_x            = 0;
  uint16_t display_primaries_r_y            = 0;
  uint16_t white_point_x                    = 0;
  uint16_t white_point_y                    = 0;
  /// On disk this is in 0.0001-nit units; we divide by 10000 here
  /// for a direct nit value (matches the container-side accessor on
  /// `mdemux::Mp4HdrStaticMetadata`).
  uint32_t max_display_mastering_luminance      = 0;
  uint32_t min_display_mastering_luminance_x10000 = 0;

  bool     clli_present                     = false;
  uint16_t max_content_light_level          = 0;  // MaxCLL in nits
  uint16_t max_pic_average_light_level      = 0;  // MaxFALL in nits
};

/// Walks the AU's PREFIX_SEI NAL units (type 39), removes emulation
/// prevention bytes, and parses any mdcv / clli SEI messages it
/// finds. Returns whatever was found; absent messages leave their
/// `*_present` flags false. Cheap (single linear pass over the AU
/// bytes); callers typically run this once at OnStart on the first
/// IDR sample and cache the result.
HdrStaticSeiMetadata ExtractHdrStaticSeiMetadata(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one);

/// Annex B form of an access unit, as required by the Vulkan Video
/// HEVC decode operation: NAL units separated by 3-byte start codes
/// (`00 00 01`), with per-VCL slice offsets recorded for the
/// `pSliceSegmentOffsets` field.
struct AnnexBAu final {
  std::vector<uint8_t>  annex_b;          ///< Concatenated NAL units with start codes.
  std::vector<uint64_t> slice_offsets;    ///< Byte offsets in `annex_b` of each VCL NAL's start code.
  std::vector<uint8_t>  first_slice_nalu; ///< Raw bytes of the first VCL NAL (for slice header parse).
};

/// Convert a length-prefixed access unit to Annex B form. AUD NAL
/// units (type 35) are dropped on the way through; everything else is
/// preserved with a 3-byte start code prefix. Asserts that NAL length
/// fields stay within `size`.
AnnexBAu ConvertToAnnexB(uint8_t const* data, uint32_t size, uint8_t length_size_minus_one);

} // namespace mhevcdec
