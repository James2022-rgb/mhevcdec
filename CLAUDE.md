# mhevcdec

Vulkan Video HEVC (H.265) decoder built on mnexus + vidsynt.
Owns the decode session lifetime (Vulkan video session, video
session parameters, DPB texture, bitstream ring, POC computer,
DPB tracker) and exposes container-agnostic AU helpers (IRAP /
RASL detection, length-prefix-to-Annex-B conversion, mdcv / clli
SEI extraction). Callers feed raw HEVC access units already
fetched from whatever demuxer they use; mhevcdec does not know
about MP4 or any container format.

## Language

All code comments MUST be written in English.

## Symbols

It is forbidden to use the full width forms of symbols that have
counterparts in ASCII. e.g. `()`, `:`, `,`, `0-9`.

## Coding style

- `m<short>` library naming.
- `src/<libname>/{public,private}` layout; public include path is
  reached as `#include "mhevcdec/public/<file>.h"`.
- TU header (`#include "<this file>.h"`) listed first in each
  `.cpp`, then C++ system headers, then external headers, then
  public project headers, then private project headers -- each
  group separated by a blank line.
- Slabs of related includes are grouped and labeled with the
  same `// public project headers --...` style markers used in
  the existing files.

## Build

CMake-based C++23 static library. Typically consumed as a
sibling-lib `add_subdirectory(... mhevcdec ...)` from a parent
project's `CMakeLists.txt`. The parent **MUST** add `mbase` and
`mnexus` first, with `MNEXUS_ENABLE_VIDEO_CODING=ON` so mnexus
declares both its own Vulkan-video API surface AND the `vidsynt`
target. mhevcdec asserts all three targets (`mbase`, `mnexus`,
`vidsynt`) already exist at configure time -- it does NOT pull
any of them in, so the parent stays in control of which version
is used.

Target name: `mhevcdec`. Links `mbase` + `mnexus` + `vidsynt`
PUBLIC.

`vidsynt` is PUBLIC because public headers expose parsed HEVC
VPS/SPS/PPS pointers (`VidsyntHevcVideoParameterSet const*`
etc.) and include `<vidsynt.h>` directly. Consumers that read
those fields see the vidsynt headers transitively.

When adding source files to `CMakeLists.txt`, list them in
alphabetical order within each `set(...)` block.

## Directory structure

```
src/mhevcdec/
  public/   <- API surface
    hevc_au_parser.h
    hevc_decode_session.h
    hevc_decoder_configuration_record.h
    hevc_dpb_tracker.h
  private/  <- implementations
    hevc_au_parser.cpp
    hevc_decode_session.cpp
    hevc_decoder_configuration_record.cpp
    hevc_dpb_tracker.cpp
```

## Public API

- `HevcDecoderConfigurationRecord` -- parsed `hvcC` box payload
  (the ISO/IEC 14496-15 record at the head of an HEVC track in
  MP4 / ISOBMFF). Owns a `VidsyntHevcContext` whose arena holds
  the parsed VPS / SPS / PPS pointers; destroying the record
  invalidates them. Consumers (typically `HevcDecodeSession`)
  take the record by move and keep it alive for the session's
  lifetime.
- `HevcDecodeSession` -- owns all the mnexus + vidsynt state
  needed to decode one HEVC stream: Vulkan video session +
  parameters, DPB texture (a 2D-array image with one layer per
  session DPB slot), bitstream ring, POC computer, DPB tracker.
  Caller passes `mnexus::IDevice*` (dependency-injection
  pattern -- mhevcdec borrows, does not own). Two main entry
  points: `ParseAndUpload(au_data, au_size) -> ParsedFrameData`
  (CPU + bitstream upload, no decode CL submit) and
  `DecodeOnVideoQueue(parsed)` (records + submits a decode-only
  CL on the dedicated video decode queue). Callers that want
  to record their own decode CL (e.g. to couple it with a QFOT
  release + DPB->display copy) use the parsed state directly
  and the session's resource accessors.
- `HevcDpbTracker` -- CPU-side mirror of the Vulkan video
  session's DPB-slot occupancy. POC <-> slot index lookup,
  lowest-POC eviction. Independent of the actual session
  because mnexus does not expose its session DPB state and
  downstream RPS resolution + setup-slot allocation needs the
  mapping.
- Container-agnostic AU byte helpers (free functions):
  - `IsIrapAU(data, size, length_size_minus_one)` -- first VCL
    NAL is in `[16, 23]`.
  - `IsRaslAU(data, size, length_size_minus_one)` -- first VCL
    NAL is `RASL_N` (8) or `RASL_R` (9).
  - `ConvertToAnnexB(data, size, length_size_minus_one)` --
    length-prefixed AU -> Annex B (3-byte start codes + per-VCL
    slice offsets + first VCL NAL bytes for slice-header
    parsing). AUD NAL units are dropped on the way through;
    SEI / EOS / EOB also (Vulkan Video bitstream buffer is
    meant to carry VCL NAL units only).
  - `ExtractHdrStaticSeiMetadata(data, size, length_size_minus_one)`
    -- walks PREFIX_SEI NAL units (type 39), removes emulation
    prevention bytes, parses mdcv (SEI payload type 137) and
    clli (type 144). Returns `HdrStaticSeiMetadata` with
    `*_present` flags so callers can distinguish absent from
    set-to-zero.
- `ParsedFrameData` -- output of `ParseAndUpload`. Carries the
  bitstream size, slice offsets, mnexus `DecodeVideoH265PictureInfo`,
  active reference slot infos, the setup DPB slot, the bitstream
  ring slot, POC, IDR / IRAP / RASL / is_reference flags.

The public types live in namespace `mhevcdec`.

## Dependencies

- `mbase` -- assertions, logging, access macros. Linked PUBLIC
  because public headers use `MBASE_*` macros. Provided by the
  parent; mhevcdec asserts the target exists.
- `mnexus` -- Vulkan abstraction. Public headers use
  `mnexus::IDevice*`, `mnexus::DecodeVideoH265PictureInfo`,
  `mnexus::TextureHandle`, etc., so it is PUBLIC. **MUST** be
  added by the parent with `MNEXUS_ENABLE_VIDEO_CODING=ON`.
  Provided by the parent; mhevcdec asserts the target exists.
- `vidsynt` -- Rust HEVC bitstream parser (cbindgen-generated
  C API). Provided transitively by mnexus when video coding is
  enabled. mhevcdec asserts the target exists; PUBLIC link
  because public headers include `<vidsynt.h>`.

## Platform / build constraint

Vulkan Video HEVC decode is currently only enabled in mnexus on
Windows (per mnexus's own `MNEXUS_ENABLE_VIDEO_CODING` cascade).
On platforms where video coding stays OFF, the `vidsynt` target
is not declared and mhevcdec's CMakeLists fatal-errors out at
configure time. Gate `add_subdirectory(... mhevcdec ...)` on
`WIN32` (or whatever predicate mirrors mnexus's video-coding
enablement) in the parent build.

## Threading

A single `HevcDecodeSession` is not internally synchronized.
Each session owns its own bitstream ring, POC computer, and DPB
tracker, so multiple sessions on the same `IDevice` can be used
from different threads concurrently. Calls on the **same**
session (most notably `ParseAndUpload`, which is the main
mutating one -- it writes to the bitstream ring and may
`QueueWaitIdle` on the previous decode of a wrapped slot) must
be serialized by the caller.

## Commit messages

Conventional-Commits-style with the lib as the scope, e.g.
`feat(mhevcdec): ...`, `fix(mhevcdec): ...`, `perf(mhevcdec): ...`,
`docs(mhevcdec): ...`, `refactor(mhevcdec): ...`.
