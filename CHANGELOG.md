# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/);
this project uses [Semantic Versioning](https://semver.org/).

<!-- Release procedure: rename the heading below from "## [Unreleased] - <version>"
     to "## [<version>] - <YYYY-MM-DD>", commit that rename, then push the tag.
     (release.yml's notes extractor also accepts the current "## [Unreleased] -
     <version>" form as a transitional fallback, so a tag pushed before the
     rename still works -- but renaming first keeps this file accurate.) -->

## [Unreleased] - 1.4.0

### Added
- **PNG container support**: `parseFrom()` reads `eXIf` (raw TIFF block) and uncompressed
  `iTXt` (`XML:com.adobe.xmp`) chunks with IEEE 802.3 CRC-32 verification, overflow-safe length
  checks, chunk-count/size caps, and skips image data (`IDAT`) without reading it.
- **WebP container support**: `parseFrom()` reads `EXIF` (raw TIFF or `"Exif\0\0"`-prefixed) and
  `XMP ` RIFF chunks with odd-length padding handling, overflow-safe length checks, chunk-count/size
  caps, and skips image data without reading it.
- **DJI RTK accuracy** (`drone-dji:RtkStdLon`, `drone-dji:RtkStdLat`, `drone-dji:RtkStdHgt`):
  sets `GeoLocation.AccuracyXY = hypot(RtkStdLat, RtkStdLon)` and `GeoLocation.AccuracyZ = RtkStdHgt`,
  strictly gated by `drone-dji:RtkFlag == 50` (RTK fixed). Non-fixed flags (such as `16` or `34`)
  do not populate accuracy.
- **Autel `drone:` XMP namespace** (`Make` `"Autel Robotics"` or `"Autel"`, or `drone:` attributes
  when `Make` is empty during XMP-before-EXIF JPEG parsing): parses `drone:AbsoluteAltitude`
  (gated by `drone:GpsStatus != "Invalid"`), `drone:RelativeAltitude`, `drone:GimbalRoll/Pitch/YawDegree`,
  `drone:FlightX/Y/ZSpeed`, `drone:DewarpFlag`, `drone:DewarpData`, `drone:ShutterType`, `drone:RtkFlag`,
  and `drone:RtkStdLon/Lat/Hgt` gated by `drone:RtkFlag == 50`.
- **Generic `Camera:GPSXYAccuracy` / `Camera:GPSZAccuracy`** fallback for any camera make when
  `AccuracyXY` / `AccuracyZ` are not yet set.
- **EXIF `GPSHPositioningError` (tag `0x001F`)**: populates `GeoLocation.AccuracyXY` if not yet set.
  `GeoLocation.hasAccuracy()` continues to require both `AccuracyXY` and `AccuracyZ`; callers accepting
  XY-only accuracy should inspect `HasField(FIELD_ID_GeoLocation_AccuracyXY)` or `AccuracyXY > 0`.
  All accuracy fields reject non-finite, zero, and negative values cleanly.
- **Standard EXIF GPS navigation tags**: `GeoLocation.GPSImgDirection` / `GPSImgDirectionRef`
  (`0x0011`/`0x0010`), `GeoLocation.GPSTrack` / `GPSTrackRef` (`0x000F`/`0x000E`), and
  `GeoLocation.GPSSpeed` (converted to m/s) / `GPSSpeedRef` (`0x000D`/`0x000C`, defaulting to `'K'`),
  with `hasImgDirection()`, `hasTrack()`, and `hasGPSSpeed()`. Zero-denominator rationals are rejected.
- **RTK flag and shutter type**: `GeoLocation.RtkFlag` (`drone-dji:RtkFlag` / `drone:RtkFlag`, with
  `hasRtkFlag()`) is now exposed whenever present (accuracy remains strictly gated by `RtkFlag == 50`);
  `ShutterType` (`drone-dji:ShutterType` / `drone:ShutterType`) exposes `"Mechanical"` / `"Electronic"`.
- **Pix4D `Camera:PerspectiveDistortion`** (`r1,r2,r3,t1,t2` mapped to `Distortion.K1,K2,K3,P1,P2`)
  as a fallback when `DewarpData` is absent.
- `FIELD_ID_GeoLocation_GPSImgDirection`, `FIELD_ID_GeoLocation_GPSImgDirectionRef`,
  `FIELD_ID_GeoLocation_GPSSpeed`, `FIELD_ID_GeoLocation_GPSSpeedRef`,
  `FIELD_ID_GeoLocation_GPSTrack`, `FIELD_ID_GeoLocation_GPSTrackRef`,
  `FIELD_ID_GeoLocation_RtkFlag`, and `FIELD_ID_ShutterType`.

### Fixed
- **Autel XMP-before-EXIF segment order**: when `Make` is empty during XMP parsing in a JPEG,
  detect Autel's `drone:` namespace attributes explicitly so it parses `drone:` instead of falling
  into `drone-dji:`.
- `ParseXMP::Parse(uint32_t)` now rejects leading `'+'` signs as well as `'-'`.
- `DewarpData` and `Camera:PerspectiveDistortion` now share a strict comma-separated list parser
  that rejects leading, doubled, and trailing commas, exits early on overflow tails, and verifies
  vector bounds before indexing.
- `GPSSpeed`, `GPSTrack`, and `GPSImgDirection` reject zero-denominator rationals (`10/0`, `0/0`)
  instead of returning `0.0`, and `FindGPSSpeedRef()` honors first-occurrence-wins for duplicate
  tag `0x000C`.
- PNG scanner skips compressed `iTXt` chunks during the initial scan so they do not consume
  metadata slots or CRC-read I/O.
- Documented `AccuracyXY` precedence: RTK fixed (`RtkFlag == 50`) always wins over EXIF
  `GPSHPositioningError` and `Camera:GPSXYAccuracy`; otherwise whichever of those two is parsed
  first wins (EXIF precedes XMP in TIFF, JPEG XL, PNG, and WebP).

### Changed
- Shared-library ABI version bumped from `2` to `3` (`TinyEXIF-3.dll` on Windows,
  `libTinyEXIF.so.3` on Linux, `libTinyEXIF.3.dylib` on macOS) due to new members in `EXIFInfo`
  and `EXIFInfo::Geolocation_t`.

## [1.3.0] - 2026-12-26

### Added
- **TIFF and BigTIFF files**, in either byte order: `parseFrom()` reads the
  first IFD, its Exif and GPS sub-IFDs and its XMP (tag 700) from anywhere in
  the file, without reading the image. The other pages and the generic SubIFDs
  are not read.
- **JPEG XL files**: `parseFrom()` reads the EXIF and XMP boxes of the
  container. Those compressed with Brotli go through an `EXIFDecompressor`, a
  function given by the caller, so the library gains no dependency. Without
  one, `FIELD_ID_CompressedEXIF` and `FIELD_ID_CompressedXMP` tell that they
  are there, and `parseFrom()` returns the new `PARSE_COMPRESSED_DATA` if there
  is nothing else. A codestream without a container, which can not hold
  metadata, returns the new `PARSE_BARE_CODESTREAM`.
- `EXIFSource`, an interface that reads at any position of a file, with a
  `parseFrom()` for it. `EXIFStream` only moves forward and remains JPEG only.
- `parseFromTIFFBlock()` for an EXIF block without the `"Exif\0\0"` in front, and
  `parseFromEXIFBox()` for the content of an Exif box or item (JPEG XL, HEIF,
  AVIF).
- `TinyEXIFtests` (`BUILD_TESTS`), run by CI along with the sample corpus, now
  on Windows and macOS too. `TestSamples.py` works on Windows.

### Changed
- `parseFrom()` succeeds on TIFF and JPEG XL files, for which it returned
  `PARSE_INVALID_JPEG`. A program that also passed it such files now gets their
  metadata, `Orientation` included: see the README before turning the pixels,
  as TIFF and JPEG XL decoders may have done it already.
- **All the `rdf:Description` elements of the XMP are read, in JPEG files too**;
  only the first one was. exiftool and other tools write one per namespace, so
  an image edited with them lost most of its XMP fields. A property found in
  several is taken from the first where its value is valid. `GCamera:MicroVideo` and
  `GCamera:MotionPhoto` are also recognized when stored as elements rather than
  attributes, as the same tools do. No sample had a result that changes; for
  `dji_phantom4_2.jpg` after an edit by exiftool, now a sample of its own:

  | Field | 1.2.1 | 1.3.0 |
  | --- | --- | --- |
  | `Calibration.FocalLength` | absent | 3666.67 |
  | `Calibration.OpticalCenterX`, `OpticalCenterY` | absent | 2736, 1824 |
  | `GeoLocation.RelativeAltitude` | absent | 61.07 |
  | `Distortion.DewarpFlag` | absent | 1 |
  | `GeoLocation.Altitude` | 706.247 (GPS IFD) | 706.25 (XMP) |
  | `GeoLocation.YawDegree` | -58.79999924 (MakerNote) | -58.8 (XMP) |

### Fixed
- **`BitsPerSample` and `SubjectArea` of existing JPEG files can change**, as SHORT
  values were looked for in the wrong place: up to two are stored in the IFD entry
  itself, and more at the offset it holds.
  - `BitsPerSample` with three or more values, one per channel, was half of that
    offset: a meaningless number, or 0. It is now the first value. Four samples
    change to 8, from 854, from 230 and, in two, from 0.
  - `SubjectArea` with two values, the center of the subject, was absent or read
    from an unrelated place. It now has both.

  The other fields hold a single value and only change in files that state, for
  one, more values than fit in the entry: the first of them was read from the
  offset itself. This holds for BYTE, LONG and FLOAT as well.

- A JPEG read from an `std::istream` that can not seek, as a pipe, was invalid if
  it had anything in front of the EXIF, as nearly all have, since skipping it
  took a seek. It is now skipped by reading it. As a result, a file cut inside a
  skipped segment, with no metadata before it, returns `PARSE_INVALID_JPEG` from
  a stream too, and not `PARSE_ABSENT_DATA`.
- `parseFromXMPSegmentXML()` with a null pointer and a length other than 0
  crashed; it now returns `PARSE_ABSENT_DATA`.
- An XMP packet in tag 700 of an EXIF block is read if its type is BYTE, the one the
  XMP specification asks for, as it already was if UNDEFINED. **In a JPEG with such
  a tag, which is rare, it is now the XMP read, and the XMP segment after it is
  not**: a field that is only in the segment is then absent.

### Security
- **CPU-exhaustion DoS via the attributes of an XMP element (CWE-407):** TinyXML2
  compares every attribute with all the previous ones of its element. The 64 KB of
  a JPEG segment take about 0.1 s; the larger packets that `parseFromXMPSegmentXML()`
  accepts, and that TIFF and JPEG XL files can hold, would take from half a minute
  to hours. A packet is now parsed only if it has at most 1 MiB, 65536 XML nodes,
  and 512 attributes in any element, which also bounds the memory. An XMP packet in
  tag 700 of a block given to `parseFromEXIFSegment()` is read only up to 64 KB, the
  most a JPEG segment can hold; a larger one is skipped.

The API and the ABI only gain functions, classes and enumerators: programs built
with 1.2.x work with the 1.3.0 shared library.

## [1.2.1] - 2026-11-05

### Fixed
- Multi-segment APP1 scans now skip redundant EXIF or XMP segments once each
  type has been parsed or attempted, preventing unbounded parsing loops on files
  with hundreds of stacked metadata segments.
- `SubjectArea` (EXIF 0x9214) component counts are now strictly bounded to 2..4
  coordinates per EXIF 2.32, rejecting unvalidated counts beyond the standard.

### Security
- **CPU-exhaustion DoS via repeated XMP parsing of EXIF tag 0x02bc (CWE-407):**
  An IFD carrying thousands of duplicate 0x02bc entries pointing to an embedded
  XMP packet caused a full tinyxml2 XML document parse for every entry (~1,365x
  amplification). An O(1) per-IFD duplicate tag filter now ensures
  first-occurrence-wins per IFD, so XMP metadata is parsed at most once in IFD0
  and once in the EXIF SubIFD of a segment, and never again once it succeeds.
  Reported by Ruben Arumugam Gunavathy (@ruben0315R).
  (GHSA-q9rg-x94g-mgvq)
- **Terminal escape and log injection in the demo and usage example (CWE-150, CWE-117):**
  Unsanitized string fields printed directly to stdout in `main.cpp` (`TinyEXIFdemo`)
  and the README example allowed crafted JPEGs to inject ANSI escape sequences,
  terminal bell (BEL), or newlines forging log records. The demo now escapes all
  control bytes, escape sequences, newlines, and non-ASCII characters as `\xNN`,
  and string fields are explicitly documented as untrusted file bytes. Reported by
  Ruben Arumugam Gunavathy (@ruben0315R). (GHSA-mvp9-qv42-59wc)
- **Advisory description enrichment (GHSA-jqj2-8c2j-gx82 / CVE-2026-38332):**
  Independent audit by Xiang Chen (@x14ngch3n) of embedded TinyEXIF <= 1.0.3
  verified three additional input-reachable memory-safety sites in <= 1.0.3 already
  hardened in 1.1.0: `parseString` additive 32-bit wraparound heap disclosure
  (`c1_make_wrap.jpg`), indexed `Fetch(double&, idx)` out-of-bounds read, and
  MakerNote read-before-check SIGSEGV. Regression fixtures added to `Samples/fuzz/`.
  Credited to Xiang Chen. (GHSA-q2rq-hcx2-q53x)

## [1.2.0] - 2026-10-01

### Added
- `MaxApertureValue` (EXIF 0x9205), the widest aperture of the lens, as an
  f-number like `ApertureValue`, with `FIELD_ID_MaxApertureValue`.
- DJI XMP flight speed (`drone-dji:FlightXSpeed`/`YSpeed`/`ZSpeed`) now fills
  `GeoLocation.SpeedX/Y/Z` when the DJI MakerNote has not, as on cameras that
  write no MakerNote speed (e.g. the Osmo 360). The MakerNote, being binary,
  still takes precedence.
- Multi-Picture Format (MPF, CIPA DC-007) index: `MPImages` lists the images a
  JPEG stores after its own, such as the preview of a panorama, the second view
  of a stereo (`.MPO`) image or an HDR gain map, with the type, flags, offset
  and length of each (`FIELD_ID_MPImages`). They are only located, never read;
  the README shows how to read one safely and parse it in turn. To reach the
  index, the scan no longer stops as soon as it has EXIF and XMP: it goes on to
  the image data, skipping any further EXIF or XMP segment as before.
- The README now documents every feature. That covers the input sources and
  return codes, and a reference of every field with the EXIF tag or XMP
  property it comes from. It also covers the presence API, MPF, the guarantees
  for untrusted files, building with CMake or vcpkg, and testing. The header
  comments of `ShutterSpeedValue`, an exposure time in seconds, and of
  `LensInfo.FStopMin`/`FStopMax`, the widest aperture at each end of the zoom
  range, described other values.

### Fixed
- Shared-library ABI identity now changes with the new `EXIFInfo` layout: ABI
  version 2 on Linux/macOS, and `TinyEXIF-2.dll` on Windows. Consumers must
  rebuild with the 1.2.0 header; old binaries must not load the new library.
- XMP flight speed fills each missing component individually, preserving a
  finite DJI MakerNote speed even when another component is absent or invalid.
- MPF entry byte counts must describe complete 16-byte entries; a truncated
  count is rejected rather than rounded down to an apparently valid index.
- The release workflow now runs the sample corpus for the tagged build before
  publishing the release.
- `BUILD_FUZZER=ON` now links the coverage runtime for the demo and shared
  library too, so the documented build works with the demo enabled.
- **A GPS receiver without a fix no longer yields a position.** Cameras write
  the position tags even then, usually all zeros, which placed the image at
  0°N 0°E. With `GPSStatus` `V` (measurement void) latitude, longitude and
  altitude are now left absent, as is the DJI XMP `AbsoluteAltitude` when
  `drone-dji:GpsStatus` is `Invalid`.
- A latitude, longitude or altitude of 0 with a south, west or below-sea-level
  reference read back as IEEE 754 `-0`, which prints as "-0".
- A DJI MakerNote was skipped entirely, speeds and camera angles included, in
  files whose EXIF was rewritten in Motorola byte order: DJI writes the
  MakerNote little-endian and editors copy it unchanged, so its byte order is
  now detected rather than taken from the TIFF header.
- **Big-endian CPUs could not parse EXIF at all.** The "Big-endian CPU
  support" of 1.0.3 (#14) combined the TIFF byte-order marker with the host's
  byte order, but `parse16()`/`parse32()` assemble values byte by byte and were
  already host-independent, so on a big-endian host both `II` and `MM` were
  inverted: `II` files failed with `PARSE_CORRUPT_DATA` and `MM` files decoded
  corrupted values. The marker now selects the file's byte order alone.
  Little-endian hosts are unaffected. A new CI job runs the full corpus on
  s390x under QEMU. Reported by @cinema-ONE. (#29)
- gcc 16 `-Wmaybe-uninitialized` warnings on the six fetch-into-temporary
  sites. Rather than initializing each temporary, they are gone: the new
  `EntryParser::FetchAs<T>()` fetches a value stored as one type into a member
  of another, and also replaces `FetchFloat()`. Builds with
  `TINYEXIF_NO_XMP_SUPPORT` no longer warn about the XMP-only string helpers.
  A new CI job compiles with gcc 16 `-Wall -Wextra -Werror` at every
  optimization level, with and without XMP. Reported by @heitbaum. (#30)
- XMP `tiff:XResolution` / `tiff:YResolution` are rationals (`"300/1"`), but
  were read with a parser that stopped at the slash, so `"144/2"` came back as
  144 instead of 72. They now go through the same rational parser as the other
  XMP numbers.
- XMP numbers followed by other text were read as the number they start with:
  `"12junk"` as 12 and the rational `"1e/2"` as 1/2. The `tiff:` integers, read
  by tinyxml2, also turned `"-1"` into 4294967295 and truncated an orientation
  beyond 16 bits. Every XMP number, the `tiff:` ones included, must now be the
  whole text, surrounding whitespace aside, or it is left absent.
- Parsing from memory, `parseFrom(data, length)`, refused a read ending exactly
  at the end of the buffer, so a file whose last segment runs to its end parsed
  differently than from a stream. The check also formed a pointer past the end
  of the buffer before comparing it, which is undefined behavior. Found by
  fuzzing the new MPF parser.
- `TestSamples.py --update` aborted on the corpus's own error samples, mistaking
  the demo's 253..255 exit codes for signal deaths.

### Security

Three privately reported advisories, all low severity: none is a memory-safety
issue, but each lets a crafted file put an invalid value into a parsed field.
Every floating point field is now guaranteed to be finite: a value that is not
leaves the field absent, so `HasField()` and the `hasXxx()` accessors report it
as such.

- Undefined behavior converting an out-of-range `ExposureIndex` to
  `ISOSpeedRatings`: a negative index now leaves `ISOSpeedRatings` absent and
  one above 65535 is clamped to 65535, as EXIF records ISO. The sanitizer job
  now enables `float-cast-overflow`, which gcc leaves out of
  `-fsanitize=undefined`. Reported by @ruben0315R, crediting @Magashwarahan
  for the variant discovery. (GHSA-jqfq-fwfw-xc8x)
- XMP rationals with a zero denominator (`"1/0"`, `"0/0"`) divided to inf or
  NaN, which read back as present through the `DBL_MAX` sentinels and pass any
  range check, as every comparison with NaN is false. The same values also
  came from the `"nan"`, `"inf"` and out-of-range literals that `strtod` and
  tinyxml2 accept, including in `DewarpData` and `tiff:X/YResolution`; every
  XMP number now goes through one parser that rejects all of them. Reported by
  Ruben Arumugam Gunavathy (@ruben0315R). (GHSA-rvfv-gvcj-m5f5)
- The APEX conversions of `ShutterSpeedValue` and `ApertureValue` overflowed to
  +inf for values far outside any camera's range, e.g. a shutter speed of
  `INT32_MIN`. Found in the same audit: a DJI MakerNote `FLOAT` is raw IEEE 754
  bits and could carry NaN or inf straight into the GeoLocation speed and
  orientation fields. Reported by Ruben Arumugam Gunavathy (@ruben0315R).
  (GHSA-pgrm-rwjh-553p)

## [1.1.0] - 2026-08-23

### Added
- `HasField()` / `GetFields()` API to tell an absent tag apart from one that is
  legitimately zero, with one `FieldID` enumerator per data field and
  `FieldName()` to print it. Purely additive: existing fields, sentinels
  (`DBL_MAX`, `UINT32_MAX`) and `hasXxx()` accessors are unchanged. (#15)
- `GPano_t` extended with the rest of the Google spherical-metadata field
  set: `PoseHeadingDegrees`, `ProjectionType`, the four cropped/full pano
  pixel dimensions, `CroppedAreaLeftPixels`, `CroppedAreaTopPixels`, and
  `isEquirectangular()`. Based on the approach in PR #27 by @simfeo,
  reimplemented here with the full field set and corpus fixtures.
- `GCamera:MotionPhoto` parsing into new `HasMotionPhoto`, `MotionPhotoLength`
  and `MotionPhotoMime` fields, kept separate from the pre-existing
  `MicroVideoOffset` since the two are not interchangeable; the container is
  only walked when the file actually declares one. Based on PR #27 by
  @simfeo, reworked as described.
- `TINYEXIF_VERSION_STRING` / `TINYEXIF_VERSION` macros, derived from the
  major/minor/patch macros, for downstream feature-gating.
- A libFuzzer target (`BUILD_FUZZER`, Clang-only), an ASan+UBSan CI job
  running the full `Samples/` corpus under sanitizers, and `SECURITY.md`
  documenting the disclosure process.
- `LICENSE.easyexif`, reproducing easyexif's BSD-2-Clause notice, with
  pointers from `LICENSE` and `README.md` noting that portions of this code
  derive from easyexif and remain additionally subject to it.
- `TestSamples.py` rewritten from an ad hoc script into a real pass/fail
  regression runner (with a subprocess timeout), now the CI gate for both
  the sanitizer job and this release's parser changes.

### Changed
- **`GPSAltitudeRef` sign handling — parsed values change for `ref` 1 or 3.**
  Some writers (e.g. DroneDeploy) emit an already-negative `GPSAltitude` and
  still set `AltitudeRef = 1`; the old code re-negated it, flipping the sign
  back to positive. The magnitude is now taken before negating, and
  `AltitudeRef == 3` (negative sea-level reference) is now handled at all —
  it was previously ignored. `AltitudeRef` 0 and 2 are untouched. Downstream
  consumers of `GeoLocation.Altitude` should check whether their inputs use
  refs 1 or 3.
- Version is now single-sourced from `TinyEXIF.h`; `CMakeLists.txt` reads it
  from the header's macros and fails the configure step if `vcpkg.json`'s
  `version-string` disagrees, fixing drift between the two (the header read
  1.0.3 while CMake/vcpkg.json read 1.0.4).

### Security

Published as security advisory
[GHSA-jqj2-8c2j-gx82](https://github.com/cdcseacave/TinyEXIF/security/advisories/GHSA-jqj2-8c2j-gx82)
(High), [CVE-2026-38332](https://nvd.nist.gov/vuln/detail/CVE-2026-38332).
Every issue below is reachable by handing the library a crafted JPEG, and
there is no workaround other than upgrading.

- Bounds-checked every attacker-controlled buffer read reachable through
  `EntryParser::Fetch`, `ParseTag()`, MakerNote parsing, and the EXIF
  segment offset walk, closing a reported crash in `Fetch(double&)`, which
  previously had no bounds check at all. Reported by
  [y1bit](https://github.com/y1bit), whose original input is now in the
  regression corpus as `Samples/fuzz/poc-y1bit-rational-oob.jpg`.
- Fixed an unbounded allocation from an attacker-controlled `SubjectArea`
  component count: a single crafted 12-byte IFD entry could drive a
  multi-gigabyte `std::vector::resize()` from a file a few dozen bytes
  long. Found by this project's own new fuzzer.
- Fixed a heap buffer overflow in `EntryParser::Fetch` methods reachable via
  a crafted `SubjectArea` length. (#25, fixes #24)
- Fixed an integer overflow in the `parseString` bounds check that could
  pass validation on an attacker-controlled offset near `UINT32_MAX`. (#26,
  fixes #16)

## [1.0.4] - 2025-11-17

### Added
- DJI lens-distortion parsing. (#21)
- `LICENSE` (MIT); source file headers and README updated to match.

### Changed
- CMake project modernized. (#23)

### Fixed
- Robust parsing when an IFD offset is missing.

## [1.0.3] - 2025-01-01

### Added
- Optional XMP support: the library builds without tinyxml2 when XMP
  parsing isn't needed. (#10)
- `std::istream`-based constructor. (#11)
- Google Camera motion-photo metadata support. (#12)
- `GPano:PosePitchDegrees` / `GPano:PoseRollDegrees` parsing. (#8)
- Big-endian CPU support. (#14; did not work, fixed in 1.2.0 by #29)

### Fixed
- MSVC++ UNICODE builds. (#9)
- Missing `<cstdint>` include. (#17)

## [1.0.2] - 2019-01-16

### Added
- XMP metadata support for Sentera, DJI, PARROT and senseFly cameras.
- XMP-stored-inside-EXIF parsing, GPS accuracy parsing, DJI MakerNote
  support and calibration-information extraction.
- Test images.

### Fixed
- Rational / signed-rational EXIF parsing.
- tinyxml2 namespace usage.

## [1.0.1] - 2017-12-09

### Added
- Generic input-stream interface, overridable for memory or file input.
- Fallback recovery of missing EXIF fields from XMP.

### Fixed
- Linux compile.

## [1.0.0] - 2017-11-17

Initial release, forked from easyexif.

### Added
- Projection-type parsing; `ExposureProgram`, `LightSource` and
  `SubjectArea` tags; `DigitalZoomRatio`; camera status and serial-number
  fields.
- CMake build support.
