#!/usr/bin/env python3
"""Generator for the crafted regression samples in Samples/fuzz/.

These are not real photos: each one is a minimal JPEG whose APP1 EXIF and/or
XMP segments, and APP2 MPF index, are built to pin one specific parser
behavior, or a minimal TIFF, BigTIFF, JPEG XL, PNG or WebP file around the
same metadata. The poc-* samples hit an out-of-bounds read, undefined-behavior
conversion, non-finite value or offset overflow that the parser used to
perform or store, or that a new parser must not; the others cover corners of
the format that real files reach (a GPS without a fix, mixed byte orders,
images stored after the first one).
They are checked in together with this generator so that the bytes stay
reviewable instead of being an opaque blob; re-run it to regenerate them:

    python3 Samples/fuzz/make_samples.py

Every sample is expected to parse without any sanitizer report and without
inventing fields. See Samples/fuzz/<name>.expected for the baseline output.

One sample is not generated here: poc-y1bit-rational-oob.jpg is the original
190-byte input from y1bit's report of the EntryParser::Fetch(double&)
out-of-bounds read fixed in 1.1.0, checked in byte for byte as received.

All EXIF in JPEG uses Motorola ("MM", big-endian) byte order so the crafted values
below read the same way they are written. The MPF index states a byte order
of its own, Intel ("II") unless a sample says otherwise, as cameras write it.
"""
import os
import struct
import zlib

# JPEG/TIFF layout constants (see the block comment above parseFromEXIFSegment)
EXIF_ID = b'Exif\x00\x00'      # APP1 EXIF identifier
TIFF_HEADER_START = len(EXIF_ID)  # the TIFF header starts right after it
TIFF_HEADER = b'MM\x00\x2a'    # byte order + magic 42
IFD_ENTRY_SIZE = 12

# TIFF field format codes
FMT_ASCII = 2
FMT_SHORT = 3
FMT_LONG = 4
FMT_RATIONAL = 5
FMT_UNDEFINED = 7
FMT_SRATIONAL = 10
FMT_FLOAT = 11

XMP_ID = b'http://ns.adobe.com/xap/1.0/\x00'  # APP1 XMP identifier


def entry(tag, fmt, count, value, order='>'):
	"""One 12-byte IFD entry; `value` is the raw 4-byte value/offset field."""
	assert len(value) == 4
	return struct.pack(order + 'HHI', tag, fmt, count) + value


def ifd(entries, order='>'):
	"""An IFD: entry count followed by the entries (no next-IFD offset)."""
	return struct.pack(order + 'H', len(entries)) + b''.join(entries)


def exif_payload(body, first_ifd_offset=len(TIFF_HEADER) + 4):
	"""APP1 payload: "Exif\\0\\0", the TIFF header, then `body` (usually an IFD).

	`first_ifd_offset` is relative to the TIFF header start; the default (8)
	places the first IFD immediately after the header, as every real file does.
	"""
	return EXIF_ID + TIFF_HEADER + struct.pack('>I', first_ifd_offset) + body


def jpeg(*payloads):
	"""SOI + one APP1 per payload + EOI -- the smallest container the parser accepts."""
	return (b'\xff\xd8' +
		b''.join(b'\xff\xe1' + struct.pack('>H', len(p) + 2) + p for p in payloads) +
		b'\xff\xd9')


def rational(numerator, denominator=1):
	"""The 8 raw bytes of one RATIONAL."""
	return struct.pack('>II', numerator, denominator)


def ifd_at(offset, fields, order='>'):
	"""An IFD placed at TIFF `offset`, followed by the values too large for an entry.

	`fields` are (tag, format, count, raw value bytes); a value of up to 4 bytes is
	stored in its entry, a longer one after the IFD with the entry pointing to it.
	Unlike ifd(), this ends the IFD with a (zero) next-IFD offset, as real files do.
	"""
	data_offset = offset + 2 + IFD_ENTRY_SIZE * len(fields) + 4
	entries, data = [], b''
	for tag, fmt, count, value in fields:
		if len(value) <= 4:
			entries.append(entry(tag, fmt, count, value.ljust(4, b'\x00'), order))
		else:
			entries.append(entry(tag, fmt, count, struct.pack(order + 'I', data_offset + len(data)), order))
			data += value
	return ifd(entries, order) + struct.pack(order + 'I', 0) + data


def exif_with_subifd(pointer_tag, fields):
	"""EXIF payload whose IFD0 holds only a pointer (`pointer_tag`) to one sub-IFD."""
	ifd0_offset = len(TIFF_HEADER) + 4
	sub_offset = ifd0_offset + 2 + IFD_ENTRY_SIZE + 4
	ifd0 = ifd_at(ifd0_offset, [(pointer_tag, FMT_LONG, 1, struct.pack('>I', sub_offset))])
	return exif_payload(ifd0 + ifd_at(sub_offset, fields))


def xmp(attributes):
	"""XMP payload: one rdf:Description carrying `attributes`, an XML attribute string."""
	return XMP_ID + (
		'<x:xmpmeta xmlns:x="adobe:ns:meta/">'
		'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
		'<rdf:Description' + attributes + '/>'
		'</rdf:RDF></x:xmpmeta>'
	).encode('ascii')


def rational_oob():
	"""EntryParser::Fetch(double&): rational whose value offset is out of bounds.

	XResolution is a RATIONAL, so its 8-byte value lives at
	tiff_header_start + <offset>. The offset below points exactly one byte past
	the end of the APP1 payload, so the pre-patch parser read 8 bytes off the
	end of the buffer. This is the crash the security report described.
	"""
	body = ifd([entry(0x011a, FMT_RATIONAL, 1, b'\x00\x00\x00\x00')])
	payload_len = len(exif_payload(body))
	# make the rational start right at the first byte past the buffer
	offset = payload_len - TIFF_HEADER_START
	body = ifd([entry(0x011a, FMT_RATIONAL, 1, struct.pack('>I', offset))])
	return exif_payload(body)


def makernote_oob():
	"""EXIFInfo::parseIFDMakerNote(): entry count read from an unchecked offset.

	The MakerNote is only walked for DJI images, so Make must be set first.
	The pre-patch parser read the MakerNote's 2-byte entry count at
	tiff_header_start + <offset> before validating anything, and the length
	check that followed compared against the tag's own length field, not the
	buffer size.
	"""
	def build(offset):
		return exif_payload(ifd([
			entry(0x010f, FMT_ASCII, 4, b'DJI\x00'),
			entry(0x927c, FMT_UNDEFINED, 26, struct.pack('>I', offset)),
		]))
	# make the MakerNote header start right at the first byte past the buffer
	return build(len(build(0)) - TIFF_HEADER_START)


def subifd_offset_wrap():
	"""parseFromEXIFSegment(): "exif_sub_ifd_offset + 4 <= len" wraps around.

	GetSubIFD() is tiff_header_start + a fully attacker-controlled uint32, so it
	can be made to land just below 2^32. The pre-patch additive guard then
	wrapped to a small value, passed, and the parser read the sub-IFD entry
	count ~4GB past the buffer.
	"""
	offset = 0xffffffff - TIFF_HEADER_START - 2  # GetSubIFD() == 0xfffffffd
	return exif_payload(ifd([entry(0x8769, FMT_LONG, 1, struct.pack('>I', offset))]))


def lensinfo_offset_wrap():
	"""EntryParser::Fetch(double&, idx): GetSubIFD() itself wraps around.

	tiff_header_start + 0xffffffff wraps back to 5, which is inside the buffer, so
	the pre-patch parser happily decoded LensInfo rationals out of the "Exif\\0\\0"
	marker and the TIFF header -- an offset the file never pointed at. Padding puts
	four rationals (8 bytes each, starting at 5) inside the buffer so that more than
	one of them is fabricated.
	"""
	body = ifd([entry(0xa432, FMT_RATIONAL, 4, b'\xff\xff\xff\xff')])
	payload = exif_payload(body)
	wrapped = (TIFF_HEADER_START + 0xffffffff) & 0xffffffff
	return payload.ljust(wrapped + 4 * 8, b'\x00')


def first_ifd_offset_underflow():
	"""parseFromEXIFSegment(): "offs += first_ifd_offset - 4" underflows.

	With first_ifd_offset < 4 the subtraction wraps and offs lands back inside
	the buffer, on an IFD the file never declared. Here first_ifd_offset == 2
	makes the parser read its entry count from the TIFF magic (0x002a == 42) and
	then walk 42 entries over the raw header bytes -- entry 1 below is picked up
	as a bogus Orientation. The buffer is padded so the entries fit, otherwise
	the size check rejects the file before the bogus IFD is walked.
	"""
	first_ifd_offset = 2
	offs = TIFF_HEADER_START + first_ifd_offset      # 8: where the bogus IFD starts
	num_entries = 0x2a                               # read out of the TIFF magic
	payload_len = offs + 2 + IFD_ENTRY_SIZE * num_entries
	payload = bytearray(exif_payload(b'', first_ifd_offset).ljust(payload_len, b'\x00'))
	bogus = entry(0x0112, FMT_SHORT, 1, b'\x00\x07\x00\x00')  # Orientation = 7
	start = offs + 2 + IFD_ENTRY_SIZE                # entry 1 (entry 0 overlaps the header)
	payload[start:start + IFD_ENTRY_SIZE] = bogus
	return bytes(payload)


def subjectarea_alloc_dos():
	"""parseIFDExif(), tag 0x9214 (SubjectArea): unbounded allocation, not an OOB read.

	SubjectArea's component count is a fully attacker-controlled uint32 taken
	straight from the entry, with no check against the buffer before the
	pre-patch parser did `SubjectArea.resize(parser.GetLength())`. The value/
	offset field is never even read -- a single 12-byte IFD entry is enough.
	0xdfdfdfdf components as SHORT (2 bytes each) is a ~7.5 GB allocation
	attempt from a file that is a few dozen bytes.
	"""
	body = ifd([entry(0x9214, FMT_SHORT, 0xdfdfdfdf, b'\x00\x00\x00\x00')])
	return exif_payload(body)


def subjectarea_count_wrap():
	"""parseIFDExif(), tag 0x9214 (SubjectArea): the count that wraps to zero.

	Companion to subjectarea_alloc_dos(). That one uses 0xdfdfdfdf, which is
	large enough that `count * 2` exceeds UINT32_MAX and the `dataSize <=
	UINT32_MAX` guard short-circuits before InBounds() is ever consulted --
	so it does not actually pin the overflow arithmetic it was written for.
	Deleting that guard leaves it passing.

	0x80000000 is the case that does pin it: doubled it is exactly 0x100000000,
	which truncates to 0 in 32 bits. A parser that narrows before checking asks
	InBounds(offset, 0), which reduces to `offset <= len` and is accepted -- and
	then resizes to 2147483648 elements, a 4 GB allocation. The fix promotes to
	64-bit before the multiply, so the guard sees the true 0x100000000 and
	rejects it.
	"""
	body = ifd([entry(0x9214, FMT_SHORT, 0x80000000, b'\x00\x00\x00\x00')])
	return exif_payload(body)


def exposure_index(fmt, numerator):
	"""parseIFDExif(), tag 0xa215 (ExposureIndex): a double cast to uint16_t unchecked.

	ExposureIndex fills ISOSpeedRatings, a uint16_t, from a (S)RATIONAL; converting
	a double the target type can not represent is undefined behavior, which UBSan
	reports as float-cast-overflow. The rational is stored right after the IFD.
	"""
	value_offset = len(TIFF_HEADER) + 4 + len(ifd([b'\x00' * IFD_ENTRY_SIZE]))
	body = ifd([entry(0xa215, fmt, 1, struct.pack('>I', value_offset))])
	return exif_payload(body + struct.pack('>iI' if fmt == FMT_SRATIONAL else '>II', numerator, 1))


def exposure_index_overflow():
	"""ExposureIndex 100000, above uint16_t: clamped to 65535, as EXIF records ISO."""
	return exposure_index(FMT_RATIONAL, 100000)


def exposure_index_negative():
	"""ExposureIndex -1, below uint16_t: not a valid index, so ISOSpeedRatings stays absent."""
	return exposure_index(FMT_SRATIONAL, -1)


def apex_overflow():
	"""parseIFDExif(), tags 0x9201/0x9202: APEX conversions overflowing to inf.

	ShutterSpeedValue and ApertureValue are base-2 logarithms converted with exp():
	an SRATIONAL shutter speed of INT32_MIN makes 1/exp() divide by an underflowed
	zero, and a RATIONAL aperture of UINT32_MAX overflows exp(); both used to be
	stored as +inf. The two rationals are stored right after the IFD.
	"""
	values_offset = len(TIFF_HEADER) + 4 + len(ifd([b'\x00' * IFD_ENTRY_SIZE] * 2))
	body = ifd([
		entry(0x9201, FMT_SRATIONAL, 1, struct.pack('>I', values_offset)),
		entry(0x9202, FMT_RATIONAL, 1, struct.pack('>I', values_offset + 8)),
	])
	return exif_payload(body + struct.pack('>iI', -2**31, 1) + struct.pack('>II', 2**32 - 1, 1))


def makernote_float_nonfinite():
	"""parseIFDMakerNote(): DJI FLOAT entries carrying NaN and infinity bit patterns.

	A FLOAT is raw IEEE 754 bits, so a file can encode NaN or inf directly; they used
	to be stored in the GeoLocation speed and orientation fields, which then read back
	as present through their DBL_MAX sentinels. Only SpeedZ, Yaw and Roll are finite.
	"""
	floats = (
		(3, 0x7fc00000),  # SpeedX: NaN
		(4, 0x7f800000),  # SpeedY: +inf
		(5, 0x3f800000),  # SpeedZ: 1.0
		(9, 0xff800000),  # Pitch: -inf
		(10, 0x40000000), # Yaw: 2.0
		(11, 0x40400000), # Roll: 3.0
	)
	note = ifd([entry(1, FMT_ASCII, 4, b'DJI\x00')] +
		[entry(tag, FMT_FLOAT, 1, struct.pack('>I', bits)) for tag, bits in floats])
	note_offset = len(TIFF_HEADER) + 4 + len(ifd([b'\x00' * IFD_ENTRY_SIZE] * 2))
	body = ifd([
		entry(0x010f, FMT_ASCII, 4, b'DJI\x00'),
		entry(0x927c, FMT_UNDEFINED, len(note), struct.pack('>I', note_offset)),
	])
	return exif_payload(body + note)


def xmp_nonfinite():
	"""parseFromXMPSegmentXML(): XMP numbers that are not finite.

	XMP numbers are text, and strtod (like the sscanf behind tinyxml2's
	QueryDoubleAttribute) accepts "nan", "inf" and out-of-range literals, while a
	rational with a zero denominator divides to inf or NaN. Every one of them used to
	be stored and read back as present through the DBL_MAX sentinels. The one valid
	value, tiff:YResolution, is a well-formed rational that must still parse: 144/2
	is 72, where the old sscanf read stopped at the slash and returned 144.
	"""
	return xmp(
		' rdf:about="DJI Meta Data"'
		' xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/"'
		' xmlns:tiff="http://ns.adobe.com/tiff/1.0/"'
		' xmlns:GPano="http://ns.google.com/photos/1.0/panorama/"'
		' drone-dji:AbsoluteAltitude="1/0"'
		' drone-dji:RelativeAltitude="0/0"'
		' drone-dji:GimbalRollDegree="nan"'
		' drone-dji:GimbalPitchDegree="-inf"'
		' drone-dji:GimbalYawDegree="1e999"'
		' drone-dji:CalibratedFocalLength="inf"'
		' drone-dji:DewarpData="2026-09-26;1,2,3,4,nan,0.1,0.2,0.3,0.4"'
		' tiff:XResolution="inf" tiff:YResolution="144/2" tiff:ResolutionUnit="2"'
		' GPano:PosePitchDegrees="nan" GPano:PoseRollDegrees="1/0"'
	)


def xmp_trailing_text():
	"""ParseXMP::Value() and the tiff: integers: XMP numbers followed by other text.

	strtod, strtoull and the sscanf behind tinyxml2's QueryUnsignedAttribute all
	stop at the first character they can not use and report the number before it,
	so "12junk" read as 12, "1e/2" as 1/2, and "-1" as 4294967295 for an unsigned
	field. Each must now be absent, while surrounding whitespace stays accepted:
	the calibrated focal length and the resolution unit are valid. An orientation
	beyond 16 bits is out of range rather than truncated.
	"""
	return xmp(
		' rdf:about="DJI Meta Data"'
		' xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/"'
		' xmlns:tiff="http://ns.adobe.com/tiff/1.0/"'
		' drone-dji:AbsoluteAltitude="12junk"'
		' drone-dji:RelativeAltitude="1e/2"'
		' drone-dji:CalibratedFocalLength=" 3666.5 "'
		' drone-dji:DewarpFlag="1x"'
		' tiff:ImageWidth="-1" tiff:ImageHeight="480px"'
		' tiff:Orientation="70000" tiff:ResolutionUnit=" 2 "'
	)


def parsestring_wrap():
	"""EntryParser::parseString(): (base + data + num_components) wraps in 32-bit math.

	In <= 1.0.3, the bounds check 'base + data + num_components <= len' was computed
	in 32-bit arithmetic. When data is 0xa0000042 and num_components is 0x5ffffffa,
	(6 + 0xa0000042 + 0x5ffffffa) mod 2^32 is 66, which passed '<= len' and read
	out-of-bounds heap memory into Make/Model. Promoted to 64-bit in 1.1.0 (#26).
	"""
	return exif_payload(ifd([
		entry(0x010f, FMT_ASCII, 0x5ffffffa, struct.pack('>I', 0xa0000042)),
	]))


def xmp_0x02bc_dos():
	"""parseIFDExif(): repeated 0x02bc tags trigger unbounded XMP parsing.

	One 64 KB APP1 segment can hold 2700 twelve-byte IFD entries all pointing to
	the same embedded XMP packet. A parser without deduplication parses the packet
	2700 times (~89 MB XML parsing per segment). The per-IFD duplicate tag filter
	ensures it is parsed at most once in this IFD.
	"""
	num_entries = 2700
	xml_base = b'<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="DJI Meta Data" xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/" drone-dji:AbsoluteAltitude="+100.0"/></rdf:RDF></x:xmpmeta><?xpacket end="w"?>'
	xml = xml_base + b' ' * (32000 - len(xml_base))
	data_offset = len(TIFF_HEADER) + 4 + 2 + 12 * num_entries + 4
	entries = [entry(0x02bc, FMT_UNDEFINED, len(xml), struct.pack('>I', data_offset)) for _ in range(num_entries)]
	body = struct.pack('>H', num_entries) + b''.join(entries) + struct.pack('>I', 0) + xml
	return exif_payload(body)


def ansi_escape():
	"""main.cpp / TinyEXIFdemo: raw control bytes and escape sequences in string fields.

	ESC (0x1b), BEL (0x07) and newlines in EXIF/XMP string fields can clear the terminal,
	change window titles, or forge standalone log lines (CWE-150 / CWE-117) if printed
	raw. The demo escapes all non-printable bytes and backslashes as \\xNN.
	"""
	payload = b'Safe\x1b[31mRed\x1b[0m\x07\nFORGED LOG RECORD'
	xmp_payload = (
		' xmlns:GPano="http://ns.google.com/photos/1.0/panorama/"'
		' GPano:ProjectionType="equirectangular&#x1b;[32mGreen&#x1b;[0m&#x7;&#10;ANOTHER FORGED LINE"'
	)
	exif = exif_payload(ifd_at(len(TIFF_HEADER) + 4, [
		(0x010e, FMT_ASCII, len(payload) + 1, payload + b'\x00'),
		(0x0131, FMT_ASCII, len(payload) + 1, payload + b'\x00'),
	]))
	return (exif, xmp(xmp_payload))


# GPS IFD tags (EXIF 2.3, 4.6.6)
GPS_LATITUDE_REF, GPS_LATITUDE = 1, 2
GPS_LONGITUDE_REF, GPS_LONGITUDE = 3, 4
GPS_ALTITUDE_REF, GPS_ALTITUDE = 5, 6
GPS_STATUS = 9
GPS_SPEED_REF, GPS_SPEED = 12, 13
GPS_TRACK_REF, GPS_TRACK = 14, 15
GPS_IMG_DIRECTION_REF, GPS_IMG_DIRECTION = 16, 17
GPS_MAP_DATUM = 18
GPS_POSITIONING_ERROR = 31
GPS_IFD_POINTER = 0x8825
EXIF_IFD_POINTER = 0x8769


def gps_at_origin(status, altitude_ref):
	"""GPS fields of a receiver at 0/0/0 on the south/west side, like a camera
	with no fix writes them (DJI Osmo 360), with the given GPSStatus."""
	zero = rational(0) * 3
	return [
		(GPS_LATITUDE_REF, FMT_ASCII, 2, b'S\x00'),
		(GPS_LATITUDE, FMT_RATIONAL, 3, zero),
		(GPS_LONGITUDE_REF, FMT_ASCII, 2, b'W\x00'),
		(GPS_LONGITUDE, FMT_RATIONAL, 3, zero),
		(GPS_ALTITUDE_REF, 1, 1, bytes([altitude_ref])),
		(GPS_ALTITUDE, FMT_RATIONAL, 1, rational(0)),
		(GPS_STATUS, FMT_ASCII, 2, status + b'\x00'),
		(GPS_MAP_DATUM, FMT_ASCII, 7, b'WGS-84\x00'),
	]


def gps_void():
	"""GPSStatus 'V': the receiver had no fix, so its zero position is not one.

	Cameras without a fix still write the position tags, all zeros, and parsing
	them would place the image at 0N 0E. With the measurement void they must
	come back absent, along with the DJI XMP AbsoluteAltitude, which DJI marks
	invalid through drone-dji:GpsStatus the same way; the map datum and the
	barometric RelativeAltitude do not depend on a fix and stay.
	"""
	return (
		exif_with_subifd(GPS_IFD_POINTER, gps_at_origin(b'V', 0)),
		xmp(' rdf:about="DJI Meta Data"'
			' xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/"'
			' drone-dji:GpsStatus="Invalid"'
			' drone-dji:AbsoluteAltitude="+0.000"'
			' drone-dji:RelativeAltitude="+1.500"'),
	)


def gps_signed_zero():
	"""GPSStatus 'A' at 0/0/0 with the south, west and below-sea-level refs.

	Negating a zero gives IEEE 754 -0.0, which prints as "-0"; a position on the
	equator, the prime meridian or at sea level must read back as plain 0.
	"""
	return exif_with_subifd(GPS_IFD_POINTER, gps_at_origin(b'A', 1))


def dji_speed_max_aperture():
	"""DJI XMP flight speed and the EXIF MaxApertureValue, both parsed since 1.2.0.

	MaxApertureValue is APEX like ApertureValue: 1.85 is f/1.9 (2^(1.85/2)).
	The speeds come from the XMP only, as cameras without the DJI MakerNote
	(e.g. the Osmo 360) write them nowhere else.
	"""
	return (
		exif_with_subifd(EXIF_IFD_POINTER, [(0x9205, FMT_RATIONAL, 1, rational(185, 100))]),
		xmp(' rdf:about="DJI Meta Data"'
			' xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/"'
			' drone-dji:FlightXSpeed="+1.50"'
			' drone-dji:FlightYSpeed="-2.25"'
			' drone-dji:FlightZSpeed="0.5"'),
	)


def dji_makernote_little_endian():
	"""A little-endian DJI MakerNote inside Motorola (big-endian) EXIF.

	DJI writes its MakerNote little-endian; a tool that rewrites the EXIF in
	Motorola byte order copies that opaque blob unchanged (Samples/dji_phantom4_2
	is such a file). Read in the EXIF's byte order, the entry count came out as
	garbage and the whole MakerNote, speeds and camera angles, was skipped.
	"""
	floats = ((3, 1.5), (4, -2.0), (5, 0.25), (9, -45.0), (10, 90.0), (11, 1.0))
	note = struct.pack('<H', 1 + len(floats)) + struct.pack('<HHI', 1, FMT_ASCII, 4) + b'DJI\x00'
	note += b''.join(struct.pack('<HHIf', tag, FMT_FLOAT, 1, value) for tag, value in floats)
	return exif_payload(ifd_at(len(TIFF_HEADER) + 4, [
		(0x010f, FMT_ASCII, 4, b'DJI\x00'),
		(0x927c, FMT_UNDEFINED, len(note), note),
	]))


def dji_speed_partial(reverse=False):
	"""XMP fills missing MakerNote speeds but preserves its finite SpeedZ (1).

	The MakerNote rejects non-finite X/Y. Its remaining Z must still win over
	the XMP value (30), in either segment order; hasSpeed() alone cannot tell
	which individual components are already present.
	"""
	payloads = (makernote_float_nonfinite(), xmp(
		' rdf:about="DJI Meta Data"'
		' xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/"'
		' drone-dji:FlightXSpeed="10"'
		' drone-dji:FlightYSpeed="20"'
		' drone-dji:FlightZSpeed="30"'))
	return payloads[::-1] if reverse else payloads


def dji_speed_partial_xmp_first():
	return dji_speed_partial(reverse=True)


def gps_navigation():
	"""Direction, speed and accuracy of a GPS receiver: 36 km/h are 10 m/s.

	The unit of the speed is the default one, as its tag is missing. The accuracy is
	horizontal only, so its Z stays 0.
	"""
	return exif_with_subifd(GPS_IFD_POINTER, [
		(GPS_SPEED, FMT_RATIONAL, 1, rational(36)),
		(GPS_TRACK_REF, FMT_ASCII, 2, b'T\x00'),
		(GPS_TRACK, FMT_RATIONAL, 1, rational(12345, 100)),
		(GPS_IMG_DIRECTION_REF, FMT_ASCII, 2, b'M\x00'),
		(GPS_IMG_DIRECTION, FMT_RATIONAL, 1, rational(2705, 10)),
		(GPS_POSITIONING_ERROR, FMT_RATIONAL, 1, rational(25, 10)),
	])


def autel_rtk_xmp_first():
	"""Autel XMP, whose prefix is "drone", in front of the EXIF that names the maker.

	It is about "DJI Meta Data" too, but must not be searched for the prefix of DJI. The
	accuracy of the RTK fixed solution, 0.05 m, must win over the 2.5 m of the EXIF.
	"""
	return (
		xmp(' rdf:about="DJI Meta Data"'
			' xmlns:drone="http://www.dji.com/drone-dji/1.0/"'
			' drone:RelativeAltitude="+45.25"'
			' drone:GimbalRollDegree="+0.00" drone:GimbalPitchDegree="-90.00" drone:GimbalYawDegree="+12.50"'
			' drone:ShutterType="Mechanical"'
			' drone:RtkFlag="50" drone:RtkStdLat="0.03" drone:RtkStdLon="0.04" drone:RtkStdHgt="0.06"'
			' drone:DewarpData="2025-01-01;3000,3000,0,0,-0.1,0.02,0.001,-0.002,0.003"'),
		exif_with_subifd(GPS_IFD_POINTER, [(GPS_POSITIONING_ERROR, FMT_RATIONAL, 1, rational(25, 10))]),
	)


# JPEG segments and the Multi-Picture Format (MPF, CIPA DC-007) index
SOI, EOI = b'\xff\xd8', b'\xff\xd9'
APP1, APP2, COM = 0xe1, 0xe2, 0xfe
MPF_ID = b'MPF\x00'               # APP2 MPF identifier, followed by a TIFF header
ICC_ID = b'ICC_PROFILE\x00'       # an APP2 segment that is not MPF
# MP entry attribute: three flags, the image format (0: JPEG) and the MP type code
MP_PARENT, MP_CHILD, MP_REPRESENTATIVE = 1 << 31, 1 << 30, 1 << 29
MP_LARGE_THUMBNAIL, MP_DISPARITY, MP_PRIMARY = 0x010001, 0x020002, 0x030000


def segment(marker, payload):
	"""One JPEG segment: the marker, its length (which counts itself), the payload."""
	return b'\xff' + bytes([marker]) + struct.pack('>H', len(payload) + 2) + payload


def exif_image_size(width, height):
	"""EXIF payload holding only the image size, in the EXIF IFD."""
	return exif_with_subifd(EXIF_IFD_POINTER, [
		(0xa002, FMT_LONG, 1, struct.pack('>I', width)),
		(0xa003, FMT_LONG, 1, struct.pack('>I', height)),
	])


def mpf(images, order='<', entry_bytes=None):
	"""APP2 MPF payload: "MPF\\0", a TIFF header and the MP Index IFD.

	`images` are the (attribute, length, start) of each MP entry. MPF is a TIFF
	structure of its own, with a byte order of its own, and the start of every
	image but the first (0) is relative to its TIFF header, so MPF_ID is not
	counted. `entry_bytes` overrides the byte count of the MP Entry tag.
	"""
	entries = b''.join(struct.pack(order + 'IIIHH', attribute, length, start, 0, 0)
		for attribute, length, start in images)
	header = (b'II*\x00' if order == '<' else b'MM\x00*') + struct.pack(order + 'I', 8)
	return MPF_ID + header + ifd_at(len(header), [
		(0xb000, FMT_UNDEFINED, 4, b'0100'),                             # MPFVersion
		(0xb001, FMT_LONG, 1, struct.pack(order + 'I', len(images))),    # NumberOfImages
		(0xb002, FMT_UNDEFINED, entry_bytes or len(entries), entries),   # MP Entry
	], order)


def mp_file(segments, first, images, order='<'):
	"""A multi-picture JPEG: its metadata `segments`, an MPF index and trailing images.

	`segments` are the (marker, payload) pairs that precede the MPF index, `first`
	is the attribute of the image holding it, and `images` the (attribute, data) of
	each image appended after its EOI. Their starts depend on the length of the
	first image, which does not depend on them, so it is built once to measure it,
	with any length that keeps the starts positive.
	"""
	head = SOI + b''.join(segment(marker, payload) for marker, payload in segments)
	tiff_header = len(head) + 4 + len(MPF_ID)  # past the APP2 marker, length and MPF_ID

	def build(first_length):
		index, start = [(first, first_length, 0)], first_length
		for attribute, data in images:
			index.append((attribute, len(data), start - tiff_header))
			start += len(data)
		return head + segment(APP2, mpf(index, order)) + EOI

	return build(len(build(tiff_header))) + b''.join(data for _, data in images)


def jpeg_stub(comment):
	"""The smallest JPEG to stand for an embedded image: SOI, a comment, EOI."""
	return SOI + segment(COM, comment) + EOI


def mpf_preview():
	"""An MPF index after the EXIF and XMP, listing the image and its preview.

	Laid out like a DJI Osmo 360 panorama: EXIF, XMP, then the index of the
	primary image and its large thumbnail. The scan used to stop as soon as it had
	EXIF and XMP, before reaching the index; an ICC profile, which is also stored
	in APP2, precedes it and must be skipped. The index is little-endian inside
	big-endian EXIF, as each TIFF structure states its own byte order.
	"""
	return mp_file([
		(APP1, exif_image_size(7776, 3888)),
		(APP1, xmp(' xmlns:GPano="http://ns.google.com/photos/1.0/panorama/"'
			' GPano:ProjectionType="equirectangular"')),
		(APP2, ICC_ID + b'\x01\x01' + bytes(16)),
	], MP_PARENT | MP_REPRESENTATIVE | MP_PRIMARY, [
		(MP_CHILD | MP_LARGE_THUMBNAIL, jpeg_stub(b'1440x720 preview')),
	])


def mpf_stereo_big_endian():
	"""A stereo pair (MPO): two disparity images, indexed in Motorola byte order."""
	return mp_file([
		(APP1, exif_image_size(3648, 2736)),
	], MP_REPRESENTATIVE | MP_DISPARITY, [
		(MP_DISPARITY, jpeg_stub(b'right view')),
	], '>')


def mpf_entry_oob():
	"""parseFromMPFSegment(): an MP Entry tag claiming more images than fit the segment.

	4096 entries of 16 bytes would take 64 KiB, more than any JPEG segment holds.
	The index must be dropped as a whole, without reading past the segment, while
	the EXIF of the image is still reported.
	"""
	index = mpf([(MP_REPRESENTATIVE | MP_PRIMARY, 0, 0)], entry_bytes=4096 * 16)
	return SOI + segment(APP1, exif_image_size(640, 480)) + segment(APP2, index) + EOI


def mpf_offset_wrap():
	"""parseFromMPFSegment(): an image offset that only fits in 64 bits.

	An image start is relative to the MPF TIFF header, so its offset in the file
	is the header's offset plus a 32-bit value from the file: 0xffffffff here,
	which 32-bit arithmetic wraps to just before the header. It must come back as
	it is, past 4 GiB, so that the caller can tell it lies beyond the file.
	"""
	index = mpf([
		(MP_PARENT | MP_REPRESENTATIVE | MP_PRIMARY, 0xffffffff, 0),
		(MP_CHILD | MP_LARGE_THUMBNAIL, 0xffffffff, 0xffffffff),
	])
	return SOI + segment(APP1, exif_image_size(640, 480)) + segment(APP2, index) + EOI


def mpf_entry_partial():
	"""A 17-byte MP Entry is not one complete 16-byte entry.

	Only 16 bytes are stored. Rounding down the count silently accepts this
	truncated index instead of checking every byte the tag declares.
	"""
	index = mpf([(MP_PRIMARY, 10, 0)], entry_bytes=17)
	return SOI + segment(APP1, exif_image_size(640, 480)) + segment(APP2, index) + EOI


# the metadata of the TIFF and JPEG XL samples, all values invented; the XMP as exiftool writes it, with one
# rdf:Description per namespace and the properties as child elements
CAMERA_XMP = (
	"<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?>"
	'<x:xmpmeta xmlns:x="adobe:ns:meta/">'
	'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
	'<rdf:Description rdf:about="" xmlns:dc="http://purl.org/dc/elements/1.1/">'
	'<dc:format>image/tiff</dc:format></rdf:Description>'
	'<rdf:Description rdf:about="" xmlns:drone-dji="http://www.dji.com/drone-dji/1.0/">'
	'<drone-dji:GimbalYawDegree>+12.5</drone-dji:GimbalYawDegree>'
	'<drone-dji:CalibratedFocalLength>3456.78</drone-dji:CalibratedFocalLength></rdf:Description>'
	"</rdf:RDF></x:xmpmeta><?xpacket end='w'?>"
).encode('ascii')

# TIFF format codes used by these samples only
FMT_BYTE = 1
FMT_IFD8 = 18
FORMAT_SIZES = {FMT_BYTE: 1, FMT_ASCII: 1, FMT_SHORT: 2, FMT_LONG: 4, FMT_RATIONAL: 8, FMT_IFD8: 8}


def tiff_file(order='<', big=False, xmp_packet=CAMERA_XMP, make=b'DJI', extra=()):
	"""A TIFF or BigTIFF file with 8x6 pixels, two pages and the metadata of a camera.

	The pixels come first and the IFDs last, as most writers lay them out. The second
	page names another camera, which must not be reported. `extra` are raw entries
	(tag, format, count, value field) added to the first IFD.
	"""
	offset_format, inline = ('Q', 8) if big else ('I', 4)
	body = bytearray(bytes(8 * 6 * 3))
	start = 16 if big else 8

	def add_ifd(fields, next_ifd=0):
		entries = []
		for tag, fmt, value in fields:
			count = len(value) // FORMAT_SIZES[fmt]
			if len(value) > inline:
				body.extend(bytes(len(body) & 1))
				value, data = struct.pack(order + offset_format, start + len(body)), value
				body.extend(data)
			entries.append((tag, fmt, count, value.ljust(inline, b'\x00')))
		if next_ifd:
			entries.extend(extra)
		body.extend(bytes(len(body) & 1))
		offset = start + len(body)
		body.extend(struct.pack(order + ('Q' if big else 'H'), len(entries)))
		for tag, fmt, count, value in sorted(entries, key=lambda e: e[0]):
			body.extend(struct.pack(order + 'HH' + offset_format, tag, fmt, count) + value)
		body.extend(struct.pack(order + offset_format, next_ifd))
		return offset

	def short(*values):
		return struct.pack(order + 'H' * len(values), *values)

	def rationals(*values):
		return struct.pack(order + 'I' * len(values), *values)

	def pointer(offset):
		return (FMT_IFD8, struct.pack(order + 'Q', offset)) if big else (FMT_LONG, struct.pack(order + 'I', offset))

	image = [(0x0100, FMT_SHORT, short(8)), (0x0101, FMT_SHORT, short(6)), (0x0102, FMT_SHORT, short(8, 8, 8))]
	page = add_ifd(image + [(0x010f, FMT_ASCII, b'Other camera\x00')])
	exif = add_ifd([(0x829a, FMT_RATIONAL, rationals(1, 500)), (0x920a, FMT_RATIONAL, rationals(1234, 100)),
		(0xa405, FMT_SHORT, short(28))])
	gps = add_ifd([(GPS_LATITUDE_REF, FMT_ASCII, b'N\x00'), (GPS_LATITUDE, FMT_RATIONAL, rationals(12, 1, 34, 1, 567, 10)),
		(GPS_LONGITUDE_REF, FMT_ASCII, b'W\x00'), (GPS_LONGITUDE, FMT_RATIONAL, rationals(34, 1, 56, 1, 78, 10))])
	first = add_ifd(image + [(0x010f, FMT_ASCII, make + b'\x00'), (0x0110, FMT_ASCII, b'TEST-1\x00'),
		(0x0112, FMT_SHORT, short(6))] + ([(0x02bc, FMT_BYTE, xmp_packet)] if xmp_packet else []) +
		[(EXIF_IFD_POINTER,) + pointer(exif), (GPS_IFD_POINTER,) + pointer(gps)], page)
	header = b'II' if order == '<' else b'MM'
	header += struct.pack(order + 'HHHQ', 43, 8, 0, first) if big else struct.pack(order + 'HI', 42, first)
	return header + bytes(body)


def tiff_little_endian():
	"""The metadata of the first page, with the XMP in tag 700 as BYTEs."""
	return tiff_file('<')


def tiff_big_endian():
	"""The same file in Motorola byte order."""
	return tiff_file('>')


def bigtiff_little_endian():
	"""BigTIFF: 64-bit offsets and counts, and values of up to 8 bytes inside the entries."""
	return tiff_file('<', True)


def bigtiff_big_endian():
	"""The same file in Motorola byte order."""
	return tiff_file('>', True)


def tiff_counts_wrap():
	"""Counts and offsets whose product or sum wraps around 32 bits.

	0x20000001 RATIONALs take 8 bytes modulo 2^32, and a value at 0xfffffff8 ends at 0.
	Both must be dropped, along with the MakerNote of 4 GiB, while the rest is read.
	"""
	return tiff_file('<', extra=(
		(0x011a, FMT_RATIONAL, 0x20000001, struct.pack('<I', 8)),
		(0x011b, FMT_RATIONAL, 1, struct.pack('<I', 0xfffffff8)),
		(0x927c, FMT_UNDEFINED, 0xffffffff, struct.pack('<I', 8)),
	))


def bigtiff_counts_wrap():
	"""The same in 64 bits: 2^61 + 1 RATIONALs, and a value ending at 2^64."""
	return tiff_file('<', True, extra=(
		(0x011a, FMT_RATIONAL, (1 << 61) + 1, struct.pack('<Q', 16)),
		(0x011b, FMT_RATIONAL, 2, struct.pack('<Q', (1 << 64) - 16)),
	))


def tiff_ifd_loop():
	"""A TIFF whose Exif IFD pointer leads back to the first IFD.

	The first IFD is read again as an Exif IFD, whose own pointers are not followed.
	"""
	data = tiff_file('<', xmp_packet=None)
	first = data[4:8]
	entry_start = data.index(struct.pack('<HHI', EXIF_IFD_POINTER, FMT_LONG, 1))
	return data[:entry_start + 8] + first + data[entry_start + 12:]


def tiff_pointer_width():
	"""A classic TIFF whose last and only entry is an Exif IFD pointer of format RATIONAL.

	Its value takes 8 bytes, but the entry only has the 4 of an offset; reading the 8 there
	ends past the entry, the IFD and the file.
	"""
	return b'II' + struct.pack('<HI', 42, 8) + ifd([entry(EXIF_IFD_POINTER, FMT_RATIONAL, 1, b'\x08\x00\x00\x00', '<')], '<')


def tiff_xmp_attributes():
	"""XMP with 1100 attributes in one element, a small case of quadratic time.

	tinyxml2 compares each with all the previous ones; with the 1 MB a TIFF can hold, that
	took half a minute. The packet is refused, and the EXIF is read.
	"""
	attributes = ''.join(" a{}=''".format(i) for i in range(1100))
	packet = CAMERA_XMP.replace(b'<rdf:Description ', b'<rdf:Description' + attributes.encode('ascii') + b' ', 1)
	return tiff_file('<', xmp_packet=packet)


def box(box_type, content, size=None):
	"""One JPEG XL box; `size` overrides the size field, 1 storing the size in 64 bits."""
	if size == 1:
		return struct.pack('>I4sQ', 1, box_type, len(content) + 16) + content
	return struct.pack('>I4s', len(content) + 8 if size is None else size, box_type) + content


def jxl_file(*boxes):
	"""A JPEG XL container; the image itself is not valid, as it must never be read."""
	return (box(b'JXL ', b'\r\n\x87\n') + box(b'ftyp', b'jxl \x00\x00\x00\x00jxl ') +
		box(b'jxlp', b'\x00\x00\x00\x00\xff\x0a') + b''.join(boxes))


def exif_box():
	"""Content of an Exif box: the offset of the TIFF header, 0, and the EXIF block."""
	return bytes(4) + tiff_file('>', xmp_packet=None)


JXL_IMAGE = box(b'jxlp', b'\x80\x00\x00\x01' + b'\xa5' * 32)


def jxl_plain():
	"""Exif and XMP boxes between two parts of the image, the way cjxl orders them."""
	return jxl_file(box(b'Exif', exif_box()), box(b'xml ', CAMERA_XMP), JXL_IMAGE)


def jxl_sizes():
	"""The two special sizes: XMP with a 64-bit one, and the EXIF box, last, up to the end."""
	return jxl_file(box(b'jxlp', b'\xa5' * 32, 1), box(b'xml ', CAMERA_XMP, 1), box(b'Exif', exif_box(), 0))


def jxl_compressed():
	"""Brotli-compressed metadata, which the demo has no decoder for and must report.

	The content is one uncompressed Brotli meta-block followed by an empty last one.
	"""
	def brob(box_type, content):
		# WBITS=16 (1 bit), ISLAST=0, MNIBBLES=4 (2 bits), MLEN-1 (16 bits), ISUNCOMPRESSED=1
		header = (len(content) - 1) << 4 | 1 << 20
		return box(b'brob', box_type + header.to_bytes(3, 'little') + content + b'\x03')
	return jxl_file(brob(b'Exif', exif_box()), brob(b'xml ', CAMERA_XMP), JXL_IMAGE)


def jxl_codestream():
	"""A JPEG XL image without a container, which can not hold metadata."""
	return b'\xff\x0a' + b'\xa5' * 32


def jxl_box_wrap():
	"""A 64-bit box size that wraps the position back to the start of the file.

	The boxes before it are used; following it would loop over them for ever.
	"""
	data = jxl_file(box(b'Exif', exif_box()))
	return data + struct.pack('>I4sQ', 1, b'jxlp', (1 << 64) - len(data)) + box(b'xml ', CAMERA_XMP)


def png_chunk(chunk_type, content, size=None):
	"""One PNG chunk; `size` overrides the size field."""
	crc = zlib.crc32(chunk_type + content)
	return struct.pack('>I', len(content) if size is None else size) + chunk_type + content + struct.pack('>I', crc)


def png_file(*chunks):
	"""A PNG file of 1x1 pixels, whose image data is not valid, as it must never be read."""
	return (b'\x89PNG\r\n\x1a\n' + png_chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 2, 0, 0, 0)) +
		b''.join(chunks) + png_chunk(b'IEND', b''))


def png_xmp(packet=CAMERA_XMP, compressed=0):
	"""The iTXt chunk of the XMP: keyword, compression flag and method, language, translated keyword."""
	return png_chunk(b'iTXt', b'XML:com.adobe.xmp\x00' + bytes([compressed, 0]) + b'\x00\x00' + packet)


PNG_IMAGE = png_chunk(b'IDAT', b'\xa5' * 32)


def png_plain():
	"""XMP before the image and EXIF after it, the way libpng can write them.

	A compressed XMP, and an EXIF of another camera whose CRC is wrong, must be passed over.
	"""
	damaged = png_chunk(b'eXIf', tiff_file('>', xmp_packet=None, make=b'Damaged'))
	return png_file(png_xmp(b'\xa5' * 32, 1), png_xmp(), PNG_IMAGE,
		damaged[:-1] + bytes([damaged[-1] ^ 1]), png_chunk(b'eXIf', tiff_file('>', xmp_packet=None)))


def png_chunk_size():
	"""A chunk of 0xffffffff bytes, whose end wraps in 32 bits; what precedes it is used."""
	return png_file(png_chunk(b'eXIf', tiff_file('<', xmp_packet=None)), png_chunk(b'tEXt', b'', 0xffffffff), png_xmp())


def webp_chunk(chunk_type, content, size=None):
	"""One RIFF chunk, padded to an even size; `size` overrides the size field."""
	return chunk_type + struct.pack('<I', len(content) if size is None else size) + content + bytes(len(content) & 1)


def webp_file(*chunks, size=None):
	"""A WebP file; the image itself is not valid, as it must never be read."""
	return webp_chunk(b'RIFF', b'WEBP' + b''.join(chunks), size)


WEBP_IMAGE = webp_chunk(b'VP8 ', b'\xa5' * 33)


def webp_plain():
	"""EXIF and XMP after an image of an odd size, which is followed by a byte of padding."""
	return webp_file(webp_chunk(b'VP8X', b'\x0c' + bytes(9)), WEBP_IMAGE,
		webp_chunk(b'EXIF', tiff_file('<', xmp_packet=None)), webp_chunk(b'XMP ', CAMERA_XMP))


def webp_exif_prefix():
	"""An EXIF chunk that starts with the identifier of a JPEG segment, as some writers do."""
	return webp_file(WEBP_IMAGE, webp_chunk(b'EXIF', EXIF_ID + tiff_file('>', xmp_packet=None)))


def webp_chunk_size():
	"""Sizes of 0xffffffff, whose end wraps in 32 bits, for the file and for one of its chunks.

	The first is limited to the size of the file, and the second ends the search.
	"""
	return webp_file(webp_chunk(b'EXIF', tiff_file('<', xmp_packet=None)), webp_chunk(b'JUNK', b'', 0xffffffff),
		webp_chunk(b'XMP ', CAMERA_XMP), size=0xffffffff)


SAMPLES = (
	('poc-rational-oob.jpg', rational_oob),
	('poc-makernote-oob.jpg', makernote_oob),
	('poc-subifd-offset-wrap.jpg', subifd_offset_wrap),
	('poc-lensinfo-offset-wrap.jpg', lensinfo_offset_wrap),
	('poc-first-ifd-underflow.jpg', first_ifd_offset_underflow),
	('poc-subjectarea-alloc-dos.jpg', subjectarea_alloc_dos),
	('poc-subjectarea-count-wrap.jpg', subjectarea_count_wrap),
	('poc-exposureindex-overflow.jpg', exposure_index_overflow),
	('poc-exposureindex-negative.jpg', exposure_index_negative),
	('poc-apex-overflow.jpg', apex_overflow),
	('poc-makernote-float-nonfinite.jpg', makernote_float_nonfinite),
	('poc-xmp-nonfinite.jpg', xmp_nonfinite),
	('poc-xmp-trailing-text.jpg', xmp_trailing_text),
	('poc-parsestring-wrap.jpg', parsestring_wrap),
	('poc-xmp-0x02bc-dos.jpg', xmp_0x02bc_dos),
	('poc-ansi-escape.jpg', ansi_escape),
	('gps-void.jpg', gps_void),
	('gps-signed-zero.jpg', gps_signed_zero),
	('dji-speed-max-aperture.jpg', dji_speed_max_aperture),
	('dji-makernote-little-endian.jpg', dji_makernote_little_endian),
	('dji-speed-partial.jpg', dji_speed_partial),
	('dji-speed-partial-xmp-first.jpg', dji_speed_partial_xmp_first),
	('gps-navigation.jpg', gps_navigation),
	('autel-rtk-xmp-first.jpg', autel_rtk_xmp_first),
)

# samples that need more than APP1 segments, or are not JPEG; their builders return the whole file
FILES = (
	('mpf-preview.jpg', mpf_preview),
	('mpf-stereo-big-endian.jpg', mpf_stereo_big_endian),
	('poc-mpf-entry-oob.jpg', mpf_entry_oob),
	('poc-mpf-offset-wrap.jpg', mpf_offset_wrap),
	('poc-mpf-entry-partial.jpg', mpf_entry_partial),
	('tiff-little-endian.tif', tiff_little_endian),
	('tiff-big-endian.tif', tiff_big_endian),
	('bigtiff-little-endian.tif', bigtiff_little_endian),
	('bigtiff-big-endian.tif', bigtiff_big_endian),
	('poc-tiff-counts-wrap.tif', tiff_counts_wrap),
	('poc-bigtiff-counts-wrap.tif', bigtiff_counts_wrap),
	('poc-tiff-ifd-loop.tif', tiff_ifd_loop),
	('poc-tiff-pointer-width.tif', tiff_pointer_width),
	('poc-tiff-xmp-attributes.tif', tiff_xmp_attributes),
	('jxl-plain.jxl', jxl_plain),
	('jxl-sizes.jxl', jxl_sizes),
	('jxl-compressed.jxl', jxl_compressed),
	('jxl-codestream.jxl', jxl_codestream),
	('poc-jxl-box-wrap.jxl', jxl_box_wrap),
	('png-plain.png', png_plain),
	('poc-png-chunk-size.png', png_chunk_size),
	('webp-plain.webp', webp_plain),
	('webp-exif-prefix.webp', webp_exif_prefix),
	('poc-webp-chunk-size.webp', webp_chunk_size),
)


def main():
	outdir = os.path.dirname(os.path.abspath(__file__))
	for name, build in SAMPLES + FILES:
		data = build()
		if (name, build) in SAMPLES:
			# a builder returns one APP1 payload, or a tuple of them (e.g. EXIF + XMP)
			data = jpeg(*data) if isinstance(data, tuple) else jpeg(data)
		path = os.path.join(outdir, name)
		with open(path, 'wb') as fh:
			fh.write(data)
		print("wrote {} ({} bytes)".format(path, len(data)))


if __name__ == '__main__':
	main()
