# TinyEXIF: Tiny ISO-compliant C++ EXIF and XMP parsing library for JPEG, TIFF, JPEG XL, PNG and WebP

## Introduction

TinyEXIF is a tiny, lightweight C++11 library for parsing the metadata inside JPEG, TIFF, JPEG XL,
PNG and WebP files: EXIF, XMP, and the Multi-Picture Format index. EXIF parsing needs no third party
dependency; XMP parsing needs the [TinyXML2](https://github.com/leethomason/tinyxml2) library. To
use it, copy the two source files into your project, or build it with CMake, and pass the image file
to the `EXIFInfo` class. Besides the common camera metadata (make and model, resolution, timestamps,
exposure, lens and GPS), it reads drone, spherical panorama and motion photo metadata. It is easy
to extend with any missing EXIF or XMP field.

## Features

- **Formats**: JPEG, TIFF, BigTIFF, JPEG XL, PNG and WebP, told apart by their first bytes.
- **Inputs**: a `std::istream`, of which the image data is not read; a memory buffer; your own
  `EXIFStream` or `EXIFSource` implementation; or a lone EXIF or XMP block, such as a HEIF or AVIF
  decoder returns.
- **Compressed metadata**: the Brotli boxes of JPEG XL, through a decoder of your choice.
- **EXIF**: image, camera, exposure, lens and GPS tags from IFD0, the Exif IFD and the GPS IFD, in
  either byte order, on little- and big-endian CPUs alike.
- **XMP** (optional): the `tiff:` image fields; DJI and Autel drone metadata (altitude, gimbal
  angles, flight speed, RTK state and accuracy, shutter type, lens distortion, and the camera
  calibration of DJI); senseFly, Sentera and Parrot camera angles; Pix4D accuracy and lens distortion
  (`Camera:`); Google spherical panoramas (`GPano:`) and motion photos (`GCamera:`). XMP stored inside
  the EXIF block is read too.
- **DJI MakerNote**: flight speed and camera angles, in whichever byte order the file stores them.
- **Multi-Picture Format (MPF)**: locates the images stored after the main one, such as the preview
  of a panorama, the second view of a stereo image, or an HDR gain map.
- **Presence API**: tells a tag that is absent apart from one that is legitimately zero.
- **Built for untrusted files**: every read is bounds checked, malformed values are left absent,
  every floating point field is finite, and the parser is fuzzed and tested under sanitizers.

## Usage example

```cpp
#include "TinyEXIF.h"
#include <iostream> // std::cout
#include <fstream>  // std::ifstream
#include <vector>   // std::vector

// Helper to safely print untrusted metadata strings (prevents ANSI escape / log injection)
static void PrintEscaped(std::ostream& os, const std::string& val) {
	for (unsigned char c : val) {
		if (c >= 0x20 && c <= 0x7e && c != '\\')
			os << (char)c;
		else {
			const char* const hex = "0123456789abcdef";
			os << "\\x" << hex[c >> 4] << hex[c & 0x0f];
		}
	}
}

int main(int argc, const char** argv) {
	if (argc != 2) {
		std::cout << "Usage: TinyEXIF <image_file>" << std::endl;
		return -1;
	}

	// open a stream to read just the necessary parts of the image file
	std::ifstream istream(argv[1], std::ifstream::binary);

	// parse image EXIF and XMP metadata
	TinyEXIF::EXIFInfo imageEXIF(istream);
	if (imageEXIF.Fields) {
		std::cout << "Image Description ";
		PrintEscaped(std::cout, imageEXIF.ImageDescription);
		std::cout << "\nImage Resolution " << imageEXIF.ImageWidth << "x" << imageEXIF.ImageHeight << " pixels\nCamera Model ";
		PrintEscaped(std::cout, imageEXIF.Make);
		std::cout << " - ";
		PrintEscaped(std::cout, imageEXIF.Model);
		std::cout << "\nFocal Length " << imageEXIF.FocalLength << " mm" << std::endl;
	}
	return 0;
}
```

See `main.cpp` for a demo that prints every field.

## Reading an image

The first bytes of the file tell its format, whatever its name:

| Format | Read | Not read |
| --- | --- | --- |
| JPEG | the EXIF and XMP segments, the MPF index | extended XMP; the images listed by the index |
| TIFF, BigTIFF | the first IFD, its Exif and GPS IFDs, its XMP | the other pages, the generic SubIFDs |
| JPEG XL container | the EXIF and XMP boxes, compressed ones [with your decoder](#jpeg-xl) | the other boxes |
| JPEG XL bare codestream | nothing, as it can hold no metadata | |
| PNG | the `eXIf` chunk, and the `iTXt` one that holds the XMP | a compressed XMP, the other text chunks |
| WebP | the `EXIF` and `XMP ` chunks | the other chunks |
| HEIF, AVIF | nothing from the file; the [blocks a decoder extracts](#metadata-blocks) are | the container |

`EXIFInfo` parses from its constructor, or from `parseFrom()` on an existing object, which also
returns how it went:

```cpp
	// from a stream opened in binary mode: the image data is not read
	std::ifstream file(path, std::ios::binary);
	TinyEXIF::EXIFInfo fromFile(file);

	// from memory
	TinyEXIF::EXIFInfo fromMemory(data, length);

	// reusing an object; parseFrom() clears what it held before
	TinyEXIF::EXIFInfo info;
	if (info.parseFrom(data, length) == TinyEXIF::PARSE_SUCCESS)
		std::cout << "EXIF " << ((info.Fields & TinyEXIF::FIELD_EXIF) ? "found" : "missing") << "\n";
```

A stream that can not seek, such as a pipe, is good enough for a JPEG; the other formats need one
that can. `Fields` tells which metadata was found: `FIELD_EXIF`, `FIELD_XMP`, or both (`FIELD_ALL`).

| Return code | Meaning |
| --- | --- |
| `PARSE_SUCCESS` | EXIF and/or XMP were found and parsed |
| `PARSE_INVALID_JPEG` | not a JPEG, TIFF, JPEG XL, PNG or WebP, or a JPEG with a broken segment before any metadata |
| `PARSE_UNKNOWN_BYTEALIGN` | the EXIF byte-order marker is neither `II` nor `MM` |
| `PARSE_ABSENT_DATA` | the file holds no EXIF and no XMP |
| `PARSE_CORRUPT_DATA` | EXIF or XMP was found but is corrupt |
| `PARSE_COMPRESSED_DATA` | the metadata of a JPEG XL is compressed, and no function to decompress it was given |
| `PARSE_BARE_CODESTREAM` | a JPEG XL codestream without a container, which has no place for metadata |

### JPEG

Once a segment was parsed, an error in a later one still returns `PARSE_SUCCESS` with what was
found, and a malformed MPF index only leaves `MPImages` empty.

The scan reads the APP1 EXIF and XMP segments and the APP2 MPF index, up to the image data, and
skips the others. Once it has found an EXIF and an XMP segment, any further one is skipped too.

### TIFF

In a TIFF the EXIF tags are those of the file itself. The first IFD is read, with its Exif and GPS
sub-IFDs and its XMP (tag 700), wherever they are in the file, and nothing of the image. The other
pages of a multi-page file and the generic SubIFDs (tag 330) are not. BigTIFF, with its 64-bit
offsets, works the same.
`ImageWidth` and `ImageHeight` fall back to the size of the image (tags 0x0100 and 0x0101), unless
the first IFD only holds a reduced version of it. Raw formats that are TIFF files, such as DNG,
follow the same rules.

### JPEG XL

The EXIF and XMP boxes of the container are read, before or after the image; of several, the first
that can be parsed. They can be compressed with Brotli, and `cjxl` compresses them by default.
TinyEXIF does not include a decoder, so pass `parseFrom()` a function that calls yours, an
`EXIFDecompressor`. This one is for libbrotlidec:

```cpp
#include <brotli/decode.h>

static bool DecompressBrotli(const uint8_t* data, size_t length, std::vector<uint8_t>& output, size_t maxLength, void*) {
	BrotliDecoderState* const state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	if (state == NULL)
		return false;
	uint8_t chunk[16384];
	BrotliDecoderResult result;
	do {
		uint8_t* next = chunk;
		size_t available = sizeof(chunk);
		result = BrotliDecoderDecompressStream(state, &length, &data, &available, &next, NULL);
		output.insert(output.end(), chunk, next);
	} while (result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT && output.size() <= maxLength);
	BrotliDecoderDestroyInstance(state);
	return result == BROTLI_DECODER_RESULT_SUCCESS && output.size() <= maxLength;
}

	// the last argument is passed on to the function
	info.parseFrom(file, DecompressBrotli, NULL);
```

The function is called from inside `parseFrom()`, on the same thread, once for each compressed box
that is tried. `data` is only valid during the call, and `output`, empty at first, belongs to the
library. `maxLength` is at most 16 MiB for EXIF and 1 MiB for XMP, which all the XMP boxes of a file
share; stop there, as a small box can expand to gigabytes. An exception it throws reaches the caller
of `parseFrom()`, with nothing leaked and the object only partly filled. If you parse files in
parallel with one function, it must be thread-safe.

Without it, compressed metadata is never dropped silently: `parseFrom()` returns
`PARSE_COMPRESSED_DATA` if there is no other, and in any case `HasField()` reports
`FIELD_ID_CompressedEXIF` and `FIELD_ID_CompressedXMP`, which stand for metadata that was not parsed
rather than for a field.

### PNG and WebP

The EXIF and XMP chunks are read, before or after the image; of several, the first that can be
parsed. In a PNG a metadata chunk whose CRC is wrong is taken as corrupt, and an XMP stored compressed
is ignored: `parseFrom()` returns `PARSE_ABSENT_DATA` if there is nothing else. The EXIF that some
tools store as hexadecimal text (`Raw profile type exif`) is not read.

### HEIF and AVIF

These containers are not read: `parseFrom()` returns `PARSE_INVALID_JPEG`. Extract the EXIF and XMP
items with your decoder, e.g. libheif, and give them to `parseFromEXIFBox()` and
`parseFromXMPSegmentXML()`; see [Metadata blocks](#metadata-blocks).

### EXIF and XMP together

All the `rdf:Description` elements of an XMP packet are read. A property found in several is taken
from the first where its value is valid.

In a JPEG the EXIF and the XMP are parsed in the order of the segments; in the other formats the EXIF
is first, wherever they are in the file. Where both carry a value for the same field, the one parsed
last wins, with these exceptions:

- the XMP `tiff:` fields only fill in a missing value;
- the drone flight speed from XMP does too, and the binary MakerNote of DJI overrides it;
- `AccuracyXY` is that of an RTK fixed solution if there is one, or else the first parsed of the EXIF
  `GPSHPositioningError` and the XMP `Camera:GPSXYAccuracy`.

Only one XMP packet is read. If the EXIF block of a JPEG holds one (tag 700, of type BYTE or
UNDEFINED), the XMP segment after it is not read; in a JPEG XL, a PNG or a WebP, neither are the XMP
boxes or chunks.

### Orientation

`Orientation` is reported as stored, for every format. Whether the pixels still have to be turned
depends on the format and on the decoder:

| Format | Turn the pixels? |
| --- | --- |
| JPEG | yes: most decoders leave it to you |
| TIFF | check your decoder: many apply the tag themselves |
| PNG, WebP | yes: most decoders leave it to you |
| JPEG XL | no: the decoder applies the orientation of the codestream, and the tag must be ignored |
| HEIF, AVIF | no: the decoder applies the rotation of the container, and the tag must be ignored |

### Other sources

To read a JPEG from anything else, implement `EXIFStream`:

```cpp
class MyStream : public TinyEXIF::EXIFStream {
public:
	bool IsValid() const override;                             // can the stream be read at all?
	const uint8_t* GetBuffer(unsigned desiredLength) override; // the next desiredLength bytes, or NULL if fewer remain;
	                                                           // the pointer must stay valid until the next call
	bool SkipBuffer(unsigned desiredLength) override;          // skip desiredLength bytes; false if fewer remain
};
```

To read any of the formats, implement `EXIFSource`, which reads at any position. For example, from a
memory-mapped file, which can be larger than the 4 GB `parseFrom(data, length)` takes:

```cpp
class MappedFile : public TinyEXIF::EXIFSource {
public:
	MappedFile(const uint8_t* begin, uint64_t size) : begin(begin), size(size) {}
	uint64_t GetSize() const override {
		return size;
	}
	// copy length bytes at offset, always inside the size above; false if it fails
	bool Read(uint64_t offset, uint8_t* data, unsigned length) override {
		std::copy(begin + offset, begin + offset + length, data);
		return true;
	}
private:
	const uint8_t* const begin;
	const uint64_t size;
};

	MappedFile source(mapping, mappingSize);
	info.parseFrom(source); // or, for JPEG XL, parseFrom(source, DecompressBrotli, NULL)
```

### Metadata blocks

If you already have the metadata without the file around it, use:

| Function | The blob starts with |
| --- | --- |
| `parseFromEXIFSegment()` | `"Exif\0\0"`, then the TIFF header |
| `parseFromTIFFBlock()` | the TIFF header, `"II"` or `"MM"` |
| `parseFromEXIFBox()` | the 4-byte offset of the TIFF header, as in the Exif box of JPEG XL and the Exif item of HEIF and AVIF |
| `parseFromXMPSegment()` | `"http://ns.adobe.com/xap/1.0/\0"` |
| `parseFromXMPSegmentXML()` | the XML packet itself |

They add to what the object already holds, so call `clear()` first for a fresh result, and parse
the EXIF before the XMP, as the drone tags to read depend on the camera maker. Their return
code tells what was found; `Fields` is only complete after `parseFrom()`.

```cpp
	// the EXIF block a decoder returns without "Exif\0\0", as libpng does
	info.clear();
	if (info.parseFromTIFFBlock(block, blockLength) == TinyEXIF::PARSE_SUCCESS)
		std::cout << "focal length " << info.FocalLength << " mm\n";
```

With libheif, for HEIF and AVIF:

```cpp
#include <libheif/heif.h>

static void ParseHEIF(const heif_image_handle* handle, TinyEXIF::EXIFInfo& info) {
	std::vector<heif_item_id> ids(heif_image_handle_get_number_of_metadata_blocks(handle, NULL));
	heif_image_handle_get_list_of_metadata_block_IDs(handle, NULL, ids.data(), (int)ids.size());
	info.clear();
	for (int pass = 0; pass < 2; ++pass) { // the EXIF, then the XMP
		for (heif_item_id id: ids) {
			const std::string type(heif_image_handle_get_metadata_type(handle, id));
			const std::string content(heif_image_handle_get_metadata_content_type(handle, id));
			if (pass == 0 ? type != "Exif" : content != "application/rdf+xml")
				continue;
			std::vector<uint8_t> data(heif_image_handle_get_metadata_size(handle, id));
			if (heif_image_handle_get_metadata(handle, id, data.data()).code != heif_error_Ok)
				continue;
			if (pass == 0)
				info.parseFromEXIFBox(data.data(), (unsigned)data.size());
			else
				info.parseFromXMPSegmentXML((const char*)data.data(), (unsigned)data.size());
		}
	}
}
```

## Supported metadata

The fields are the same for every format. Each field below is a member of `EXIFInfo`; nested ones
belong to the struct named in the heading.
EXIF tags are given with their number in the IFD that holds them. An XMP column lists the
properties that fill the same field.

### Image and camera

| Field | EXIF | XMP |
| --- | --- | --- |
| `ImageWidth`, `ImageHeight` | PixelXDimension, PixelYDimension (0xA002, 0xA003) | `tiff:ImageWidth`, `tiff:ImageHeight` or `tiff:ImageLength` |
| `RelatedImageWidth`, `RelatedImageHeight` | RelatedImageWidth, RelatedImageLength (0x1001, 0x1002) | |
| `ImageDescription` | ImageDescription (0x010E) | |
| `Make`, `Model` | Make, Model (0x010F, 0x0110) | |
| `SerialNumber` | BodySerialNumber (0xA431) | |
| `Orientation` | Orientation (0x0112) | `tiff:Orientation` |
| `XResolution`, `YResolution`, `ResolutionUnit` | 0x011A, 0x011B, 0x0128 | `tiff:XResolution`, `tiff:YResolution`, `tiff:ResolutionUnit` |
| `BitsPerSample` | BitsPerSample (0x0102), of the first channel | |
| `Software` | Software (0x0131) | |
| `DateTime` | DateTime (0x0132), when the file was last changed | |
| `DateTimeOriginal`, `DateTimeDigitized`, `SubSecTimeOriginal` | 0x9003, 0x9004, 0x9291 | |
| `Copyright` | Copyright (0x8298) | |
| `ShutterType` | | `drone-dji:ShutterType`, e.g. `"Mechanical"` or `"Electronic"` |

### Exposure

| Field | EXIF |
| --- | --- |
| `ExposureTime` | ExposureTime (0x829A), in seconds |
| `FNumber` | FNumber (0x829D) |
| `ExposureProgram` | ExposureProgram (0x8822) |
| `ISOSpeedRatings` | ISOSpeedRatings (0x8827), or ExposureIndex (0xA215) clamped to 65535 |
| `ShutterSpeedValue` | ShutterSpeedValue (0x9201), converted from APEX to an exposure time in seconds |
| `ApertureValue` | ApertureValue (0x9202), converted from APEX to an f-number |
| `MaxApertureValue` | MaxApertureValue (0x9205), the widest aperture of the lens, converted from APEX to an f-number |
| `BrightnessValue` | BrightnessValue (0x9203), in APEX |
| `ExposureBiasValue` | ExposureBiasValue (0x9204), in EV |
| `SubjectDistance` | SubjectDistance (0x9206), in meters |
| `MeteringMode`, `LightSource`, `Flash` | 0x9207, 0x9208, 0x9209 |
| `FocalLength` | FocalLength (0x920A), in millimeters |
| `SubjectArea` | SubjectArea (0x9214), 2 to 4 values |

### Lens (`LensInfo`)

| Field | EXIF |
| --- | --- |
| `FocalLengthMin`, `FocalLengthMax`, `FStopMin`, `FStopMax` | LensSpecification (0xA432): the focal length range, and the widest f-number at each end of it |
| `DigitalZoomRatio` | DigitalZoomRatio (0xA404) |
| `FocalLengthIn35mm` | FocalLengthIn35mmFilm (0xA405) |
| `FocalPlaneXResolution`, `FocalPlaneYResolution`, `FocalPlaneResolutionUnit` | 0xA20E, 0xA20F, 0xA210 |
| `Make`, `Model` | LensMake, LensModel (0xA433, 0xA434) |

### GPS and flight (`GeoLocation`)

| Field | EXIF | XMP |
| --- | --- | --- |
| `Latitude`, `Longitude` | GPS tags 1 to 4, as signed decimal degrees; `LatComponents` and `LonComponents` keep the degrees, minutes, seconds and hemisphere | |
| `Altitude`, `AltitudeRef` | GPS tags 5 and 6, in meters, negative below sea level | `drone-dji:AbsoluteAltitude` |
| `RelativeAltitude` | | `drone-dji:RelativeAltitude`, Parrot `Camera:AboveGroundAltitude` |
| `GPSTimeStamp` | GPS tag 7, as `"h m s"` in UTC | |
| `GPSDOP` | GPS tag 11 | |
| `GPSMapDatum` | GPS tag 18 | |
| `GPSDateStamp` | GPS tag 29, as `"YYYY:MM:DD"` | |
| `GPSDifferential` | GPS tag 30 | |
| `GPSImgDirection`, `GPSImgDirectionRef` | GPS tags 17 and 16: where the camera points, in degrees from 0 to 360, relative to true (`'T'`) or magnetic (`'M'`) north | |
| `GPSTrack`, `GPSTrackRef` | GPS tags 15 and 14: where the receiver moves, the same way | |
| `GPSSpeed`, `GPSSpeedRef` | GPS tags 13 and 12, converted to m/s; the reference is the unit in the file: `'K'` for km/h, also if missing, `'M'` for mph, `'N'` for knots | |
| `RollDegree`, `PitchDegree`, `YawDegree` | DJI MakerNote camera angles | `drone-dji:GimbalRollDegree`, `GimbalPitchDegree`, `GimbalYawDegree`; senseFly, Sentera and Parrot `Camera:Roll`, `Pitch`, `Yaw`, or Parrot `drone-parrot:CameraRollDegree`, `CameraPitchDegree`, `CameraYawDegree` |
| `SpeedX`, `SpeedY`, `SpeedZ` | DJI MakerNote flight speed, in m/s | `drone-dji:FlightXSpeed`, `FlightYSpeed`, `FlightZSpeed` |
| `RtkFlag` | | `drone-dji:RtkFlag`: 0 no position, 16 single point, 34 float solution, 50 fixed solution |
| `AccuracyXY` | GPSHPositioningError (GPS tag 31), in meters | `drone-dji:RtkStdLat` and `RtkStdLon`, combined, if `RtkFlag` is 50; `Camera:GPSXYAccuracy` |
| `AccuracyZ` | | `drone-dji:RtkStdHgt`, if `RtkFlag` is 50; `Camera:GPSZAccuracy` |

Autel drones write the `drone-dji:` properties under the prefix `drone:`, here and in the other
tables; they are read the same, except for the camera calibration. This is done when `Make` is
`Autel Robotics` or `Autel`, or still unknown because the XMP comes first.

An accuracy is always positive, and 0 when unknown. `hasAccuracy()` wants both; when the horizontal
one is enough, as EXIF has no other, test `HasField(FIELD_ID_GeoLocation_AccuracyXY)`:

```cpp
	const TinyEXIF::EXIFInfo::Geolocation_t& geo = info.GeoLocation;
	if (geo.hasLatLon() && info.HasField(TinyEXIF::FIELD_ID_GeoLocation_AccuracyXY))
		std::cout << geo.Latitude << " " << geo.Longitude << " within " << geo.AccuracyXY << " m"
			<< (geo.RtkFlag == 50 ? " (RTK fixed)" : "") << "\n";
	if (geo.hasImgDirection())
		std::cout << "heading " << geo.GPSImgDirection << " degrees\n";
```

A GPS receiver without a fix still writes the position tags, usually all zeros. When `GPSStatus`
(GPS tag 9) is `V`, the measurement is void, so latitude, longitude and altitude are left absent
rather than placing the image at 0°N 0°E. The DJI `AbsoluteAltitude` is likewise absent when
`drone-dji:GpsStatus` is `Invalid`. The pitch of senseFly, Sentera and Parrot cameras is converted
to the DJI convention, where -90 looks straight down.

### Camera calibration and lens distortion (`Calibration`, `Distortion`)

These come from DJI XMP, which is read when `Make` is `DJI` or the XMP is about `"DJI Meta Data"`; the
distortion, also from Autel and Pix4D.

| Field | XMP |
| --- | --- |
| `Calibration.FocalLength`, `OpticalCenterX`, `OpticalCenterY` | `drone-dji:CalibratedFocalLength`, `CalibratedOpticalCenterX`, `CalibratedOpticalCenterY`, in pixels |
| `Distortion.DewarpFlag` | `drone-dji:DewarpFlag`: 0 for a raw, distorted image; 1 once undistorted |
| `Distortion.K1`, `K2`, `P1`, `P2`, `K3` | `drone-dji:DewarpData`, `"date;Fx,Fy,Cx,Cy,K1,K2,P1,P2,K3"`; without it, Pix4D `Camera:PerspectiveDistortion`, `"K1,K2,K3,P1,P2"` |

### Spherical panoramas (`GPano`)

From the Google [spherical metadata](https://developers.google.com/streetview/spherical-metadata) XMP.

| Field | XMP |
| --- | --- |
| `ProjectionType` | `GPano:ProjectionType`, as written; `isEquirectangular()` tests it. The numeric `EXIFInfo::ProjectionType` is derived from it: 1 for perspective, 2 for equirectangular |
| `PoseHeadingDegrees`, `PosePitchDegrees`, `PoseRollDegrees` | `GPano:PoseHeadingDegrees`, `PosePitchDegrees`, `PoseRollDegrees` |
| `CroppedAreaImageWidthPixels`, `CroppedAreaImageHeightPixels` | `GPano:CroppedAreaImageWidthPixels`, `CroppedAreaImageHeightPixels` |
| `FullPanoWidthPixels`, `FullPanoHeightPixels` | `GPano:FullPanoWidthPixels`, `FullPanoHeightPixels` |
| `CroppedAreaLeftPixels`, `CroppedAreaTopPixels` | `GPano:CroppedAreaLeftPixels`, `CroppedAreaTopPixels` |

### Motion photos (`MicroVideo`)

From the Google Camera XMP of photos that carry a short video after the image.

| Field | XMP |
| --- | --- |
| `HasMicroVideo`, `MicroVideoVersion`, `MicroVideoOffset` | `GCamera:MicroVideo`, `MicroVideoVersion`, `MicroVideoOffset`: the legacy format, with the video's offset from the end of the file |
| `HasMotionPhoto`, `MotionPhotoLength`, `MotionPhotoMime` | `GCamera:MotionPhoto`, and the length and mime type of the first video item in its `Container:Directory` |

### Embedded images (`MPImages`)

The images listed by the Multi-Picture Format index; see
[Images stored after the main one](#images-stored-after-the-main-one).

## Absent tags vs tags that are legitimately zero

All data fields are zero-initialised, so a value of `0` on its own does not say whether the tag
was missing from the file or whether the camera really wrote a `0`. `HasField()` answers that,
and `GetFields()` lists everything that was found:

```cpp
	TinyEXIF::EXIFInfo imageEXIF(istream);

	// ISOSpeedRatings == 0 alone is ambiguous, this is not
	if (imageEXIF.HasField(TinyEXIF::FIELD_ID_ISOSpeedRatings))
		std::cout << "ISO " << imageEXIF.ISOSpeedRatings << "\n";
	else
		std::cout << "ISO not recorded by the camera\n";

	// list every tag that was present
	for (TinyEXIF::FieldID id: imageEXIF.GetFields())
		std::cout << TinyEXIF::FieldName(id) << "\n";
```

There is one `FieldID` enumerator per data field, named `FIELD_ID_` followed by the path of the
member it fills, e.g. `FIELD_ID_GeoLocation_Altitude` for `GeoLocation.Altitude`; `FieldName()`
returns that path as a string. A field counts as present when the tag carrying it was parsed
successfully, from EXIF or from XMP; a tag that is present but malformed does not count.
That includes any floating point value that is NaN or infinite, or converts to one, so every
floating point field holds a finite number or is absent.

Some fields also have a sentinel value to tell: several start
out as `DBL_MAX` or `UINT32_MAX` rather than 0, and these accessors test for them, or for 0:
`GeoLocation.hasLatLon()`, `hasAltitude()`, `hasRelativeAltitude()`, `hasOrientation()`,
`hasSpeed()`, `hasAccuracy()`, `hasImgDirection()`, `hasTrack()`, `hasGPSSpeed()`, `hasRtkFlag()`;
`Calibration.hasCalibration()`; `Distortion.hasDewarpFlag()`,
`hasDistortion()`; and `GPano.hasPoseHeadingDegrees()` and the other `GPano.hasXxx()`.

Run the demo with `TinyEXIFdemo <image_file> --fields` to print the list for a file.

## Images stored after the main one

A JPEG can carry more images after its own, listed by a Multi-Picture Format (MPF, CIPA DC-007)
index: the preview of a large panorama, the second view of a stereo (`.MPO`) image, an HDR gain
map. `MPImages` lists them in the index order, with the type, offset and length of each.
The first entry is normally the image itself. TinyEXIF only locates them and never reads them,
so their `Offset` and `Length` come straight from the file and must be checked against its
size before use:

```cpp
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const uint64_t fileSize = (uint64_t)file.tellg();
	file.seekg(0);
	TinyEXIF::EXIFInfo imageEXIF(file);
	for (const TinyEXIF::EXIFInfo::MPImage_t& image: imageEXIF.MPImages) {
		if (!image.isLargeThumbnail() || image.Offset > fileSize || image.Length > fileSize - image.Offset)
			continue;
		std::vector<uint8_t> preview(image.Length);
		file.clear();
		file.seekg((std::streamoff)image.Offset);
		if (file.read((char*)preview.data(), preview.size())) {
			// a complete JPEG, which may carry metadata of its own
			TinyEXIF::EXIFInfo previewEXIF(preview.data(), image.Length);
		}
	}
```

| `MPImage_t` member | Meaning |
| --- | --- |
| `Type` | MP type code: 0x010001 to 0x010005 a large thumbnail (preview), 0x020001 a panorama frame, 0x020002 one view of a stereo image, 0x020003 a multi-angle view, 0x030000 the primary image, 0x040000 an original preservation image, 0x050000 a gain map |
| `Flags` | 4: representative image, 8: dependent child image, 16: dependent parent image |
| `Format` | 0: JPEG, the only format defined |
| `Offset`, `Length` | where the image starts, in bytes from the start of the JPEG, and its size |

## Untrusted files

TinyEXIF is written to parse files that it did not create:

- Every offset and length read from the file is checked against the buffer before use, in 64-bit
  arithmetic where adding them could wrap, and no allocation is sized by the file beyond what it
  actually contains.
- A malformed value is left absent rather than guessed: every floating point field is finite, an
  XMP number must be the whole property text, and a value out of its field's range is dropped,
  or clamped where `TinyEXIF.h` says so (ISO, and XMP integers beyond 32 bits).
- String fields contain raw bytes parsed directly from the file (with only NULs and trailing spaces
  stripped in EXIF ASCII fields) and are never silently altered. Callers writing them to terminals
  or line-oriented logs should escape control characters, escape sequences, and newlines to prevent
  ANSI escape injection (CWE-150) or log forging (CWE-117); `main.cpp` demonstrates safe escaping.
- The memory and the time a file can take are bounded by these limits, all far from what cameras
  write; what is over them is not read:

  | Limit | Value |
  | --- | --- |
  | TIFF: tags in an IFD | 4096 |
  | TIFF: size of a tag, and of the MakerNote | 64 KiB, 1 MiB |
  | EXIF of a TIFF, JPEG XL (decompressed), PNG or WebP | 16 MiB |
  | JPEG XL, PNG, WebP: boxes or chunks looked at; those with EXIF and with XMP tried | 65536; 8 of each |
  | XMP packet, or all those tried of a JPEG XL, PNG or WebP together | 1 MiB |
  | XMP packet: XML nodes, and attributes of an element | 65536, 512 |
  | XMP inside the EXIF block of any format but TIFF, or a block you pass | 64 KiB |

  The last limits are there because TinyXML2 takes a time quadratic in the attributes of an element,
  and memory many times the size of the packet; within them the worst packet known takes a fraction
  of a second and a few tens of MB.
- The work is bounded in every other respect too: duplicate tags within each IFD are filtered in
  $O(1)$ (first occurrence wins), so XMP is parsed at most twice per EXIF block and never again once
  it succeeds, and multi-segment scans skip redundant metadata segments without re-parsing.
- A crafted regression corpus under `Samples/fuzz/` pins each of these, and CI runs the whole corpus
  under AddressSanitizer and UndefinedBehaviorSanitizer, on a big-endian CPU, and with gcc warnings
  as errors. A libFuzzer harness is in `fuzz/`.

See [SECURITY.md](SECURITY.md) to report a vulnerability.

## Building

**As source files.** Add `TinyEXIF.h` and `TinyEXIF.cpp` to your project; they need C++11. Link
TinyXML2, or define `TINYEXIF_NO_XMP_SUPPORT` to build without XMP support and without the
dependency; EXIF and MPF parsing are unaffected.

**With CMake** (3.15 or later), which always builds with TinyXML2, found through
`find_package(tinyxml2 CONFIG)`:

```sh
cmake -S . -B build -DBUILD_SHARED_LIBS=OFF
cmake --build build
cmake --install build
```

| Option | Default | Effect |
| --- | --- | --- |
| `BUILD_SHARED_LIBS` | `ON` | build a shared rather than a static library |
| `BUILD_DEMO` | `ON` | build the `TinyEXIFdemo` program |
| `BUILD_TESTS` | `OFF` | build the `TinyEXIFtests` program |
| `LINK_CRT_STATIC_LIBS` | `OFF` | with MSVC, link the static C runtime |
| `BUILD_FUZZER` | `OFF` | build the libFuzzer harness, Clang only; see [fuzz/README.md](fuzz/README.md) |

With [vcpkg](https://vcpkg.io), which provides TinyXML2, set `VCPKG_ROOT` and use the preset:
`cmake --preset vcpkg`, then `cmake --build --preset vcpkg`.

An installed TinyEXIF is found by CMake as a package:

```cmake
find_package(TinyEXIF CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE TinyEXIF::TinyEXIF)
```

On Windows, a program using TinyEXIF as a DLL needs `TINYEXIF_IMPORT` defined, which the CMake
target does for you.

**Version.** `TINYEXIF_VERSION_STRING` (`"1.4.0"`) and `TINYEXIF_VERSION`
(major × 10000 + minor × 100 + patch, so `10400`) tell which features are available:

```cpp
	#if TINYEXIF_VERSION >= 10400
	// parseFrom() reads PNG and WebP files; HasField() needs 10100, MPImages 10200, and
	// TIFF and JPEG XL files 10300
	#endif
```

**Binary compatibility.** The shared library has ABI version 3 (`libTinyEXIF.so.3` on Linux,
`libTinyEXIF.3.dylib` on macOS, `TinyEXIF-3.dll` with MSVC on Windows). Programs built with the
header of an earlier version must be rebuilt, as `EXIFInfo` has a different layout.

## Testing

`TestSamples.py` runs the demo on every sample under `Samples/` and compares its output with the
checked-in `.expected` baseline next to each one:

```sh
python3 TestSamples.py --binary build/TinyEXIFdemo
```

`--update` rewrites the baselines, for a change that is meant to alter the output. The crafted
samples under `Samples/fuzz/` are generated by `Samples/fuzz/make_samples.py`, which documents what
each one pins.

`TinyEXIFtests`, built with `-DBUILD_TESTS=ON`, covers what the demo does not reach: the other
inputs, the decompression function, and every truncation and many corruptions of files it generates.
Its `--mutate COUNT [file...]` parses random corruptions of them and of the given files, the same on
every platform, and `--pipe file...` compares each JPEG read from a pipe with the same read from memory.

## License

MIT [License](https://github.com/cdcseacave/TinyEXIF/blob/master/LICENSE)

Copyright (c) 2025 cdcseacave

## Acknowledgments

Forked from [easyexif](https://github.com/mayanklahiri/easyexif) library (2013 version) of Mayank Lahiri (<mlahiri@gmail.com>); see [LICENSE.easyexif](https://github.com/cdcseacave/TinyEXIF/blob/master/LICENSE.easyexif) for its terms.
