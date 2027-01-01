/*
  TinyEXIF.cpp -- A simple ISO C++ library to parse basic EXIF and XMP
                  information from JPEG, TIFF, JPEG XL, PNG and WebP files.

  Copyright (c) 2015-2025 Seacave
  cdc.seacave@gmail.com
  MIT License
*/

#include "TinyEXIF.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cfloat>
#include <ios>
#include <vector>
#include <algorithm>
#include <bitset>
#include <iostream>

#ifndef TINYEXIF_NO_XMP_SUPPORT
#include <tinyxml2.h>
#endif // TINYEXIF_NO_XMP_SUPPORT

#ifdef _MSC_VER
namespace {
    int strcasecmp(const char* a, const char* b) {
        return _stricmp(a, b);
    }
}
#else
#include <string.h>
#endif


#ifndef TINYEXIF_NO_XMP_SUPPORT
// helpers used only by the XMP parser, so a build without it does not warn they are unused
namespace Tools {

	// search string inside a string, case sensitive
	static const char* strrnstr(const char* haystack, const char* needle, size_t len) {
		const size_t needle_len(strlen(needle));
		if (0 == needle_len)
			return haystack;
		if (len <= needle_len)
			return NULL;
		for (size_t i=len-needle_len; i-- > 0; ) {
			if (haystack[0] == needle[0] &&
				0 == strncmp(haystack, needle, needle_len))
				return haystack;
			haystack++;
		}
		return NULL;
	}

	// Check that the XML has a reasonable number of nodes, and of attributes in each element,
	// before tinyxml2 parses it: it compares every attribute with all the previous ones of the
	// element, so 1 MB of them in a single one takes half a minute, and every node takes over
	// 100 bytes, even one written with 3. Real packets have a few hundred nodes, and at most a
	// few hundred attributes in an element. This is a single pass that follows the syntax as
	// tinyxml2 does. It does not validate it: where tinyxml2 would stop with an error, what is
	// counted from there on does not matter.
	static bool isBoundedXML(const char* it, const char* end) {
		const unsigned MAX_NODES = 65536, MAX_ATTRIBUTES = 512;
		static const char* const sections[][2] = {{"?", "?>"}, {"!--", "-->"}, {"![CDATA[", "]]>"}, {"!", ">"}};
		unsigned num_nodes(0);
		while ((it=std::find(it, end, '<')) != end) {
			if (++num_nodes > MAX_NODES)
				return false;
			++it;
			// a declaration, comment, CDATA or DTD goes on to its own terminator
			bool isElement(true);
			for (const char* const (&section)[2]: sections) {
				const size_t length(strlen(section[0]));
				if ((size_t)(end - it) < length || !std::equal(section[0], section[0] + length, it))
					continue;
				it = std::search(it + length, end, section[1], section[1] + strlen(section[1]));
				isElement = false;
				break;
			}
			if (!isElement)
				continue;
			// in the tag of an element, only the value of an attribute can be quoted
			unsigned num_attributes(0);
			for (; it != end && *it != '>'; ++it) {
				if (*it != '"' && *it != '\'')
					continue;
				if (++num_attributes > MAX_ATTRIBUTES)
					return false;
				if ((it=std::find(it + 1, end, *it)) == end)
					return true;
			}
		}
		return true;
	}

	// true if a number was parsed out of 'str' and only whitespace follows it, given the
	// 'end' where strtod() or strtoull() stopped: they parse the longest prefix they can,
	// so "12junk" would read as 12 and "1e/2" as 1/2 instead of being malformed
	static bool isWholeNumber(const char* str, const char* end) {
		if (end == str)
			return false;
		while (isspace((unsigned char)*end))
			++end;
		return *end == '\0';
	}

	// parse a decimal number out of untrusted XMP text; fails unless the whole text is
	// one number, surrounding whitespace aside, on a value out of range, and on the "nan"
	// and "inf" that strtod accepts as well, so that the result is always a finite number
	static bool strToDouble(const char* str, double& value) {
		char* end(NULL);
		errno = 0;
		const double parsed(strtod(str, &end));
		if (!isWholeNumber(str, end) || errno == ERANGE || !std::isfinite(parsed))
			return false;
		value = parsed;
		return true;
	}

	// make sure the given degrees value is between -180 and 180
	static double NormD180(double d) {
		return (d = fmod(d+180.0, 360.0)) < 0 ? d+180.0 : d-180.0;
	}

} // namespace Tools
#endif // TINYEXIF_NO_XMP_SUPPORT


namespace TinyEXIF {

enum JPEG_MARKERS {
	JM_START = 0xFF,
	JM_SOF0  = 0xC0,
	JM_SOF1  = 0xC1,
	JM_SOF2  = 0xC2,
	JM_SOF3  = 0xC3,
	JM_DHT   = 0xC4,
	JM_SOF5  = 0xC5,
	JM_SOF6  = 0xC6,
	JM_SOF7  = 0xC7,
	JM_JPG   = 0xC8,
	JM_SOF9  = 0xC9,
	JM_SOF10 = 0xCA,
	JM_SOF11 = 0xCB,
	JM_DAC   = 0xCC,
	JM_SOF13 = 0xCD,
	JM_SOF14 = 0xCE,
	JM_SOF15 = 0xCF,
	JM_RST0  = 0xD0,
	JM_RST1  = 0xD1,
	JM_RST2  = 0xD2,
	JM_RST3  = 0xD3,
	JM_RST4  = 0xD4,
	JM_RST5  = 0xD5,
	JM_RST6  = 0xD6,
	JM_RST7  = 0xD7,
	JM_SOI   = 0xD8,
	JM_EOI   = 0xD9,
	JM_SOS   = 0xDA,
	JM_DQT	 = 0xDB,
	JM_DNL	 = 0xDC,
	JM_DRI	 = 0xDD,
	JM_DHP	 = 0xDE,
	JM_EXP	 = 0xDF,
	JM_APP0	 = 0xE0,
	JM_APP1  = 0xE1, // EXIF and XMP
	JM_APP2  = 0xE2,
	JM_APP3  = 0xE3,
	JM_APP4  = 0xE4,
	JM_APP5  = 0xE5,
	JM_APP6  = 0xE6,
	JM_APP7  = 0xE7,
	JM_APP8  = 0xE8,
	JM_APP9  = 0xE9,
	JM_APP10 = 0xEA,
	JM_APP11 = 0xEB,
	JM_APP12 = 0xEC,
	JM_APP13 = 0xED, // IPTC
	JM_APP14 = 0xEE,
	JM_APP15 = 0xEF,
	JM_JPG0	 = 0xF0,
	JM_JPG1	 = 0xF1,
	JM_JPG2	 = 0xF2,
	JM_JPG3	 = 0xF3,
	JM_JPG4	 = 0xF4,
	JM_JPG5	 = 0xF5,
	JM_JPG6	 = 0xF6,
	JM_JPG7	 = 0xF7,
	JM_JPG8	 = 0xF8,
	JM_JPG9	 = 0xF9,
	JM_JPG10 = 0xFA,
	JM_JPG11 = 0xFB,
	JM_JPG12 = 0xFC,
	JM_JPG13 = 0xFD,
	JM_COM   = 0xFE
};


// Size of the largest XMP packet parsed, in bytes; that of a camera is a few KB, and a JPEG
// segment holds 64 KB. The memory taken by its XML tree is many times its size.
static const uint32_t MAX_XMP_SIZE = 1024*1024;
// Size of the largest EXIF block parsed out of a JPEG XL, PNG or WebP file, in bytes, both compressed and not
static const uint32_t MAX_EXIF_SIZE = 16*1024*1024;

// Store 'value' in 'field' only if it is finite. Every floating point field must hold
// a finite value or none: inf and NaN from a crafted file would otherwise read back as
// present, since they differ from the DBL_MAX "absent" sentinel, and NaN slips through
// any range check a caller applies, as every comparison with it is false.
static bool AssignFinite(double& field, double value) {
	if (!std::isfinite(value))
		return false;
	field = value;
	return true;
}

// Same as above, for a value that must be positive too, as an accuracy: one of 0 is unknown
static bool AssignPositiveFinite(double& field, double value) {
	return value > 0.0 && AssignFinite(field, value);
}


// Parser helper
class EntryParser {
private:
	const uint8_t* buf;
	const unsigned len;
	const unsigned tiff_header_start;
	const bool alignIntel; // byte order of the file (TIFF header), independent of the host
	unsigned offs; // current offset into buffer
	uint16_t tag, format;
	uint32_t length;
	std::bitset<65536> seenTags; // one bit per possible tag of the current IFD

public:
	EntryParser(const uint8_t* _buf, unsigned _len, unsigned _tiff_header_start, bool _alignIntel)
		: buf(_buf), len(_len), tiff_header_start(_tiff_header_start), alignIntel(_alignIntel), offs(0) {}

	// Every read of buf must be validated by this: does the range [offset, offset+size)
	// lie inside the buffer? Written as a subtraction so the check itself can not
	// overflow, and taking a 64bit offset so that offsets the caller computes from
	// attacker controlled data (base + idx*size) can not wrap around either.
	bool InBounds(uint64_t offset, uint32_t size) const {
		return offset <= len && (uint64_t)len - offset >= size;
	}

	void Init(unsigned _offs) {
		// ParseTag() steps forward by one entry before reading, so start one entry
		// earlier; the wrap-around for _offs < 12 is undone by that same step
		offs = _offs - 12;
		seenTags.reset();
	}

	// Step to the next 12-byte IFD entry and read it;
	// returns false without touching the current entry if it does not fit the buffer
	bool ParseTag() {
		offs  += 12;
		if (!InBounds(offs, 12))
			return false;
		tag    = parse16(buf + offs, alignIntel);
		format = parse16(buf + offs + 2, alignIntel);
		length = parse32(buf + offs + 4, alignIntel);
		return true;
	}

	// Check if the current entry's tag was already seen in this IFD (first occurrence wins).
	// Per TIFF 6.0: "No two entries in the same IFD may have the same Tag."
	bool IsDuplicateTag() {
		if (seenTags.test(tag))
			return true;
		seenTags.set(tag);
		return false;
	}

	const uint8_t* GetBuffer() const { return buf; }
	unsigned GetOffset() const { return offs; }
	bool IsIntelAligned() const { return alignIntel; }
	// a parser over the same buffer and TIFF header, reading in the given byte order
	EntryParser WithByteOrder(bool intel) const {
		return EntryParser(buf, len, tiff_header_start, intel);
	}

	uint16_t GetTag() const { return tag; }
	uint32_t GetLength() const { return length; }
	uint32_t GetData() const { return parse32(buf + offs + 8, alignIntel); }
	// absolute offset of the data this entry points to; 64bit because the data offset
	// is fully attacker controlled and would wrap when added to the header start
	uint64_t GetSubIFD() const { return (uint64_t)tiff_header_start + GetData(); }

	// absolute offset of the values, of 'size' bytes each: in the entry itself if all of them
	// fit in its 4 bytes, and where it points to if not
	uint64_t GetValuesOffset(uint32_t size) const { return (uint64_t)length*size <= 4 ? (uint64_t)offs + 8 : GetSubIFD(); }

	bool IsShort() const { return format == 3; }
	bool IsLong() const { return format == 4; }
	bool IsRational() const { return format == 5 || format == 10; }
	bool IsSRational() const { return format == 10; }
	bool IsFloat() const { return format == 11; }
	bool IsUndefined() const { return format == 7; }
	// tag 700 holds the XMP as BYTE, according to the XMP specification, or as UNDEFINED
	static bool IsXMPFormat(uint16_t format) { return format == 1 || format == 7; }
	bool IsXMP() const { return IsXMPFormat(format); }

	std::string FetchString() const {
		return parseString(buf, length, GetData(), tiff_header_start, len, alignIntel);
	}
	bool Fetch(std::string& val) const {
		if (format != 2 || length == 0)
			return false;
		val = FetchString();
		return true;
	}
	bool Fetch(uint8_t& val) const {
		if ((format != 1 && format != 2 && format != 6) || length == 0)
			return false;
		const uint64_t offset = GetValuesOffset(1);
		if (!InBounds(offset, 1))
			return false;
		val = parse8(buf + (size_t)offset);
		return true;
	}
	bool Fetch(uint16_t& val, uint32_t idx = 0) const {
		if (!IsShort() || length <= idx)
			return false;
		const uint64_t offset = GetValuesOffset(2) + (uint64_t)idx*2;
		if (!InBounds(offset, 2))
			return false;
		val = parse16(buf + (size_t)offset, alignIntel);
		return true;
	}
	bool Fetch(uint32_t& val) const {
		if (!IsLong() || length == 0)
			return false;
		const uint64_t offset = GetValuesOffset(4);
		if (!InBounds(offset, 4))
			return false;
		val = parse32(buf + (size_t)offset, alignIntel);
		return true;
	}
	bool Fetch(float& val) const {
		if (!IsFloat() || length == 0)
			return false;
		const uint64_t offset = GetValuesOffset(4);
		if (!InBounds(offset, 4))
			return false;
		// a FLOAT is raw IEEE 754 bits, so the file can encode inf or NaN directly
		const float value(parseFloat(buf + (size_t)offset, alignIntel));
		if (!std::isfinite(value))
			return false;
		val = value;
		return true;
	}
	bool Fetch(double& val) const {
		if (!IsRational() || length == 0)
			return false;
		const uint64_t offset = GetSubIFD();
		if (!InBounds(offset, 8))
			return false;
		val = parseRational(buf + (size_t)offset, alignIntel, IsSRational());
		return true;
	}
	// Fetch a rational that must be in the range [0, max]; one with a zero denominator, which
	// Fetch() reads as 0, fails too, so that it is not taken for a valid 0
	bool FetchUpTo(double max, double& val) const {
		double value(0);
		const uint64_t offset = GetSubIFD();
		if (!Fetch(value) || parse32(buf + (size_t)offset + 4, alignIntel) == 0 || value < 0 || value > max)
			return false;
		val = value;
		return true;
	}
	bool Fetch(double& val, uint32_t idx) const {
		if (!IsRational() || length <= idx)
			return false;
		const uint64_t offset = GetSubIFD() + (uint64_t)idx*8;
		if (!InBounds(offset, 8))
			return false;
		val = parseRational(buf + (size_t)offset, alignIntel, IsSRational());
		return true;
	}

	// Fetch a value stored as type T into a member of a different type, e.g. an
	// image width written as SHORT instead of LONG; like Fetch(), it leaves 'val'
	// untouched when the entry is not a T. The temporary is initialized so that no
	// compiler has to prove Fetch() wrote it before it is read (gcc 16 can not, #30).
	template <typename T, typename V>
	bool FetchAs(V& val) const {
		T stored = T();
		if (!Fetch(stored))
			return false;
		val = (V)stored;
		return true;
	}

public:
	static uint8_t parse8(const uint8_t* buf) {
		return buf[0];
	}
	static uint16_t parse16(const uint8_t* buf, bool intel) {
		if (intel)
			return ((uint16_t)buf[1]<<8) | buf[0];
		return ((uint16_t)buf[0]<<8) | buf[1];
	}
	static uint32_t parse32(const uint8_t* buf, bool intel) {
		if (intel)
			return ((uint32_t)buf[3]<<24) |
				((uint32_t)buf[2]<<16) |
				((uint32_t)buf[1]<<8)  |
				buf[0];
		return ((uint32_t)buf[0]<<24) |
			((uint32_t)buf[1]<<16) |
			((uint32_t)buf[2]<<8)  |
			buf[3];
	}
	static uint64_t parse64(const uint8_t* buf, bool intel) {
		const uint64_t first(parse32(buf, intel)), second(parse32(buf + 4, intel));
		return intel ? (second<<32) | first : (first<<32) | second;
	}
	static float parseFloat(const uint8_t* buf, bool intel) {
		union {
			uint32_t i;
			float f;
		} i2f;
		i2f.i = parse32(buf, intel);
		return i2f.f;
	}
	static double parseRational(const uint8_t* buf, bool intel, bool isSigned) {
		const uint32_t denominator = parse32(buf+4, intel);
		if (denominator == 0)
			return 0.0;
		const uint32_t numerator = parse32(buf, intel);
		return isSigned ?
			(double)(int32_t)numerator/(double)(int32_t)denominator :
			(double)numerator/(double)denominator;
	}
	static std::string parseString(const uint8_t* buf,
		unsigned num_components,
		unsigned data,
		unsigned base,
		unsigned len,
		bool intel)
	{
		std::string value;
		// num_components is a raw attacker controlled count and FetchString() passes
		// it through unchecked, so reject zero here rather than at the callers: below,
		// num_components-1 is an unsigned expression that would wrap to 0xffffffff and
		// index that far past value.data(), then resize() to 4GiB if the byte read is 0
		if (num_components == 0)
			return value;
		if (num_components <= 4) {
			value.resize(num_components);
			char j = intel ? 0 : 24;
			char j_m = intel ? -8 : 8;
			for (unsigned i=0; i<num_components; ++i, j -= j_m)
				value[i] = (data >> j) & 0xff;
			if (value[num_components-1] == '\0')
				value.resize(num_components-1);
		} else
		if ((uint64_t)base+data+num_components <= (uint64_t)len) {
			const char* const sz((const char*)buf+base+data);
			unsigned num(0);
			while (num < num_components && sz[num] != '\0')
				++num;
			while (num && sz[num-1] == ' ')
				--num;
			value.assign(sz, num);
		}
		return value;
	}
};


// Constructors
EXIFInfo::EXIFInfo() : Fields(FIELD_NA) {
}
EXIFInfo::EXIFInfo(EXIFStream& stream) {
	parseFrom(stream);
}
EXIFInfo::EXIFInfo(std::istream& stream) {
	parseFrom(stream);
}
EXIFInfo::EXIFInfo(const uint8_t* data, unsigned length) {
	parseFrom(data, length);
}


// Number of 64bit words needed to store one presence bit per FieldID
static const size_t FIELD_ID_WORDS = ((size_t)FIELD_ID_COUNT + 63) / 64;

// Name of every field, in FieldID order: the path of the member it fills
static const char* const g_FieldNames[] = {
	"ImageWidth",
	"ImageHeight",
	"RelatedImageWidth",
	"RelatedImageHeight",
	"ImageDescription",
	"Make",
	"Model",
	"SerialNumber",
	"Orientation",
	"XResolution",
	"YResolution",
	"ResolutionUnit",
	"BitsPerSample",
	"Software",
	"DateTime",
	"DateTimeOriginal",
	"DateTimeDigitized",
	"SubSecTimeOriginal",
	"Copyright",
	"ExposureTime",
	"FNumber",
	"ExposureProgram",
	"ISOSpeedRatings",
	"ShutterSpeedValue",
	"ApertureValue",
	"BrightnessValue",
	"ExposureBiasValue",
	"SubjectDistance",
	"FocalLength",
	"Flash",
	"MeteringMode",
	"LightSource",
	"ProjectionType",
	"SubjectArea",
	"Calibration.FocalLength",
	"Calibration.OpticalCenterX",
	"Calibration.OpticalCenterY",
	"Distortion.DewarpFlag",
	"Distortion.K1",
	"Distortion.K2",
	"Distortion.P1",
	"Distortion.P2",
	"Distortion.K3",
	"LensInfo.FStopMin",
	"LensInfo.FStopMax",
	"LensInfo.FocalLengthMin",
	"LensInfo.FocalLengthMax",
	"LensInfo.DigitalZoomRatio",
	"LensInfo.FocalLengthIn35mm",
	"LensInfo.FocalPlaneXResolution",
	"LensInfo.FocalPlaneYResolution",
	"LensInfo.FocalPlaneResolutionUnit",
	"LensInfo.Make",
	"LensInfo.Model",
	"GeoLocation.Latitude",
	"GeoLocation.Longitude",
	"GeoLocation.Altitude",
	"GeoLocation.AltitudeRef",
	"GeoLocation.RelativeAltitude",
	"GeoLocation.RollDegree",
	"GeoLocation.PitchDegree",
	"GeoLocation.YawDegree",
	"GeoLocation.SpeedX",
	"GeoLocation.SpeedY",
	"GeoLocation.SpeedZ",
	"GeoLocation.AccuracyXY",
	"GeoLocation.AccuracyZ",
	"GeoLocation.GPSDOP",
	"GeoLocation.GPSDifferential",
	"GeoLocation.GPSMapDatum",
	"GeoLocation.GPSTimeStamp",
	"GeoLocation.GPSDateStamp",
	"GeoLocation.LatComponents.direction",
	"GeoLocation.LonComponents.direction",
	"GPano.PosePitchDegrees",
	"GPano.PoseRollDegrees",
	"GPano.PoseHeadingDegrees",
	"GPano.ProjectionType",
	"GPano.CroppedAreaImageWidthPixels",
	"GPano.CroppedAreaImageHeightPixels",
	"GPano.FullPanoWidthPixels",
	"GPano.FullPanoHeightPixels",
	"GPano.CroppedAreaLeftPixels",
	"GPano.CroppedAreaTopPixels",
	"MicroVideo.HasMicroVideo",
	"MicroVideo.MicroVideoVersion",
	"MicroVideo.MicroVideoOffset",
	"MicroVideo.HasMotionPhoto",
	"MicroVideo.MotionPhotoLength",
	"MicroVideo.MotionPhotoMime",
	"MaxApertureValue",
	"MPImages",
	"CompressedEXIF",
	"CompressedXMP",
	"GeoLocation.GPSImgDirection",
	"GeoLocation.GPSImgDirectionRef",
	"GeoLocation.GPSSpeed",
	"GeoLocation.GPSSpeedRef",
	"GeoLocation.GPSTrack",
	"GeoLocation.GPSTrackRef",
	"GeoLocation.RtkFlag",
	"ShutterType",
};
static_assert(sizeof(g_FieldNames)/sizeof(g_FieldNames[0]) == (size_t)FIELD_ID_COUNT,
	"g_FieldNames must have exactly one entry per FieldID");

const char* FieldName(FieldID id) {
	const unsigned pos((unsigned)id);
	return pos < (unsigned)FIELD_ID_COUNT ? g_FieldNames[pos] : "";
}

bool EXIFInfo::HasField(FieldID id) const {
	const unsigned pos((unsigned)id);
	if (pos >= (unsigned)FIELD_ID_COUNT)
		return false;
	const size_t word(pos/64);
	// the bitset is only allocated once something is stored in it, so a parse
	// that found nothing at all (or no parse at all) leaves it empty
	return word < FieldsPresent.size() &&
		(FieldsPresent[word] & ((uint64_t)1 << (pos%64))) != 0;
}

std::vector<FieldID> EXIFInfo::GetFields() const {
	std::vector<FieldID> fields;
	for (unsigned pos=0; pos<(unsigned)FIELD_ID_COUNT; ++pos)
		if (HasField((FieldID)pos))
			fields.push_back((FieldID)pos);
	return fields;
}

void EXIFInfo::SetField(FieldID id) {
	const unsigned pos((unsigned)id);
	if (pos >= (unsigned)FIELD_ID_COUNT)
		return;
	// parseFromEXIFSegment()/parseFromXMPSegment() may be called directly, without
	// the clear() that parseFrom() does, so the storage is allocated on demand
	if (FieldsPresent.size() < FIELD_ID_WORDS)
		FieldsPresent.resize(FIELD_ID_WORDS, 0);
	FieldsPresent[pos/64] |= (uint64_t)1 << (pos%64);
}

bool EXIFInfo::SetFieldIf(FieldID id, bool fetched) {
	if (fetched)
		SetField(id);
	return fetched;
}


// Parse tag as Image IFD
void EXIFInfo::parseIFDImage(EntryParser& parser, uint64_t& exif_sub_ifd_offset, uint64_t& gps_sub_ifd_offset) {
	switch (parser.GetTag()) {
	case 0x0102:
		// Bits per sample: one value per channel, of which the first is taken
		SetFieldIf(FIELD_ID_BitsPerSample, parser.Fetch(BitsPerSample));
		break;

	case 0x010e:
		// Image description
		SetFieldIf(FIELD_ID_ImageDescription, parser.Fetch(ImageDescription));
		break;

	case 0x010f:
		// Camera maker
		SetFieldIf(FIELD_ID_Make, parser.Fetch(Make));
		break;

	case 0x0110:
		// Camera model
		SetFieldIf(FIELD_ID_Model, parser.Fetch(Model));
		break;

	case 0x0112:
		// Orientation of image
		SetFieldIf(FIELD_ID_Orientation, parser.Fetch(Orientation));
		break;

	case 0x011a:
		// XResolution 
		SetFieldIf(FIELD_ID_XResolution, parser.Fetch(XResolution));
		break;

	case 0x011b:
		// YResolution 
		SetFieldIf(FIELD_ID_YResolution, parser.Fetch(YResolution));
		break;

	case 0x0128:
		// Resolution Unit
		SetFieldIf(FIELD_ID_ResolutionUnit, parser.Fetch(ResolutionUnit));
		break;

	case 0x0131:
		// Software used for image
		SetFieldIf(FIELD_ID_Software, parser.Fetch(Software));
		break;

	case 0x0132:
		// EXIF/TIFF date/time of image modification
		SetFieldIf(FIELD_ID_DateTime, parser.Fetch(DateTime));
		break;

	case 0x1001:
		// Original Image width (LONG or SHORT)
		SetFieldIf(FIELD_ID_RelatedImageWidth, parser.Fetch(RelatedImageWidth) || parser.FetchAs<uint16_t>(RelatedImageWidth));
		break;

	case 0x1002:
		// Original Image height (LONG or SHORT)
		SetFieldIf(FIELD_ID_RelatedImageHeight, parser.Fetch(RelatedImageHeight) || parser.FetchAs<uint16_t>(RelatedImageHeight));
		break;

	case 0x8298:
		// Copyright information
		SetFieldIf(FIELD_ID_Copyright, parser.Fetch(Copyright));
		break;

	case 0x8769:
		// EXIF SubIFD offset
		exif_sub_ifd_offset = parser.GetSubIFD();
		break;

	case 0x8825:
		// GPS IFS offset
		gps_sub_ifd_offset = parser.GetSubIFD();
		break;

	default:
		// Try to parse as EXIF tag, as some images store them in here
		parseIFDExif(parser);
		break;
	}
}

// Parse tag as Exif IFD
void EXIFInfo::parseIFDExif(EntryParser& parser) {
	switch (parser.GetTag()) {
	case 0x02bc:
#ifndef TINYEXIF_NO_XMP_SUPPORT
		// XMP Metadata (Adobe technote 9-14-02): IFD0 and the EXIF SubIFD are each read once
		// per EXIF segment and repeated tags are skipped, so this runs at most twice per
		// segment, and not at all once XMP was parsed from an earlier segment; the limit is
		// that of a JPEG segment, for the blocks from other files, which can be larger
		if (parser.IsXMP() && parser.GetLength() <= UINT16_MAX && !(Fields & FIELD_XMP)) {
			const std::string strXML(parser.FetchString());
			if (parseFromXMPSegmentXML(strXML.c_str(), (unsigned)strXML.length()) == PARSE_SUCCESS)
				Fields |= FIELD_XMP;
		}
#endif // TINYEXIF_NO_XMP_SUPPORT
		break;

	case 0x829a:
		// Exposure time in seconds
		SetFieldIf(FIELD_ID_ExposureTime, parser.Fetch(ExposureTime));
		break;

	case 0x829d:
		// FNumber
		SetFieldIf(FIELD_ID_FNumber, parser.Fetch(FNumber));
		break;

	case 0x8822:
		// Exposure Program
		SetFieldIf(FIELD_ID_ExposureProgram, parser.Fetch(ExposureProgram));
		break;

	case 0x8827:
		// ISO Speed Rating
		SetFieldIf(FIELD_ID_ISOSpeedRatings, parser.Fetch(ISOSpeedRatings));
		break;

	case 0x9003:
		// Original date and time
		SetFieldIf(FIELD_ID_DateTimeOriginal, parser.Fetch(DateTimeOriginal));
		break;

	case 0x9004:
		// Digitization date and time
		SetFieldIf(FIELD_ID_DateTimeDigitized, parser.Fetch(DateTimeDigitized));
		break;

	case 0x9201: {
		// Shutter speed value, converted from APEX to seconds
		// the conversion only runs on a value that was really fetched: applied to the
		// untouched 0 it would yield a plausible 1s; and its result is only kept when
		// finite: an APEX value far outside any camera's range underflows exp() to 0
		double apex(0);
		SetFieldIf(FIELD_ID_ShutterSpeedValue, parser.Fetch(apex) && AssignFinite(ShutterSpeedValue, 1.0/exp(apex*log(2))));
		break;
	}

	case 0x9202: {
		// Aperture value, converted from APEX to an f-number
		// as above: the untouched 0 would convert to a plausible f/1, and an APEX
		// value far outside any lens's range overflows exp() to inf
		double apex(0);
		SetFieldIf(FIELD_ID_ApertureValue, parser.Fetch(apex) && AssignFinite(ApertureValue, exp(apex*log(2)*0.5)));
		break;
	}

	case 0x9205: {
		// Max aperture value, the widest aperture of the lens, converted from APEX
		// to an f-number exactly like ApertureValue above
		double apex(0);
		SetFieldIf(FIELD_ID_MaxApertureValue, parser.Fetch(apex) && AssignFinite(MaxApertureValue, exp(apex*log(2)*0.5)));
		break;
	}

	case 0x9203:
		// Brightness value
		SetFieldIf(FIELD_ID_BrightnessValue, parser.Fetch(BrightnessValue));
		break;

	case 0x9204:
		// Exposure bias value 
		SetFieldIf(FIELD_ID_ExposureBiasValue, parser.Fetch(ExposureBiasValue));
		break;

	case 0x9206:
		// Subject distance
		SetFieldIf(FIELD_ID_SubjectDistance, parser.Fetch(SubjectDistance));
		break;

	case 0x9207:
		// Metering mode
		SetFieldIf(FIELD_ID_MeteringMode, parser.Fetch(MeteringMode));
		break;

	case 0x9208:
		// Light source
		SetFieldIf(FIELD_ID_LightSource, parser.Fetch(LightSource));
		break;

	case 0x9209:
		// Flash info
		SetFieldIf(FIELD_ID_Flash, parser.Fetch(Flash));
		break;

	case 0x920a:
		// Focal length
		SetFieldIf(FIELD_ID_FocalLength, parser.Fetch(FocalLength));
		break;

	case 0x9214:
		// Subject area: 2, 3, or 4 coordinates per EXIF 2.32
		if (parser.IsShort() && parser.GetLength() >= 2 && parser.GetLength() <= 4) {
			// GetLength() is an attacker-controlled count; validate the whole array
			// fits the buffer before sizing the vector to match it, rather than
			// resizing first and relying on the per-element Fetch() bounds check
			const uint64_t dataSize = (uint64_t)parser.GetLength()*2;
			if (dataSize <= UINT32_MAX && parser.InBounds(parser.GetValuesOffset(2), (uint32_t)dataSize)) {
				SubjectArea.resize(parser.GetLength());
				for (uint32_t i=0; i<parser.GetLength(); ++i)
					SetFieldIf(FIELD_ID_SubjectArea, parser.Fetch(SubjectArea[i], i));
			}
		}
		break;

	case 0x927c:
		// MakerNote
		parseIFDMakerNote(parser);
		break;

	case 0x9291:
		// Fractions of seconds for DateTimeOriginal
		SetFieldIf(FIELD_ID_SubSecTimeOriginal, parser.Fetch(SubSecTimeOriginal));
		break;

	case 0xa002:
		// EXIF Image width (LONG or SHORT)
		SetFieldIf(FIELD_ID_ImageWidth, parser.Fetch(ImageWidth) || parser.FetchAs<uint16_t>(ImageWidth));
		break;

	case 0xa003:
		// EXIF Image height (LONG or SHORT)
		SetFieldIf(FIELD_ID_ImageHeight, parser.Fetch(ImageHeight) || parser.FetchAs<uint16_t>(ImageHeight));
		break;

	case 0xa20e:
		// Focal plane X resolution
		SetFieldIf(FIELD_ID_LensInfo_FocalPlaneXResolution, parser.Fetch(LensInfo.FocalPlaneXResolution));
		break;

	case 0xa20f:
		// Focal plane Y resolution
		SetFieldIf(FIELD_ID_LensInfo_FocalPlaneYResolution, parser.Fetch(LensInfo.FocalPlaneYResolution));
		break;

	case 0xa210:
		// Focal plane resolution unit
		SetFieldIf(FIELD_ID_LensInfo_FocalPlaneResolutionUnit, parser.Fetch(LensInfo.FocalPlaneResolutionUnit));
		break;

	case 0xa215:
		// Exposure Index and ISO Speed Rating are often used interchangeably;
		// converting a double that uint16_t can not represent is undefined behavior,
		// so a negative index is rejected and a large one clamped, as EXIF does for ISO
		if (ISOSpeedRatings == 0) {
			double ExposureIndex(0);
			if (parser.Fetch(ExposureIndex) && ExposureIndex >= 0) {
				ISOSpeedRatings = (uint16_t)std::min(ExposureIndex, (double)UINT16_MAX);
				SetField(FIELD_ID_ISOSpeedRatings);
			}
		}
		break;

	case 0xa404:
		// Digital Zoom Ratio
		SetFieldIf(FIELD_ID_LensInfo_DigitalZoomRatio, parser.Fetch(LensInfo.DigitalZoomRatio));
		break;

	case 0xa405:
		// Focal length in 35mm film (SHORT per EXIF, RATIONAL in some files)
		SetFieldIf(FIELD_ID_LensInfo_FocalLengthIn35mm, parser.Fetch(LensInfo.FocalLengthIn35mm) || parser.FetchAs<uint16_t>(LensInfo.FocalLengthIn35mm));
		break;

	case 0xa431:
		// Serial number of the camera
		SetFieldIf(FIELD_ID_SerialNumber, parser.Fetch(SerialNumber));
		break;

	case 0xa432:
		// Focal length and FStop.
		if (SetFieldIf(FIELD_ID_LensInfo_FocalLengthMin, parser.Fetch(LensInfo.FocalLengthMin, 0)))
			if (SetFieldIf(FIELD_ID_LensInfo_FocalLengthMax, parser.Fetch(LensInfo.FocalLengthMax, 1)))
				if (SetFieldIf(FIELD_ID_LensInfo_FStopMin, parser.Fetch(LensInfo.FStopMin, 2)))
					SetFieldIf(FIELD_ID_LensInfo_FStopMax, parser.Fetch(LensInfo.FStopMax, 3));
		break;

	case 0xa433:
		// Lens make.
		SetFieldIf(FIELD_ID_LensInfo_Make, parser.Fetch(LensInfo.Make));
		break;

	case 0xa434:
		// Lens model.
		SetFieldIf(FIELD_ID_LensInfo_Model, parser.Fetch(LensInfo.Model));
		break;
	}
}

// Parse tag as MakerNote IFD
void EXIFInfo::parseIFDMakerNote(EntryParser& exif) {
	if (0 != strcasecmp(Make.c_str(), "DJI"))
		return;
	// the MakerNote is a full IFD of its own: entry count followed by 12-byte entries,
	// none of which the tag's own length field is allowed to vouch for
	const uint64_t off = exif.GetSubIFD();
	if (!exif.InBounds(off, 4))
		return;
	// it is walked by a parser of its own, as its byte order can differ from the EXIF
	// one: DJI writes it little-endian, and a tool rewriting the EXIF in Motorola order
	// copies this opaque blob unchanged; the right order is the one in which the first
	// entry reads as tag 1, the "DJI" make
	const uint8_t* const note(exif.GetBuffer() + (size_t)off);
	EntryParser parser(exif.WithByteOrder(EntryParser::parse16(note + 2, true) == 1));
	int num_entries = EntryParser::parse16(note, parser.IsIntelAligned());
	if (uint32_t(2 + 12 * num_entries) > exif.GetLength())
		return;
	if (!parser.InBounds(off+2, 12*(uint32_t)num_entries))
		return;
	parser.Init((unsigned)(off+2));
	if (!parser.ParseTag())
		return;
	--num_entries;
	std::string maker;
	if (parser.GetTag() == 1 && parser.Fetch(maker)) {
		if (0 == strcasecmp(maker.c_str(), "DJI")) {
			while (--num_entries >= 0) {
				if (!parser.ParseTag())
					break;
				if (parser.IsDuplicateTag())
					continue;
				switch (parser.GetTag()) {
				case 3:
					// SpeedX
					SetFieldIf(FIELD_ID_GeoLocation_SpeedX, parser.FetchAs<float>(GeoLocation.SpeedX));
					break;

				case 4:
					// SpeedY
					SetFieldIf(FIELD_ID_GeoLocation_SpeedY, parser.FetchAs<float>(GeoLocation.SpeedY));
					break;

				case 5:
					// SpeedZ
					SetFieldIf(FIELD_ID_GeoLocation_SpeedZ, parser.FetchAs<float>(GeoLocation.SpeedZ));
					break;

				case 9:
					// Camera Pitch
					SetFieldIf(FIELD_ID_GeoLocation_PitchDegree, parser.FetchAs<float>(GeoLocation.PitchDegree));
					break;

				case 10:
					// Camera Yaw
					SetFieldIf(FIELD_ID_GeoLocation_YawDegree, parser.FetchAs<float>(GeoLocation.YawDegree));
					break;

				case 11:
					// Camera Roll
					SetFieldIf(FIELD_ID_GeoLocation_RollDegree, parser.FetchAs<float>(GeoLocation.RollDegree));
					break;
				}
			}
		}
	}
}

// GPS IFD tags 1 to 6: latitude, longitude and altitude, each with its reference
static bool IsGPSPositionTag(uint16_t tag) {
	return tag >= 1 && tag <= 6;
}

// True if the GPS IFD whose entries start at 'offs' has GPSStatus 'V': the receiver
// reports its measurement void, i.e. it had no fix. Cameras still write the position
// tags then, usually all zeros, which would place the image at 0N 0E; so the caller
// skips them, leaving the position absent instead of wrong.
static bool IsGPSMeasurementVoid(EntryParser& parser, unsigned offs, unsigned num_entries) {
	std::string status;
	parser.Init(offs);
	while (num_entries-- > 0 && parser.ParseTag())
		if (parser.GetTag() == 9 && parser.Fetch(status))
			return status == "V";
	return false;
}

// Length in meters/second of the unit GPSSpeed is stored in, given by GPSSpeedRef, which can
// be anywhere in the GPS IFD whose entries start at 'offs': km/h if there is none, as EXIF
// defines, and 0 if it is not valid. Only the first entry of the tag counts.
static double FindGPSSpeedUnit(EntryParser& parser, unsigned offs, unsigned num_entries) {
	uint8_t ref('K');
	parser.Init(offs);
	while (num_entries-- > 0 && parser.ParseTag()) {
		if (parser.GetTag() == 12) {
			if (!parser.Fetch(ref))
				return 0;
			break;
		}
	}
	switch (toupper(ref)) {
	case 'K': return 1000.0 / 3600; // km/h
	case 'M': return 1609.344 / 3600; // mph
	case 'N': return 1852.0 / 3600; // knots
	}
	return 0;
}

// Parse tag as GPS IFD
void EXIFInfo::parseIFDGPS(EntryParser& parser, double speedUnit) {
	switch (parser.GetTag()) {
	case 1:
		// GPS north or south
		SetFieldIf(FIELD_ID_GeoLocation_LatComponents_direction, parser.Fetch(GeoLocation.LatComponents.direction));
		break;

	case 2:
		// GPS latitude
		// the components are what parseCoords() turns into GeoLocation.Latitude,
		// so they mark that field rather than one enumerator each
		if (parser.IsRational() && parser.GetLength() == 3) {
			SetFieldIf(FIELD_ID_GeoLocation_Latitude, parser.Fetch(GeoLocation.LatComponents.degrees, 0));
			SetFieldIf(FIELD_ID_GeoLocation_Latitude, parser.Fetch(GeoLocation.LatComponents.minutes, 1));
			SetFieldIf(FIELD_ID_GeoLocation_Latitude, parser.Fetch(GeoLocation.LatComponents.seconds, 2));
		}
		break;

	case 3:
		// GPS east or west
		SetFieldIf(FIELD_ID_GeoLocation_LonComponents_direction, parser.Fetch(GeoLocation.LonComponents.direction));
		break;

	case 4:
		// GPS longitude
		if (parser.IsRational() && parser.GetLength() == 3) {
			SetFieldIf(FIELD_ID_GeoLocation_Longitude, parser.Fetch(GeoLocation.LonComponents.degrees, 0));
			SetFieldIf(FIELD_ID_GeoLocation_Longitude, parser.Fetch(GeoLocation.LonComponents.minutes, 1));
			SetFieldIf(FIELD_ID_GeoLocation_Longitude, parser.Fetch(GeoLocation.LonComponents.seconds, 2));
		}
		break;

	case 5:
		// GPS altitude reference (below or above sea level)
		SetFieldIf(FIELD_ID_GeoLocation_AltitudeRef, parser.FetchAs<uint8_t>(GeoLocation.AltitudeRef));
		break;

	case 6:
		// GPS altitude
		SetFieldIf(FIELD_ID_GeoLocation_Altitude, parser.Fetch(GeoLocation.Altitude));
		break;

	case 7:
		// GPS timestamp
		if (parser.IsRational() && parser.GetLength() == 3) {
			// Fetch() leaves its out-parameter untouched when the bounds check
			// rejects the offset, so the three are initialized and all three must
			// succeed: hour, minute and second are one logical value and a partial
			// timestamp is not a timestamp
			double h(0), m(0), s(0);
			if (parser.Fetch(h, 0) && parser.Fetch(m, 1) && parser.Fetch(s, 2)) {
				char buffer[256];
				snprintf(buffer, 256, "%g %g %g", h, m, s);
				GeoLocation.GPSTimeStamp = buffer;
				SetField(FIELD_ID_GeoLocation_GPSTimeStamp);
			}
		}
		break;

	case 11:
		// Indicates the GPS DOP (data degree of precision)
		SetFieldIf(FIELD_ID_GeoLocation_GPSDOP, parser.Fetch(GeoLocation.GPSDOP));
		break;

	case 12:
		// GPS speed unit: 'K' for km/h, 'M' for mph, 'N' for knots
		SetFieldIf(FIELD_ID_GeoLocation_GPSSpeedRef, parser.Fetch(GeoLocation.GPSSpeedRef));
		break;

	case 13:
		// Speed of the GPS receiver
		if (speedUnit > 0 && SetFieldIf(FIELD_ID_GeoLocation_GPSSpeed, parser.FetchUpTo(UINT32_MAX, GeoLocation.GPSSpeed)))
			GeoLocation.GPSSpeed *= speedUnit;
		break;

	case 14:
		// Reference of the direction of movement: 'T' for true north, 'M' for magnetic north
		SetFieldIf(FIELD_ID_GeoLocation_GPSTrackRef, parser.Fetch(GeoLocation.GPSTrackRef));
		break;

	case 15:
		// Direction of movement of the GPS receiver
		SetFieldIf(FIELD_ID_GeoLocation_GPSTrack, parser.FetchUpTo(360, GeoLocation.GPSTrack));
		break;

	case 16:
		// Reference of the direction of the image: 'T' for true north, 'M' for magnetic north
		SetFieldIf(FIELD_ID_GeoLocation_GPSImgDirectionRef, parser.Fetch(GeoLocation.GPSImgDirectionRef));
		break;

	case 17:
		// Direction of the image when it was captured
		SetFieldIf(FIELD_ID_GeoLocation_GPSImgDirection, parser.FetchUpTo(360, GeoLocation.GPSImgDirection));
		break;

	case 18:
		// GPS geodetic survey data
		SetFieldIf(FIELD_ID_GeoLocation_GPSMapDatum, parser.Fetch(GeoLocation.GPSMapDatum));
		break;

	case 29:
		// GPS date-stamp
		SetFieldIf(FIELD_ID_GeoLocation_GPSDateStamp, parser.Fetch(GeoLocation.GPSDateStamp));
		break;

	case 30:
		// GPS differential indicates whether differential correction is applied to the GPS receiver
		SetFieldIf(FIELD_ID_GeoLocation_GPSDifferential, parser.Fetch(GeoLocation.GPSDifferential));
		break;

	case 31: {
		// GPS horizontal positioning error; an XMP read before it can have a better accuracy
		double error(0);
		if (!HasField(FIELD_ID_GeoLocation_AccuracyXY))
			SetFieldIf(FIELD_ID_GeoLocation_AccuracyXY, parser.Fetch(error) && AssignPositiveFinite(GeoLocation.AccuracyXY, error));
		break; }
	}
}


//
// Scans the segments up to the image data for the metadata ones: the JM_APP1 EXIF and
// XMP segments, parsed by parseFromEXIFSegment() and parseFromXMPSegment(), and the
// JM_APP2 MPF index, parsed by parseFromMPFSegment()
//
int EXIFInfo::parseFrom(EXIFStream& input) {
	clear();
	if (!input.IsValid())
		return PARSE_INVALID_JPEG;

	// Counts the bytes consumed, which gives the offset of every segment in the stream:
	// the MPF index locates each image relative to its own segment
	class EXIFStreamCounter : public EXIFStream {
	public:
		explicit EXIFStreamCounter(EXIFStream& stream)
			: stream(stream), position(0) {}
		bool IsValid() const override {
			return stream.IsValid();
		}
		const uint8_t* GetBuffer(unsigned desiredLength) override {
			const uint8_t* const buf(stream.GetBuffer(desiredLength));
			if (buf != NULL)
				position += desiredLength;
			return buf;
		}
		bool SkipBuffer(unsigned desiredLength) override {
			if (!stream.SkipBuffer(desiredLength))
				return false;
			position += desiredLength;
			return true;
		}
		uint64_t GetPosition() const {
			return position;
		}
	private:
		EXIFStream& stream;
		uint64_t position;
	} stream(input);

	// Sanity check: all JPEG files start with 0xFFD8 and end with 0xFFD9
	// This check also ensures that the user has supplied a correct value for len.
	const uint8_t* buf(stream.GetBuffer(2));
	if (buf == NULL || buf[0] != JM_START || buf[1] != JM_SOI)
		return PARSE_INVALID_JPEG;

	// Scan the segments, reading the length that starts each one.
	// Exit once the EXIF, XMP and MPF sections were all parsed.
	struct APP1S {
		uint32_t& val;
		inline APP1S(uint32_t& v) : val(v) {}
		inline operator uint32_t () const { return val; }
		inline operator uint32_t& () { return val; }
		inline int operator () (int code=PARSE_ABSENT_DATA) const { return val&FIELD_ALL ? (int)PARSE_SUCCESS : code; }
	} app1s(Fields);
	bool hasEXIF(false);
	bool hasXMP(false);
	while (!(hasEXIF && (hasXMP || (app1s & FIELD_XMP)) && HasField(FIELD_ID_MPImages)) && (buf=stream.GetBuffer(2)) != NULL) {
		// find next marker;
		// in cases of markers appended after the compressed data,
		// optional JM_START fill bytes may precede the marker
		if (*buf++ != JM_START)
			break;
		uint8_t marker;
		while ((marker=buf[0]) == JM_START && (buf=stream.GetBuffer(1)) != NULL);
		// select marker
		switch (marker) {
		case 0x00:
		case 0x01:
		case JM_START:
		case JM_RST0:
		case JM_RST1:
		case JM_RST2:
		case JM_RST3:
		case JM_RST4:
		case JM_RST5:
		case JM_RST6:
		case JM_RST7:
		case JM_SOI:
			continue; // a marker without a segment
		case JM_SOS: // start of stream: and we're done
		case JM_EOI: // no data? not good
			return app1s();
		}
		uint16_t sectionLength;
		if ((buf=stream.GetBuffer(2)) == NULL ||
			(sectionLength=EntryParser::parse16(buf, false)) <= 2)
			return app1s(PARSE_INVALID_JPEG);
		sectionLength -= 2; // the length counts its own 2 bytes
		switch (marker) {
		case JM_APP1:
			// EXIF or XMP; once both were found, the scan only goes on for MPF
			// and any further EXIF or XMP is skipped
			if (hasEXIF && (hasXMP || (app1s & FIELD_XMP)))
				break;
			if ((buf=stream.GetBuffer(sectionLength)) == NULL)
				return app1s(PARSE_INVALID_JPEG);
			if (!hasEXIF) {
				const int ret = parseFromEXIFSegment(buf, sectionLength);
				if (ret == PARSE_SUCCESS) {
					hasEXIF = true;
					app1s |= FIELD_EXIF;
					continue;
				}
				if (ret != PARSE_ABSENT_DATA)
					return app1s(ret); // some error
			}
#ifndef TINYEXIF_NO_XMP_SUPPORT
			if (!hasXMP && !(app1s & FIELD_XMP)) {
				const int ret = parseFromXMPSegment(buf, sectionLength);
				if (ret == PARSE_SUCCESS) {
					hasXMP = true;
					app1s |= FIELD_XMP;
					continue;
				}
				if (ret != PARSE_ABSENT_DATA)
					return app1s(ret); // some error
				if (sectionLength >= 29 && std::equal(buf, buf+29, "http://ns.adobe.com/xap/1.0/\0"))
					hasXMP = true;
			}
#endif // TINYEXIF_NO_XMP_SUPPORT
			continue;
		case JM_APP2:
			// MPF; the first index found is used, and the other APP2 segments,
			// e.g. ICC profiles, are skipped without being read
			if (HasField(FIELD_ID_MPImages) || sectionLength <= 4)
				break;
			if ((buf=stream.GetBuffer(4)) == NULL)
				return app1s(PARSE_INVALID_JPEG);
			sectionLength -= 4;
			if (!std::equal(buf, buf+4, "MPF"))
				break;
			if ((buf=stream.GetBuffer(sectionLength)) == NULL)
				return app1s(PARSE_INVALID_JPEG);
			// the TIFF header starts the bytes just read; a malformed index only
			// leaves MPImages empty, as the image and its metadata are still valid
			parseFromMPFSegment(buf, sectionLength, stream.GetPosition() - sectionLength);
			continue;
		}
		// skip the section
		if (!stream.SkipBuffer(sectionLength))
			return app1s(PARSE_INVALID_JPEG);
	}
	return app1s();
}


//
// File formats told apart by their first bytes
//
enum FileFormat {
	FORMAT_UNKNOWN,
	FORMAT_JPEG,
	FORMAT_TIFF, // BigTIFF included
	FORMAT_JXL, // JPEG XL container
	FORMAT_JXL_CODESTREAM, // JPEG XL image data alone
	FORMAT_PNG,
	FORMAT_WEBP,
};
static const uint8_t JXL_SIGNATURE[12] = {0, 0, 0, 12, 'J', 'X', 'L', ' ', 0x0d, 0x0a, 0x87, 0x0a};
static const uint8_t PNG_SIGNATURE[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
static FileFormat DetectFormat(const uint8_t* buf, unsigned len) {
	if (len >= 2 && buf[0] == JM_START && buf[1] == JM_SOI)
		return FORMAT_JPEG;
	if (len >= 4 && buf[0] == buf[1] && (buf[0] == 'I' || buf[0] == 'M')) {
		const uint16_t version(EntryParser::parse16(buf + 2, buf[0] == 'I'));
		if (version == 42 || version == 43)
			return FORMAT_TIFF;
	}
	if (len >= 2 && buf[0] == 0xFF && buf[1] == 0x0A)
		return FORMAT_JXL_CODESTREAM;
	if (len >= sizeof(JXL_SIGNATURE) && std::equal(JXL_SIGNATURE, JXL_SIGNATURE+sizeof(JXL_SIGNATURE), buf))
		return FORMAT_JXL;
	if (len >= sizeof(PNG_SIGNATURE) && std::equal(PNG_SIGNATURE, PNG_SIGNATURE+sizeof(PNG_SIGNATURE), buf))
		return FORMAT_PNG;
	if (len >= 12 && std::equal(buf, buf+4, "RIFF") && std::equal(buf+8, buf+12, "WEBP"))
		return FORMAT_WEBP;
	return FORMAT_UNKNOWN;
}

// Read a range of a source, without allocating anything for one that is not inside it;
// 'length' is 64bit because it comes from the file, and every caller limits it first
static bool ReadSource(EXIFSource& source, uint64_t offset, uint64_t length, std::vector<uint8_t>& data) {
	const uint64_t size(source.GetSize());
	if (length > UINT32_MAX || offset > size || size - offset < length)
		return false;
	data.resize((size_t)length);
	return length == 0 || source.Read(offset, data.data(), (unsigned)length);
}


int EXIFInfo::parseFrom(std::istream& stream) {
	return parseFrom(stream, NULL, NULL);
}
int EXIFInfo::parseFrom(std::istream& stream, EXIFDecompressor decompressor, void* userData) {
	class EXIFStdStream : public EXIFStream {
	public:
		// 'head' are the 2 bytes already read from the stream
		EXIFStdStream(std::istream& stream, const uint8_t* head)
			: stream(stream), head(head) {
			// Would be nice to assert here that the stream was opened in binary mode, but
			// apparently that's not possible: https://stackoverflow.com/a/224259/19254
		}
		bool IsValid() const override {
			return !!stream;
		}
		const uint8_t* GetBuffer(unsigned desiredLength) override {
			if (head != NULL) {
				// the scan of a JPEG starts by reading these 2 bytes
				const uint8_t* const buf(head);
				head = NULL;
				return desiredLength == 2 ? buf : NULL;
			}
			buffer.resize(desiredLength);
			if (!stream.read(reinterpret_cast<char*>(buffer.data()), desiredLength))
				return NULL;
			return buffer.data();
		}
		bool SkipBuffer(unsigned desiredLength) override {
			// read, not seek: a pipe can not, and trying loses what is buffered of it with the
			// MSVC runtime; a segment is at most 64 KB
			return stream.ignore(desiredLength).gcount() == (std::streamsize)desiredLength;
		}
	private:
		std::istream& stream;
		const uint8_t* head;
		std::vector<uint8_t> buffer;
	};
	class EXIFStdSource : public EXIFSource {
	public:
		EXIFStdSource(std::istream& stream, std::streamoff start, std::streamoff end)
			: stream(stream), start(start), size((uint64_t)(end - start)) {}
		uint64_t GetSize() const override {
			return size;
		}
		bool Read(uint64_t offset, uint8_t* data, unsigned length) override {
			if (stream.bad())
				return false;
			stream.clear(); // a read that failed must not fail all the next ones
			return stream.seekg((std::streamoff)(start + (std::streamoff)offset), std::ios::beg) &&
				stream.read(reinterpret_cast<char*>(data), length);
		}
	private:
		std::istream& stream;
		const std::streamoff start; // position of the file in the stream
		const uint64_t size;
	};
	clear();
	// 2 bytes tell whether it is a JPEG, which is then read without seeking back, so that
	// a stream that can not seek is good enough for it
	uint8_t head[2];
	if (!stream || !stream.read(reinterpret_cast<char*>(head), 2))
		return PARSE_INVALID_JPEG;
	if (DetectFormat(head, 2) == FORMAT_JPEG) {
		EXIFStdStream streamWrapper(stream, head);
		return parseFrom(streamWrapper);
	}
	const std::streamoff position(stream.tellg());
	if (position < 2 || !stream.seekg(0, std::ios::end))
		return PARSE_INVALID_JPEG;
	const std::streamoff end(stream.tellg());
	if (end < position)
		return PARSE_INVALID_JPEG;
	EXIFStdSource source(stream, position - 2, end);
	return parseFrom(source, decompressor, userData);
}


int EXIFInfo::parseFrom(const uint8_t* buf, unsigned len) {
	return parseFrom(buf, len, NULL, NULL);
}
int EXIFInfo::parseFrom(const uint8_t* buf, unsigned len, EXIFDecompressor decompressor, void* userData) {
	class EXIFStreamBuffer : public EXIFStream {
	public:
		explicit EXIFStreamBuffer(const uint8_t* buf, unsigned len)
			: it(buf), end(buf+len) {}
		bool IsValid() const override {
			return it != NULL;
		}
		const uint8_t* GetBuffer(unsigned desiredLength) override {
			// compare lengths, not pointers: it+desiredLength may lie past the end of the
			// buffer, which is undefined behavior; a read may end exactly at the end
			if (desiredLength > (size_t)(end - it))
				return NULL;
			const uint8_t* const begin(it);
			it += desiredLength;
			return begin;
		}
		bool SkipBuffer(unsigned desiredLength) override {
			return GetBuffer(desiredLength) != NULL;
		}
	private:
		const uint8_t* it, * const end;
	};
	class EXIFSourceBuffer : public EXIFSource {
	public:
		EXIFSourceBuffer(const uint8_t* buf, unsigned len)
			: buf(buf), len(len) {}
		uint64_t GetSize() const override {
			return len;
		}
		bool Read(uint64_t offset, uint8_t* data, unsigned length) override {
			if (offset > len || len - offset < length)
				return false;
			std::copy(buf + (size_t)offset, buf + (size_t)offset + length, data);
			return true;
		}
	private:
		const uint8_t* const buf;
		const unsigned len;
	};
	if (buf == NULL) {
		clear();
		return PARSE_INVALID_JPEG;
	}
	if (DetectFormat(buf, len) == FORMAT_JPEG) {
		EXIFStreamBuffer stream(buf, len);
		return parseFrom(stream);
	}
	EXIFSourceBuffer source(buf, len);
	return parseFrom(source, decompressor, userData);
}


int EXIFInfo::parseFrom(EXIFSource& source) {
	return parseFrom(source, NULL, NULL);
}
int EXIFInfo::parseFrom(EXIFSource& source, EXIFDecompressor decompressor, void* userData) {
	clear();
	std::vector<uint8_t> head;
	if (!ReadSource(source, 0, std::min(source.GetSize(), (uint64_t)sizeof(JXL_SIGNATURE)), head))
		return PARSE_INVALID_JPEG;
	switch (DetectFormat(head.data(), (unsigned)head.size())) {
	case FORMAT_TIFF:
		return parseFromTIFFFile(source);
	case FORMAT_JXL:
		return parseFromJXLFile(source, decompressor, userData);
	case FORMAT_PNG:
		return parseFromPNGFile(source);
	case FORMAT_WEBP:
		return parseFromWebPFile(source);
	case FORMAT_JXL_CODESTREAM:
		return PARSE_BARE_CODESTREAM;
	case FORMAT_UNKNOWN:
		return PARSE_INVALID_JPEG;
	case FORMAT_JPEG:
		break;
	}

	// Reads a source from its start to its end
	class EXIFSourceStream : public EXIFStream {
	public:
		explicit EXIFSourceStream(EXIFSource& source)
			: source(source), size(source.GetSize()), position(0) {}
		bool IsValid() const override {
			return true;
		}
		const uint8_t* GetBuffer(unsigned desiredLength) override {
			// checked before the allocation, whose size comes from the file
			if (desiredLength > size - position)
				return NULL;
			buffer.resize(desiredLength);
			if (!source.Read(position, buffer.data(), desiredLength))
				return NULL;
			position += desiredLength;
			return buffer.data();
		}
		bool SkipBuffer(unsigned desiredLength) override {
			if (desiredLength > size - position)
				return false;
			position += desiredLength;
			return true;
		}
	private:
		EXIFSource& source;
		const uint64_t size;
		uint64_t position; // never past the size
		std::vector<uint8_t> buffer;
	};
	EXIFSourceStream stream(source);
	return parseFrom(stream);
}

//
// Parse the TIFF header that starts at 'start' in 'buf', as found in the EXIF and the
// MPF segments; on success, return PARSE_SUCCESS (0) with the byte order the header
// states and the buffer offset of the first IFD. The header is 8 bytes:
//  2 bytes: 'II' or 'MM' for Intel or Motorola byte alignment
//  2 bytes: 0x002a
//  4 bytes: offset of the first IFD, relative to the header start
//
static int ParseTIFFHeader(const uint8_t* buf, unsigned len, unsigned start, bool& alignIntel, unsigned& first_ifd) {
	if ((uint64_t)start + 8 > len)
		return PARSE_CORRUPT_DATA;
	// The marker states the byte order of the file, never of the host: parse16() and
	// parse32() assemble every value from its bytes, so they already give the same
	// result on any CPU, and mixing in the host's byte order inverts them (#29)
	if (buf[start] == 'I' && buf[start+1] == 'I')
		alignIntel = true; // 1: Intel byte alignment (little-endian)
	else
	if (buf[start] == 'M' && buf[start+1] == 'M')
		alignIntel = false; // 0: Motorola byte alignment (big-endian)
	else
		return PARSE_UNKNOWN_BYTEALIGN;
	if (0x2a != EntryParser::parse16(buf + start + 2, alignIntel))
		return PARSE_CORRUPT_DATA;
	// the first IFD offset is relative to the TIFF header start and it is stored in the
	// 4 bytes it has to skip, so anything below 4 points back into the TIFF header
	const uint32_t first_ifd_offset = EntryParser::parse32(buf + start + 4, alignIntel);
	if (first_ifd_offset < 4)
		return PARSE_CORRUPT_DATA;
	const uint64_t ifd = (uint64_t)start + first_ifd_offset;
	if (ifd >= len)
		return PARSE_CORRUPT_DATA;
	first_ifd = (unsigned)ifd;
	return PARSE_SUCCESS;
}

//
// Main parsing function for an EXIF segment.
// Do a sanity check by looking for bytes "Exif\0\0".
// The marker has to contain at least the TIFF header, otherwise the
// JM_APP1 data is corrupt. So the minimum length specified here has to be:
//   6 bytes: "Exif\0\0" string
//   2 bytes: TIFF header (either "II" or "MM" string)
//   2 bytes: TIFF magic (short 0x2a00 in Motorola byte order)
//   4 bytes: Offset to first IFD
// =========
//  14 bytes
//
// PARAM: 'buf' start of the EXIF TIFF, which must be the bytes "Exif\0\0".
// PARAM: 'len' length of buffer
//
int EXIFInfo::parseFromEXIFSegment(const uint8_t* buf, unsigned len) {
	unsigned offs = 6; // current offset into buffer
	if (!buf || len < offs)
		return PARSE_ABSENT_DATA;
	if (!std::equal(buf, buf+offs, "Exif\0\0"))
		return PARSE_ABSENT_DATA;

	return parseTIFF(buf, len, offs);
}

int EXIFInfo::parseFromTIFFBlock(const uint8_t* buf, unsigned len) {
	if (!buf || len == 0)
		return PARSE_ABSENT_DATA;
	return parseTIFF(buf, len, 0);
}

int EXIFInfo::parseFromEXIFBox(const uint8_t* buf, unsigned len) {
	if (!buf || len == 0)
		return PARSE_ABSENT_DATA;
	if (len < 4)
		return PARSE_CORRUPT_DATA;
	const uint32_t tiff_header_offset = EntryParser::parse32(buf, false);
	if (tiff_header_offset >= len - 4)
		return PARSE_CORRUPT_DATA;
	buf += 4 + tiff_header_offset;
	len -= 4 + tiff_header_offset;
	// some writers keep the "Exif\0\0" of a JPEG segment without counting it in the offset
	return parseFromEXIFBlock(buf, len);
}

int EXIFInfo::parseFromEXIFBlock(const uint8_t* buf, unsigned len) {
	const int ret = parseFromEXIFSegment(buf, len);
	return ret == PARSE_ABSENT_DATA ? parseFromTIFFBlock(buf, len) : ret;
}

//
// Parse an EXIF block, which is a TIFF structure: its header, then the IFDs, at offsets
// relative to the header.
//
// PARAM: 'buf' buffer holding the block
// PARAM: 'len' length of buffer
// PARAM: 'tiff_header_start' position of the TIFF header in the buffer
//
int EXIFInfo::parseTIFF(const uint8_t* buf, unsigned len, unsigned tiff_header_start) {
	unsigned offs; // current offset into buffer
	bool alignIntel;
	if (const int ret = ParseTIFFHeader(buf, len, tiff_header_start, alignIntel, offs))
		return ret;
	EntryParser parser(buf, len, tiff_header_start, alignIntel);

	// Now parsing the first Image File Directory (IFD0, for the main image).
	// An IFD consists of a variable number of 12-byte directory entries. The
	// first two bytes of the IFD section contain the number of directory
	// entries in the section. The last 4 bytes of the IFD contain an offset
	// to the next IFD, which means this IFD must contain exactly 6 + 12 * num
	// bytes of data.
	// Note that it's possible that the next IFD offset doesn't exist,
	// so here the last 4 bytes are considered optional.
	if (!parser.InBounds(offs, 2))
		return PARSE_CORRUPT_DATA;
	unsigned num_entries = EntryParser::parse16(buf + offs, alignIntel);
	if (!parser.InBounds((uint64_t)offs + 2, 12 * num_entries))
		return PARSE_CORRUPT_DATA;
	uint64_t exif_sub_ifd_offset = len;
	uint64_t gps_sub_ifd_offset  = len;
	parser.Init(offs+2);
	while (num_entries-- > 0) {
		if (!parser.ParseTag())
			break;
		if (parser.IsDuplicateTag())
			continue;
		parseIFDImage(parser, exif_sub_ifd_offset, gps_sub_ifd_offset);
	}

	// Jump to the EXIF SubIFD if it exists and parse all the information
	// there. Note that it's possible that the EXIF SubIFD doesn't exist.
	// The EXIF SubIFD contains most of the interesting information that a
	// typical user might want.
	if (parser.InBounds(exif_sub_ifd_offset, 4)) {
		offs = (unsigned)exif_sub_ifd_offset;
		num_entries = EntryParser::parse16(buf + offs, alignIntel);
		if (!parser.InBounds((uint64_t)offs + 2, 12 * num_entries))
			return PARSE_CORRUPT_DATA;
		parser.Init(offs+2);
		while (num_entries-- > 0) {
			if (!parser.ParseTag())
				break;
			if (parser.IsDuplicateTag())
				continue;
			parseIFDExif(parser);
		}
	}

	// Jump to the GPS SubIFD if it exists and parse all the information
	// there. Note that it's possible that the GPS SubIFD doesn't exist.
	if (parser.InBounds(gps_sub_ifd_offset, 4)) {
		offs = (unsigned)gps_sub_ifd_offset;
		num_entries = EntryParser::parse16(buf + offs, alignIntel);
		if (!parser.InBounds((uint64_t)offs + 2, 12 * num_entries))
			return PARSE_CORRUPT_DATA;
		// GPSStatus follows the position tags, and GPSSpeedRef can follow GPSSpeed, so both
		// are looked up first
		const bool positionVoid(IsGPSMeasurementVoid(parser, offs+2, num_entries));
		const double speedUnit(FindGPSSpeedUnit(parser, offs+2, num_entries));
		parser.Init(offs+2);
		while (num_entries-- > 0) {
			if (!parser.ParseTag())
				break;
			if (parser.IsDuplicateTag())
				continue;
			if (!positionVoid || !IsGPSPositionTag(parser.GetTag()))
				parseIFDGPS(parser, speedUnit);
		}
		GeoLocation.parseCoords();
	}

	return PARSE_SUCCESS;
}

//
// Collects the metadata of a TIFF file into an EXIF block, i.e. a TIFF structure small
// enough to be held in memory, for parseTIFF(). In a file, the IFDs and the values they
// point to can be anywhere among the image data, at offsets of 64 bits in a BigTIFF, whose
// counts and entries are larger too; the block holds copies of them, in the byte order of
// the file and always in the classic format. This is the only place where offsets of a file
// are followed: each is range checked by ReadSource(), and the limits below bound the
// memory and the time a crafted file can take.
//
// Only the first IFD and its Exif and GPS sub-IFDs are read: the next IFDs are the other
// pages of the file, and the generic SubIFDs (tag 330) hold other versions of the image.
//
class TIFFCollector {
public:
	TIFFCollector(EXIFSource& _source)
		: ImageWidth(0), ImageHeight(0), source(_source), alignIntel(false), bigTIFF(false), isReduced(false) {}

	int Collect() {
		std::vector<uint8_t> header;
		if (!ReadSource(source, 0, 8, header))
			return PARSE_CORRUPT_DATA;
		alignIntel = header[0] == 'I';
		bigTIFF = EntryParser::parse16(&header[2], alignIntel) == 43;
		uint64_t first_ifd;
		if (bigTIFF) {
			// 2 bytes: size of the offsets, always 8; 2 bytes: 0; 8 bytes: first IFD
			if (EntryParser::parse16(&header[4], alignIntel) != 8 || EntryParser::parse16(&header[6], alignIntel) != 0 ||
				!ReadSource(source, 8, 8, header))
				return PARSE_CORRUPT_DATA;
			first_ifd = EntryParser::parse64(header.data(), alignIntel);
		} else {
			first_ifd = EntryParser::parse32(&header[4], alignIntel);
		}
		Block.assign(8, 0);
		Block[0] = Block[1] = alignIntel ? 'I' : 'M';
		Store(2, 42, 2);
		const uint32_t ifd(CopyIFD(first_ifd, 0));
		if (ifd == 0)
			return PARSE_CORRUPT_DATA;
		Store(4, ifd, 4);
		if (isReduced)
			ImageWidth = ImageHeight = 0;
		return PARSE_SUCCESS;
	}

	std::vector<uint8_t> Block; // the EXIF block, without the XMP
	std::vector<uint8_t> XMP; // the XMP packet
	uint32_t ImageWidth, ImageHeight; // size of the image; 0 if the first IFD only holds a thumbnail

private:
	enum : uint32_t {
		MAX_ENTRIES = 4096, // of an IFD; real ones have a few dozens
		MAX_VALUE_SIZE = 64*1024, // of a tag, in bytes
		MAX_MAKERNOTE_SIZE = 1024*1024,
		MAX_BLOCK_SIZE = 16*1024*1024 // of all copied values, without the XMP
	};

	// Copy an IFD to the end of the block and return its offset there, 0 if it can not be read;
	// 'parent' is the tag that points to it, 0 for the first IFD
	uint32_t CopyIFD(uint64_t offset, uint16_t parent) {
		const bool isFirst(parent == 0);
		// an entry is the tag, the format, the count of values, and the values or, if they
		// do not fit, their offset; the last two are 4 bytes each, 8 in a BigTIFF
		const uint32_t countSize(bigTIFF ? 8 : 2), entrySize(bigTIFF ? 20 : 12), offsetSize(bigTIFF ? 8 : 4);
		std::vector<uint8_t> entries;
		if (offset < (bigTIFF ? 16u : 8u) || !ReadSource(source, offset, countSize, entries))
			return 0;
		const uint64_t num_entries(bigTIFF ? EntryParser::parse64(entries.data(), alignIntel) : EntryParser::parse16(entries.data(), alignIntel));
		if (num_entries == 0 || num_entries > MAX_ENTRIES || !ReadSource(source, offset + countSize, num_entries * entrySize, entries))
			return 0;
		const size_t ifd(Append(2 + (size_t)num_entries * 12 + 4));
		uint32_t num_copied(0);
		// as in parseTIFF(), only the first entry of each tag counts; it matters more here,
		// where each entry can take a read of the file
		std::bitset<65536> seenTags;
		for (uint32_t i=0; i<(uint32_t)num_entries; ++i) {
			const uint8_t* const entry(&entries[i * entrySize]);
			const uint16_t tag(EntryParser::parse16(entry, alignIntel));
			if (seenTags.test(tag))
				continue;
			seenTags.set(tag);
			uint16_t format(EntryParser::parse16(entry + 2, alignIntel));
			const uint64_t count(ParseOffset(entry + 4));
			const uint32_t valueSize(FormatSize(format));
			// the count is limited first, so that the size in bytes can not wrap
			if (valueSize == 0 || count == 0 || count > MAX_BLOCK_SIZE)
				continue;
			const uint64_t size(count * valueSize);
			const uint8_t* const inlined(entry + 4 + offsetSize);
			const bool isInlined(size <= offsetSize);
			const bool isSingle(count == 1 && isInlined);
			std::vector<uint8_t> value;
			switch (tag) {
			case 0x00fe: // NewSubfileType: 1 for a reduced resolution version of another image
				if (isFirst && isSingle)
					isReduced = (ParseInteger(inlined, format) & 1) != 0;
				continue;
			case 0x0100:
				if (isFirst && isSingle)
					ImageWidth = ParseInteger(inlined, format);
				continue;
			case 0x0101:
				if (isFirst && isSingle)
					ImageHeight = ParseInteger(inlined, format);
				continue;
			case 0x0111: // StripOffsets
			case 0x0117: // StripByteCounts
			case 0x0140: // ColorMap
			case 0x0144: // TileOffsets
			case 0x0145: // TileByteCounts
			case 0x8649: // Photoshop resources
			case 0x8773: // ICC profile
				// not parsed, and often large: not worth a read of the file
				continue;
			case 0x02bc:
				// XMP: parsed on its own, after the block, for the precedence between the two
				// to be the same as in a JPEG; the GPS IFD has no such tag
				if (parent != 0x8825 && EntryParser::IsXMPFormat(format) && XMP.empty() && !isInlined && size <= MAX_XMP_SIZE && !ReadSource(source, ParseOffset(inlined), size, XMP))
					XMP.clear();
				continue;
			case 0x8769:
			case 0x8825: {
				// the Exif and GPS sub-IFDs; inside another sub-IFD the pointers mean nothing.
				// A pointer is a LONG or an IFD, or in a BigTIFF a LONG8 or an IFD8: these do
				// not fit in a classic entry, whose 4 bytes must not be read as 8
				const bool isPointer(isSingle && (format == 4 || format == 13 || format == 16 || format == 18));
				const uint32_t sub_ifd(isFirst && isPointer ?
					CopyIFD(valueSize == 8 ? EntryParser::parse64(inlined, alignIntel) : EntryParser::parse32(inlined, alignIntel), tag) : 0);
				if (sub_ifd == 0)
					continue;
				value.resize(4);
				Store(value, 0, sub_ifd, 4);
				format = 4;
				break; }
			}
			if (value.empty()) {
				if (size > (tag == 0x927c ? MAX_MAKERNOTE_SIZE : MAX_VALUE_SIZE) || Block.size() + size > MAX_BLOCK_SIZE)
					continue;
				if (isInlined)
					value.assign(inlined, inlined + size);
				else
				if (!ReadSource(source, ParseOffset(inlined), size, value))
					continue;
			}
			const size_t copy(ifd + 2 + num_copied++ * 12);
			Store(copy, tag, 2);
			Store(copy + 2, format, 2);
			Store(copy + 4, (uint32_t)count, 4);
			size_t data(copy + 8);
			if (value.size() > 4) {
				data = Append(value.size());
				Store(copy + 8, (uint32_t)data, 4);
			}
			std::copy(value.begin(), value.end(), Block.begin() + (std::ptrdiff_t)data);
		}
		Store(ifd, num_copied, 2);
		return (uint32_t)ifd;
	}

	// Size in bytes of a value of the given format, 0 if there is no such format; those of
	// 8 bytes a BigTIFF adds (16 to 18) only carry sub-IFD offsets here
	static uint32_t FormatSize(uint16_t format) {
		static const uint8_t sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8};
		return format < sizeof(sizes) ? sizes[format] : 0;
	}
	uint64_t ParseOffset(const uint8_t* buf) const {
		return bigTIFF ? EntryParser::parse64(buf, alignIntel) : EntryParser::parse32(buf, alignIntel);
	}
	// the first SHORT, LONG or, in a BigTIFF, LONG8 of a value stored in its entry, which the
	// caller checks; 0 for any other format, and for a number over 32 bits
	uint32_t ParseInteger(const uint8_t* buf, uint16_t format) const {
		switch (format) {
		case 3: return EntryParser::parse16(buf, alignIntel);
		case 4: return EntryParser::parse32(buf, alignIntel);
		case 16: {
			const uint64_t value(EntryParser::parse64(buf, alignIntel));
			return value <= UINT32_MAX ? (uint32_t)value : 0; }
		}
		return 0;
	}
	// Add zeros at the end of the block, at an even offset as TIFF wants, and return it
	size_t Append(size_t size) {
		const size_t offset((Block.size() + 1) & ~(size_t)1);
		Block.resize(offset + size, 0);
		return offset;
	}
	void Store(std::vector<uint8_t>& buf, size_t offset, uint32_t value, unsigned size) const {
		for (unsigned i=0; i<size; ++i)
			buf[offset + (alignIntel ? i : size-1-i)] = (uint8_t)(value >> (8*i));
	}
	void Store(size_t offset, uint32_t value, unsigned size) {
		Store(Block, offset, value, size);
	}

	EXIFSource& source;
	bool alignIntel; // byte order of the file
	bool bigTIFF;
	bool isReduced; // the first IFD is a thumbnail, as in most raw formats based on TIFF
};

int EXIFInfo::parseFromTIFFFile(EXIFSource& source) {
	TIFFCollector tiff(source);
	if (const int ret = tiff.Collect())
		return ret;
	if (const int ret = parseTIFF(tiff.Block.data(), (unsigned)tiff.Block.size(), 0))
		return ret;
	Fields |= FIELD_EXIF;
	// the size of the image itself, unless the EXIF one is there
	if (ImageWidth == 0 && ImageHeight == 0 && tiff.ImageWidth != 0 && tiff.ImageHeight != 0) {
		ImageWidth = tiff.ImageWidth;
		ImageHeight = tiff.ImageHeight;
		SetField(FIELD_ID_ImageWidth);
		SetField(FIELD_ID_ImageHeight);
	}
#ifndef TINYEXIF_NO_XMP_SUPPORT
	if (!tiff.XMP.empty() && parseFromXMPSegmentXML((const char*)tiff.XMP.data(), (unsigned)tiff.XMP.size()) == PARSE_SUCCESS)
		Fields |= FIELD_XMP;
#endif // TINYEXIF_NO_XMP_SUPPORT
	return PARSE_SUCCESS;
}

// The type of a chunk, as the number its 4 characters make in a big-endian file
static constexpr uint32_t ChunkType(const char (&type)[5]) {
	return ((uint32_t)(uint8_t)type[0]<<24) | ((uint32_t)(uint8_t)type[1]<<16) | ((uint32_t)(uint8_t)type[2]<<8) | (uint8_t)type[3];
}

//
// The metadata found in a file made of chunks: JPEG XL, PNG or WebP. The metadata can be before
// or after the image, so the file is first scanned from chunk to chunk, reading only their
// headers, and the blocks it lists here are then parsed by parseFromBlocks(). A malformed
// chunk ends the scan, as the position of the next one is unknown; what was found before it
// is still good.
//
struct EXIFInfo::MetadataBlocks {
	struct Block {
		uint64_t offset, size; // of the content
		uint32_t type; // of the chunk
		// Read the content as it is in the file; an empty block is as corrupt as one that is too large
		int Read(EXIFSource& source, uint32_t maxSize, std::vector<uint8_t>& data) const {
			return size != 0 && size <= maxSize && ReadSource(source, offset, size, data) ? PARSE_SUCCESS : PARSE_CORRUPT_DATA;
		}
	};
	static const unsigned MAX_CHUNKS = 65536; // of a file; an image can be split in many
	static const unsigned MAX_BLOCKS = 8; // of each kind; tried until one can be parsed

	static void Add(std::vector<Block>& blocks, const Block& block) {
		if (blocks.size() < MAX_BLOCKS)
			blocks.push_back(block);
	}

	std::vector<Block> exifs, xmps;
};

//
// Parse the first EXIF and the first XMP block that can be: the EXIF first, wherever it is in
// the file, as the XMP parser needs the camera maker.
//
// PARAM: 'read' int(const Block& block, uint32_t maxSize, std::vector<uint8_t>& data):
//        reads the content of a block, at most 'maxSize' bytes once ready to be parsed
// PARAM: 'parseEXIF' parses the content of an EXIF block
//
template <typename Reader>
int EXIFInfo::parseFromBlocks(const MetadataBlocks& blocks, const Reader& read, int (EXIFInfo::*parseEXIF)(const uint8_t*, unsigned)) {
	int error(PARSE_ABSENT_DATA);
	const auto setError = [&error](int ret) {
		// that a decompressor is missing matters the most, as the caller can do something about it
		if (error == PARSE_ABSENT_DATA || ret == PARSE_COMPRESSED_DATA)
			error = ret;
	};
	std::vector<uint8_t> data;
	bool isCompressed(false);
	for (const MetadataBlocks::Block& block: blocks.exifs) {
		int ret(read(block, MAX_EXIF_SIZE, data));
		if (ret == PARSE_SUCCESS) {
			ret = (this->*parseEXIF)(data.data(), (unsigned)data.size());
			if (ret == PARSE_SUCCESS) {
				Fields |= FIELD_EXIF;
				break;
			}
			clear(); // what the block gave before it turned out to be corrupt
		}
		setError(ret);
		if (ret == PARSE_COMPRESSED_DATA)
			isCompressed = true;
	}
	SetFieldIf(FIELD_ID_CompressedEXIF, isCompressed);
#ifndef TINYEXIF_NO_XMP_SUPPORT
	uint32_t maxSize(MAX_XMP_SIZE); // of all the blocks tried, so that several take no longer than one
	for (const MetadataBlocks::Block& block: blocks.xmps) {
		if (Fields & FIELD_XMP)
			break;
		int ret(read(block, maxSize, data));
		if (ret == PARSE_SUCCESS) {
			maxSize -= (uint32_t)data.size();
			ret = parseFromXMPSegmentXML((const char*)data.data(), (unsigned)data.size());
		}
		if (ret == PARSE_SUCCESS)
			Fields |= FIELD_XMP;
		else
			setError(ret);
		SetFieldIf(FIELD_ID_CompressedXMP, ret == PARSE_COMPRESSED_DATA);
	}
#endif // TINYEXIF_NO_XMP_SUPPORT
	return (Fields & FIELD_ALL) ? (int)PARSE_SUCCESS : error;
}

//
// Parse a JPEG XL container (ISO/IEC 18181-2), a sequence of boxes:
//  4 bytes: size of the box, header included; 1 if it is in the 8 bytes that follow the
//           type, 0 if the box extends to the end of the file
//  4 bytes: type
// The metadata is in the boxes:
//  "Exif": see parseFromEXIFBox()
//  "xml ": an XML document, most often the XMP packet
//  "brob": the 4-byte type of another box, then its content, compressed with Brotli
//
int EXIFInfo::parseFromJXLFile(EXIFSource& source, EXIFDecompressor decompressor, void* userData) {
	MetadataBlocks blocks;
	const uint64_t fileSize(source.GetSize());
	uint64_t position(sizeof(JXL_SIGNATURE));
	std::vector<uint8_t> header;
	for (unsigned i=0; i<MetadataBlocks::MAX_CHUNKS && ReadSource(source, position, 8, header); ++i) {
		uint64_t size(EntryParser::parse32(header.data(), false));
		uint32_t headerSize(8);
		MetadataBlocks::Block block;
		block.type = EntryParser::parse32(&header[4], false);
		if (size == 1) {
			if (!ReadSource(source, position + 8, 8, header))
				break;
			size = EntryParser::parse64(header.data(), false);
			headerSize = 16;
		} else
		if (size == 0) {
			size = fileSize - position;
		}
		if (size < headerSize || size > fileSize - position)
			break;
		block.offset = position + headerSize;
		block.size = size - headerSize;
		position += size;
		uint32_t type(block.type); // of the content
		if (type == ChunkType("brob")) {
			if (block.size < 4)
				continue;
			if (!ReadSource(source, block.offset, 4, header))
				break;
			type = EntryParser::parse32(header.data(), false);
			block.offset += 4;
			block.size -= 4;
		}
		if (type == ChunkType("Exif"))
			MetadataBlocks::Add(blocks.exifs, block);
		else
		if (type == ChunkType("xml "))
			MetadataBlocks::Add(blocks.xmps, block);
	}

	const auto read = [&](const MetadataBlocks::Block& block, uint32_t maxSize, std::vector<uint8_t>& data) -> int {
		const bool isCompressed(block.type == ChunkType("brob"));
		if (isCompressed && block.size != 0 && decompressor == NULL)
			return PARSE_COMPRESSED_DATA;
		const int ret(block.Read(source, maxSize, data));
		if (ret != PARSE_SUCCESS || !isCompressed)
			return ret;
		std::vector<uint8_t> output;
		if (!decompressor(data.data(), data.size(), output, maxSize, userData) || output.empty() || output.size() > maxSize)
			return PARSE_CORRUPT_DATA;
		data.swap(output);
		return PARSE_SUCCESS;
	};
	return parseFromBlocks(blocks, read, &EXIFInfo::parseFromEXIFBox);
}

// CRC-32 of a PNG chunk (ISO/IEC 15948, Annex D): of its type and its content
static uint32_t PNGCRC32(uint32_t type, const std::vector<uint8_t>& data) {
	// the CRC of each half of a byte
	static const uint32_t table[16] = {
		0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
		0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
	};
	uint32_t crc(0xffffffff);
	const auto add = [&crc](uint8_t byte) {
		crc = table[(crc ^ byte) & 0x0f] ^ (crc >> 4);
		crc = table[(crc ^ (byte >> 4)) & 0x0f] ^ (crc >> 4);
	};
	for (int shift=24; shift>=0; shift-=8)
		add((uint8_t)(type >> shift));
	for (uint8_t byte: data)
		add(byte);
	return ~crc;
}

//
// Parse a PNG file (ISO/IEC 15948), a sequence of chunks:
//  4 bytes: size of the content
//  4 bytes: type
//  content
//  4 bytes: CRC-32 of the type and the content, only verified for the metadata
// The metadata is in the chunks:
//  "eXIf": the EXIF block, starting with the TIFF header
//  "iTXt": the XMP packet, if the keyword is "XML:com.adobe.xmp"; a compressed one is ignored
//
int EXIFInfo::parseFromPNGFile(EXIFSource& source) {
	static const char XMP_KEYWORD[] = "XML:com.adobe.xmp"; // stored with its terminator
	const uint32_t XMP_TEXT_START = sizeof(XMP_KEYWORD) + 2; // the compression flag and method follow the keyword
	const uint32_t MAX_XMP_HEADER = 4096; // of all that precedes the packet in its chunk
	MetadataBlocks blocks;
	const uint64_t fileSize(source.GetSize());
	uint64_t position(sizeof(PNG_SIGNATURE));
	std::vector<uint8_t> header;
	for (unsigned i=0; i<MetadataBlocks::MAX_CHUNKS && ReadSource(source, position, 8, header); ++i) {
		const uint32_t size(EntryParser::parse32(header.data(), false));
		const MetadataBlocks::Block block = {position + 8, size, EntryParser::parse32(&header[4], false)};
		if (block.type == ChunkType("IEND") || (uint64_t)size + 12 > fileSize - position)
			break;
		if (block.type == ChunkType("eXIf"))
			MetadataBlocks::Add(blocks.exifs, block);
		else
		if (block.type == ChunkType("iTXt") && size >= XMP_TEXT_START &&
			ReadSource(source, block.offset, XMP_TEXT_START, header) &&
			std::equal(XMP_KEYWORD, XMP_KEYWORD + sizeof(XMP_KEYWORD), header.begin()) && header[sizeof(XMP_KEYWORD)] == 0)
			MetadataBlocks::Add(blocks.xmps, block);
		position += (uint64_t)size + 12;
	}

	const auto read = [&](const MetadataBlocks::Block& block, uint32_t maxSize, std::vector<uint8_t>& data) -> int {
		const bool isXMP(block.type == ChunkType("iTXt"));
		std::vector<uint8_t> crc;
		if (block.Read(source, isXMP ? maxSize + MAX_XMP_HEADER : maxSize, data) != PARSE_SUCCESS ||
			!ReadSource(source, block.offset + block.size, 4, crc) ||
			EntryParser::parse32(crc.data(), false) != PNGCRC32(block.type, data))
			return PARSE_CORRUPT_DATA;
		if (!isXMP)
			return PARSE_SUCCESS;
		// the packet follows a language tag and a translated keyword, each with a terminator
		std::vector<uint8_t>::iterator text(data.begin() + XMP_TEXT_START);
		for (int i=0; i<2; ++i) {
			if ((text=std::find(text, data.end(), (uint8_t)0)) == data.end())
				return PARSE_CORRUPT_DATA;
			++text;
		}
		data.erase(data.begin(), text);
		return data.empty() || data.size() > maxSize ? PARSE_CORRUPT_DATA : PARSE_SUCCESS;
	};
	return parseFromBlocks(blocks, read, &EXIFInfo::parseFromTIFFBlock);
}

//
// Parse a WebP file (RFC 9649), a RIFF container:
//  4 bytes: "RIFF"
//  4 bytes: size of what follows, little-endian as all the sizes
//  4 bytes: "WEBP"
// followed by a sequence of chunks:
//  4 bytes: type
//  4 bytes: size of the content
//  content, and a padding byte if its size is odd
// The metadata is in the chunks:
//  "EXIF": the EXIF block, which some writers start with the "Exif\0\0" of a JPEG segment
//  "XMP ": the XMP packet
//
int EXIFInfo::parseFromWebPFile(EXIFSource& source) {
	std::vector<uint8_t> header;
	if (!ReadSource(source, 4, 4, header))
		return PARSE_CORRUPT_DATA;
	// a file cut short, or with a wrong size, is read as far as it goes
	const uint64_t end(std::min(source.GetSize(), (uint64_t)EntryParser::parse32(header.data(), true) + 8));
	uint64_t position(12);
	if (end < position)
		return PARSE_CORRUPT_DATA;
	MetadataBlocks blocks;
	for (unsigned i=0; i<MetadataBlocks::MAX_CHUNKS && position + 8 <= end && ReadSource(source, position, 8, header); ++i) {
		const uint32_t size(EntryParser::parse32(&header[4], true));
		const MetadataBlocks::Block block = {position + 8, size, EntryParser::parse32(header.data(), false)};
		if (size > end - block.offset)
			break;
		if (block.type == ChunkType("EXIF"))
			MetadataBlocks::Add(blocks.exifs, block);
		else
		if (block.type == ChunkType("XMP "))
			MetadataBlocks::Add(blocks.xmps, block);
		position = block.offset + size + (size & 1);
	}

	const auto read = [&source](const MetadataBlocks::Block& block, uint32_t maxSize, std::vector<uint8_t>& data) {
		return block.Read(source, maxSize, data);
	};
	return parseFromBlocks(blocks, read, &EXIFInfo::parseFromEXIFBlock);
}

//
// Parsing function for the index of a Multi-Picture Format (MPF, CIPA DC-007) file:
// the APP2 segment "MPF\0", followed by a TIFF header of its own, with its own byte
// order, and the MP Index IFD. Its MP Entry tag holds one 16-byte entry per image
// stored in the file, this one first:
//  4 bytes: attribute: flags (bits 27-31), image format (bits 24-26), MP type (bits 0-23)
//  4 bytes: size of the image
//  4 bytes: offset of the image, relative to the TIFF header; 0 for the first image
//  4 bytes: entry numbers of two dependent images (not parsed)
// The images are only listed, not read: they lie after this image, outside the buffer.
//
// PARAM: 'buf' start of the TIFF header, which follows the bytes "MPF\0".
// PARAM: 'len' length of buffer
// PARAM: 'offset' offset of the TIFF header from the start of the JPEG stream
//
int EXIFInfo::parseFromMPFSegment(const uint8_t* buf, unsigned len, uint64_t offset) {
	bool alignIntel;
	unsigned offs;
	if (const int ret = ParseTIFFHeader(buf, len, 0, alignIntel, offs))
		return ret;
	EntryParser parser(buf, len, 0, alignIntel);
	if (!parser.InBounds(offs, 2))
		return PARSE_CORRUPT_DATA;
	unsigned num_entries = EntryParser::parse16(buf + offs, alignIntel);
	if (!parser.InBounds((uint64_t)offs + 2, 12 * num_entries))
		return PARSE_CORRUPT_DATA;
	parser.Init(offs+2);
	while (num_entries-- > 0 && parser.ParseTag()) {
		if (parser.GetTag() != 0xb002)
			continue;
		// MP Entry: the count is in bytes, so it bounds the entries by the segment size,
		// at most 4095 of them, before anything is allocated
		const uint32_t num_images(parser.GetLength() / 16);
		const uint64_t entries(parser.GetSubIFD());
		if (!parser.IsUndefined() || num_images == 0 || parser.GetLength() % 16 != 0 ||
			!parser.InBounds(entries, parser.GetLength()))
			return PARSE_CORRUPT_DATA;
		MPImages.resize(num_images);
		for (uint32_t i=0; i<num_images; ++i) {
			const uint8_t* const entry(buf + (size_t)entries + i * 16);
			const uint32_t attribute(EntryParser::parse32(entry, alignIntel));
			const uint32_t start(EntryParser::parse32(entry + 8, alignIntel));
			MPImage_t& image(MPImages[i]);
			image.Type   = attribute & 0x00ffffff;
			image.Format = (attribute >> 24) & 0x07;
			image.Flags  = (uint8_t)(attribute >> 27);
			image.Length = EntryParser::parse32(entry + 4, alignIntel);
			// 64bit, as the 32bit start counts from the header, not from the stream start
			image.Offset = start == 0 ? 0 : offset + start;
		}
		SetField(FIELD_ID_MPImages);
		return PARSE_SUCCESS;
	}
	return PARSE_ABSENT_DATA;
}

#ifndef TINYEXIF_NO_XMP_SUPPORT

// Helpers of parseFromXMPSegmentXML().
// The properties can be split among several rdf:Description elements, usually one per
// namespace, as exiftool and the Adobe toolkit write them; they all describe the same
// image, so they are searched in order as if they were one, and a value that is malformed
// or out of range does not hide a valid one in a later description.
namespace {
struct ParseXMP {
	// the rdf:Description that follows the given one, NULL if it is the last;
	// an element of any other name stands alone
	static const tinyxml2::XMLElement* Next(const tinyxml2::XMLElement* document) {
		return 0 == strcmp(document->Name(), "rdf:Description") ? document->NextSiblingElement("rdf:Description") : NULL;
	}
	// find the text of a property in a single description, stored either as an attribute or
	// as a child element; NULL if there is none
	static const char* Text(const tinyxml2::XMLElement* document, const char* name) {
		const char* const szAttribute(document->Attribute(name));
		if (szAttribute != NULL)
			return szAttribute;
		const tinyxml2::XMLElement* const element(document->FirstChildElement(name));
		return element != NULL ? element->GetText() : NULL;
	}
	// true if any of the descriptions has the property
	static bool Has(const tinyxml2::XMLElement* document, const char* name) {
		for (; document != NULL; document = Next(document))
			if (Text(document, name) != NULL)
				return true;
		return false;
	}
	// fetch a property from the first description where its text can be parsed;
	// leaves 'value' untouched if there is none
	template <typename T>
	static bool Value(const tinyxml2::XMLElement* document, const std::string& name, T& value) {
		for (; document != NULL; document = Next(document)) {
			const char* const szText(Text(document, name.c_str()));
			if (szText != NULL && Parse(szText, value))
				return true;
		}
		return false;
	}
	// same as previous function but for a number that must be positive
	static bool PositiveValue(const tinyxml2::XMLElement* document, const std::string& name, double& value) {
		double number(0);
		return Value(document, name, number) && AssignPositiveFinite(value, number);
	}
	// true if any of the descriptions has a property whose name starts with the given prefix
	static bool HasPrefix(const tinyxml2::XMLElement* document, const char* prefix) {
		const size_t length(strlen(prefix));
		for (; document != NULL; document = Next(document)) {
			for (const tinyxml2::XMLAttribute* it(document->FirstAttribute()); it != NULL; it = it->Next())
				if (0 == strncmp(it->Name(), prefix, length))
					return true;
			for (const tinyxml2::XMLElement* it(document->FirstChildElement()); it != NULL; it = it->NextSiblingElement())
				if (0 == strncmp(it->Name(), prefix, length))
					return true;
		}
		return false;
	}
	// true if any of the descriptions is about the given subject
	static bool IsAbout(const tinyxml2::XMLElement* document, const char* subject) {
		for (; document != NULL; document = Next(document)) {
			const char* const szAbout(document->Attribute("rdf:about"));
			if (szAbout != NULL && 0 == strcasecmp(szAbout, subject))
				return true;
		}
		return false;
	}
	// parse a number, or a rational one stored as string fraction;
	// only a finite result is stored: a zero denominator divides to inf or NaN
	static bool Parse(const char* szText, double& value) {
		const char* const szSlash(strchr(szText, '/'));
		if (szSlash == NULL)
			return Tools::strToDouble(szText, value);
		double numerator(0), denominator(0);
		return Tools::strToDouble(std::string(szText, szSlash).c_str(), numerator) &&
			Tools::strToDouble(szSlash + 1, denominator) &&
			AssignFinite(value, numerator/denominator);
	}
	// same as previous function but with unsigned int results;
	// values too large for uint32_t (a video item longer than 4GiB, for example) saturate
	// at UINT32_MAX instead of silently wrapping, and text that is not one whole number,
	// with no digits at all or with other text after them, is reported as absent instead
	// of as a zero or as the digits alone; strtoull, not strtoul, is used so the range
	// check is meaningful where unsigned long is only 32 bits wide.
	// note UINT32_MAX doubles as the "absent" sentinel of eight fields fed from here -
	// Distortion.DewarpFlag, GeoLocation.RtkFlag, and the six GPano pixel counts - so for
	// those a saturated value reads back as absent through their hasXxx(); fail-safe, but
	// not distinguishable.
	//
	// The double overload above has the same collision with its own sentinel: strtod
	// parses "1.7976931348623157e308" to exactly DBL_MAX, which clear() uses to mean
	// absent, so an XMP file carrying that literal sets the field and still reads back
	// as absent through hasAltitude(), hasRelativeAltitude(), hasOrientation() (Roll,
	// Pitch and Yaw), hasSpeed(), hasPosePitchDegrees(), hasPoseRollDegrees() and
	// hasPoseHeadingDegrees() - every DBL_MAX-sentinelled accessor this path can feed;
	// the others are fed from EXIF rationals, which can not produce it.
	// HasField()/GetFields() report it present,
	// so the two presence APIs disagree on this one input. The sentinels are part of
	// the public contract of those accessors and cannot be changed without breaking
	// every existing caller, so this is documented rather than fixed; HasField() is
	// the accurate answer where the two differ. Both collisions need a value at the
	// very edge of the type to trigger and both fail towards "absent".
	static bool Parse(const char* szText, uint32_t& value) {
		// strtoull negates a negative input rather than rejecting it, so "-1" would
		// come back as ULLONG_MAX and saturate onto the UINT32_MAX absence sentinel;
		// a pixel count or a flag is never negative, so reject the sign outright
		const char* szValue(szText);
		while (isspace((unsigned char)*szValue))
			++szValue;
		if (*szValue == '-')
			return false;
		char* szEnd(NULL);
		errno = 0;
		// base 10, not 0: these are decimal XMP integers, not C literals, so neither
		// a 0x prefix nor a leading zero should change how they are read
		const unsigned long long ullValue(strtoull(szValue, &szEnd, 10));
		if (!Tools::isWholeNumber(szValue, szEnd))
			return false;
		value = (errno == ERANGE || ullValue > UINT32_MAX ? UINT32_MAX : (uint32_t)ullValue);
		return true;
	}
	// same as previous function but for the 16bit fields, for which a value too large is out
	// of range rather than truncated or saturated
	static bool Parse(const char* szText, uint16_t& value) {
		uint32_t value32(0);
		if (!Parse(szText, value32) || value32 > UINT16_MAX)
			return false;
		value = (uint16_t)value32;
		return true;
	}
	static bool Parse(const char* szText, std::string& value) {
		value = szText;
		return true;
	}
	// parse a list of exactly N numbers separated by commas; one malformed item invalidates
	// the whole list, so that the fields it feeds stay absent instead of half populated
	template <size_t N>
	static bool Parse(const char* szText, double (&values)[N]) {
		double parsed[N];
		for (size_t i=0; i<N; ++i) {
			const char* const szComma(strchr(szText, ','));
			// the last item, and only it, has no comma after it
			if ((szComma == NULL) != (i == N-1))
				return false;
			const std::string item(szComma != NULL ? std::string(szText, szComma) : std::string(szText));
			if (!Tools::strToDouble(item.c_str(), parsed[i]))
				return false;
			if (szComma != NULL)
				szText = szComma + 1;
		}
		std::copy(parsed, parsed + N, values);
		return true;
	}
	// the DewarpData string has the following format:
	// date;Fx,Fy,Cx,Cy,K1,K2,P1,P2,K3
	// , where Fx, Fy are focal lengths in pixels, Cx, Cy are optical center offsets from the image center in pixels
	struct DewarpData {
		double values[9];
	};
	static bool Parse(const char* szText, DewarpData& data) {
		const char* const szValues(strchr(szText, ';'));
		return szValues != NULL && Parse(szValues + 1, data.values);
	}
	// true if the given mime type names a video; mime types are case insensitive
	static bool IsVideoMime(const std::string& mime) {
		std::string lower(mime);
		for (std::string::iterator it=lower.begin(); it!=lower.end(); ++it)
			*it = (char)tolower((unsigned char)*it);
		return lower.compare(0, 6, "video/") == 0;
	}
	// fetch the mime type and the byte length of the first video item listed in the
	// GCamera:MotionPhoto container directory:
	//  Container:Directory / rdf:Seq / rdf:li / Container:Item[Item:Mime, Item:Length]
	// some writers spell the container namespace "GContainer" and fold the item
	// namespace into the attribute name, so both spellings are tried;
	// this is XMP from an untrusted file, so every step of the walk may be missing;
	// 'hasLength' reports whether the item carried a length, which the caller needs
	// as this can not mark the field itself
	static bool VideoItem(const tinyxml2::XMLElement* document, std::string& mime, uint32_t& length, bool& hasLength) {
		const char* const szDirectories[2] = {"Container:Directory", "GContainer:Directory"};
		const char* const szItems[2] = {"Container:Item", "GContainer:Item"};
		for (unsigned i=0; i<2; ++i) {
			// (a directory without a video does not hide one in a later description)
			for (const tinyxml2::XMLElement* description(document); description != NULL; description = Next(description)) {
				const tinyxml2::XMLElement* const directory(description->FirstChildElement(szDirectories[i]));
				const tinyxml2::XMLElement* const seq(directory != NULL ? directory->FirstChildElement("rdf:Seq") : NULL);
				for (const tinyxml2::XMLElement* li(seq != NULL ? seq->FirstChildElement("rdf:li") : NULL); li != NULL; li=li->NextSiblingElement("rdf:li")) {
					const tinyxml2::XMLElement* const item(li->FirstChildElement(szItems[i]));
					if (item == NULL)
						continue;
					std::string itemMime;
					if (!Value(item, "Item:Mime", itemMime) &&
						!Value(item, "GContainer:ItemMime", itemMime))
						continue;
					if (!IsVideoMime(itemMime))
						continue;
					mime = itemMime;
					// a container item may legitimately omit its length
					hasLength =
						Value(item, "Item:Length", length) ||
						Value(item, "GContainer:ItemLength", length);
					return true;
				}
			}
		}
		return false;
	}
};
} // namespace

//
// Main parsing function for a XMP segment.
// Do a sanity check by looking for bytes "http://ns.adobe.com/xap/1.0/\0".
// So the minimum length specified here has to be:
//  29 bytes: "http://ns.adobe.com/xap/1.0/\0" string
//
// PARAM: 'buf' start of the XMP header, which must be the bytes "http://ns.adobe.com/xap/1.0/\0".
// PARAM: 'len' length of buffer
//
int EXIFInfo::parseFromXMPSegment(const uint8_t* buf, unsigned len) {
	unsigned offs = 29; // current offset into buffer
	if (!buf || len < offs)
		return PARSE_ABSENT_DATA;
	if (!std::equal(buf, buf+offs, "http://ns.adobe.com/xap/1.0/\0"))
		return PARSE_ABSENT_DATA;
	if (offs >= len)
		return PARSE_CORRUPT_DATA;
	return parseFromXMPSegmentXML((const char*)(buf + offs), len - offs);
}
int EXIFInfo::parseFromXMPSegmentXML(const char* szXML, unsigned len) {
	if (!szXML || len == 0)
		return PARSE_ABSENT_DATA;
	// Skip xpacket end section so that tinyxml2 lib parses the section correctly.
	const char* szEnd(Tools::strrnstr(szXML, "<?xpacket end=", len));
	if (szEnd != NULL)
		len = (unsigned)(szEnd - szXML);

	// Try parsing the XML packet.
	if (len > MAX_XMP_SIZE || !Tools::isBoundedXML(szXML, szXML + len))
		return PARSE_ABSENT_DATA;
	tinyxml2::XMLDocument doc;
	const tinyxml2::XMLElement* document;
	if (doc.Parse(szXML, len) != tinyxml2::XML_SUCCESS ||
		((document=doc.FirstChildElement("x:xmpmeta")) == NULL && (document=doc.FirstChildElement("xmp:xmpmeta")) == NULL) ||
		(document=document->FirstChildElement("rdf:RDF")) == NULL ||
		(document=document->FirstChildElement("rdf:Description")) == NULL)
		return PARSE_ABSENT_DATA;

	// Try parsing the XMP content for tiff details.
	// these fill the same fields as their EXIF counterparts, so either source
	// finding one counts as present; they are all read by ParseXMP, like every other
	// XMP number: tinyxml2's QueryDoubleAttribute would cut the XMP rationals of the
	// resolutions ("300/1") at the slash, and its QueryUnsignedAttribute accepts text
	// after the digits and wraps a negative value around
	if (Orientation == 0)
		SetFieldIf(FIELD_ID_Orientation, ParseXMP::Value(document, "tiff:Orientation", Orientation));
	if (ImageWidth == 0 && ImageHeight == 0) {
		SetFieldIf(FIELD_ID_ImageWidth, ParseXMP::Value(document, "tiff:ImageWidth", ImageWidth));
		if (!SetFieldIf(FIELD_ID_ImageHeight, ParseXMP::Value(document, "tiff:ImageHeight", ImageHeight)))
			SetFieldIf(FIELD_ID_ImageHeight, ParseXMP::Value(document, "tiff:ImageLength", ImageHeight));
	}
	if (XResolution == 0 && YResolution == 0 && ResolutionUnit == 0) {
		SetFieldIf(FIELD_ID_XResolution, ParseXMP::Value(document, "tiff:XResolution", XResolution));
		SetFieldIf(FIELD_ID_YResolution, ParseXMP::Value(document, "tiff:YResolution", YResolution));
		SetFieldIf(FIELD_ID_ResolutionUnit, ParseXMP::Value(document, "tiff:ResolutionUnit", ResolutionUnit));
	}

	const auto setDistortion = [this](double k1, double k2, double p1, double p2, double k3) {
		Distortion.K1 = k1;
		Distortion.K2 = k2;
		Distortion.P1 = p1;
		Distortion.P2 = p2;
		Distortion.K3 = k3;
		SetField(FIELD_ID_Distortion_K1);
		SetField(FIELD_ID_Distortion_K2);
		SetField(FIELD_ID_Distortion_P1);
		SetField(FIELD_ID_Distortion_P2);
		SetField(FIELD_ID_Distortion_K3);
	};

	// Try parsing the XMP content for supported maker's info.
	// Autel writes the properties of DJI under a prefix of its own, still about "DJI Meta Data",
	// so the prefix is looked for first; also when the maker is unknown, as in a JPEG with the
	// XMP before the EXIF
	const bool isAutel(0 == strcasecmp(Make.c_str(), "Autel Robotics") || 0 == strcasecmp(Make.c_str(), "Autel"));
	std::string drone; // prefix of the drone properties, empty if there are none
	if ((isAutel || Make.empty()) && ParseXMP::HasPrefix(document, "drone:"))
		drone = "drone:";
	else
	if (0 == strcasecmp(Make.c_str(), "DJI") || ParseXMP::IsAbout(document, "DJI Meta Data"))
		drone = "drone-dji:";
	if (!drone.empty()) {
		// the absolute altitude needs a GPS fix, and without one the drone marks it invalid
		// through GpsStatus, as EXIF does through GPSStatus 'V'
		std::string gpsStatus;
		if (!ParseXMP::Value(document, drone + "GpsStatus", gpsStatus) || 0 != strcasecmp(gpsStatus.c_str(), "Invalid"))
			SetFieldIf(FIELD_ID_GeoLocation_Altitude, ParseXMP::Value(document, drone + "AbsoluteAltitude", GeoLocation.Altitude));
		SetFieldIf(FIELD_ID_GeoLocation_RelativeAltitude, ParseXMP::Value(document, drone + "RelativeAltitude", GeoLocation.RelativeAltitude));
		SetFieldIf(FIELD_ID_GeoLocation_RollDegree, ParseXMP::Value(document, drone + "GimbalRollDegree", GeoLocation.RollDegree));
		SetFieldIf(FIELD_ID_GeoLocation_PitchDegree, ParseXMP::Value(document, drone + "GimbalPitchDegree", GeoLocation.PitchDegree));
		SetFieldIf(FIELD_ID_GeoLocation_YawDegree, ParseXMP::Value(document, drone + "GimbalYawDegree", GeoLocation.YawDegree));
		// the calibration is only read from the properties of DJI, which stores it in pixels
		if (drone == "drone-dji:") {
			SetFieldIf(FIELD_ID_Calibration_FocalLength, ParseXMP::Value(document, "drone-dji:CalibratedFocalLength", Calibration.FocalLength));
			SetFieldIf(FIELD_ID_Calibration_OpticalCenterX, ParseXMP::Value(document, "drone-dji:CalibratedOpticalCenterX", Calibration.OpticalCenterX));
			SetFieldIf(FIELD_ID_Calibration_OpticalCenterY, ParseXMP::Value(document, "drone-dji:CalibratedOpticalCenterY", Calibration.OpticalCenterY));
		}
		// flight speed: the DJI MakerNote has it at binary precision and wins in either
		// segment order, as it overwrites while this XMP text only fills in a missing one
		if (!HasField(FIELD_ID_GeoLocation_SpeedX))
			SetFieldIf(FIELD_ID_GeoLocation_SpeedX, ParseXMP::Value(document, drone + "FlightXSpeed", GeoLocation.SpeedX));
		if (!HasField(FIELD_ID_GeoLocation_SpeedY))
			SetFieldIf(FIELD_ID_GeoLocation_SpeedY, ParseXMP::Value(document, drone + "FlightYSpeed", GeoLocation.SpeedY));
		if (!HasField(FIELD_ID_GeoLocation_SpeedZ))
			SetFieldIf(FIELD_ID_GeoLocation_SpeedZ, ParseXMP::Value(document, drone + "FlightZSpeed", GeoLocation.SpeedZ));
		SetFieldIf(FIELD_ID_Distortion_DewarpFlag, ParseXMP::Value(document, drone + "DewarpFlag", Distortion.DewarpFlag));
		ParseXMP::DewarpData dewarp;
		if (ParseXMP::Value(document, drone + "DewarpData", dewarp))
			setDistortion(dewarp.values[4], dewarp.values[5], dewarp.values[6], dewarp.values[7], dewarp.values[8]);
		SetFieldIf(FIELD_ID_ShutterType, ParseXMP::Value(document, drone + "ShutterType", ShutterType) && !ShutterType.empty());
		// the standard deviations are only taken from an RTK fixed solution: with any other they
		// can be just as small, although the position is less accurate
		SetFieldIf(FIELD_ID_GeoLocation_RtkFlag, ParseXMP::Value(document, drone + "RtkFlag", GeoLocation.RtkFlag));
		if (GeoLocation.RtkFlag == 50) {
			double latitude(0), longitude(0);
			SetFieldIf(FIELD_ID_GeoLocation_AccuracyXY,
				ParseXMP::PositiveValue(document, drone + "RtkStdLat", latitude) &&
				ParseXMP::PositiveValue(document, drone + "RtkStdLon", longitude) &&
				AssignPositiveFinite(GeoLocation.AccuracyXY, std::hypot(latitude, longitude)));
			SetFieldIf(FIELD_ID_GeoLocation_AccuracyZ, ParseXMP::PositiveValue(document, drone + "RtkStdHgt", GeoLocation.AccuracyZ));
		}
	} else
	if (0 == strcasecmp(Make.c_str(), "senseFly") || 0 == strcasecmp(Make.c_str(), "Sentera")) {
		SetFieldIf(FIELD_ID_GeoLocation_RollDegree, ParseXMP::Value(document, "Camera:Roll", GeoLocation.RollDegree));
		if (SetFieldIf(FIELD_ID_GeoLocation_PitchDegree, ParseXMP::Value(document, "Camera:Pitch", GeoLocation.PitchDegree))) {
			// convert to DJI format: senseFly uses pitch 0 as NADIR, whereas DJI -90
			GeoLocation.PitchDegree = Tools::NormD180(GeoLocation.PitchDegree-90.0);
		}
		SetFieldIf(FIELD_ID_GeoLocation_YawDegree, ParseXMP::Value(document, "Camera:Yaw", GeoLocation.YawDegree));
	} else
	if (0 == strcasecmp(Make.c_str(), "PARROT")) {
		SetFieldIf(FIELD_ID_GeoLocation_RollDegree, ParseXMP::Value(document, "Camera:Roll", GeoLocation.RollDegree)) ||
		SetFieldIf(FIELD_ID_GeoLocation_RollDegree, ParseXMP::Value(document, "drone-parrot:CameraRollDegree", GeoLocation.RollDegree));
		if (SetFieldIf(FIELD_ID_GeoLocation_PitchDegree, ParseXMP::Value(document, "Camera:Pitch", GeoLocation.PitchDegree)) ||
			SetFieldIf(FIELD_ID_GeoLocation_PitchDegree, ParseXMP::Value(document, "drone-parrot:CameraPitchDegree", GeoLocation.PitchDegree))) {
			// convert to DJI format: senseFly uses pitch 0 as NADIR, whereas DJI -90
			GeoLocation.PitchDegree = Tools::NormD180(GeoLocation.PitchDegree-90.0);
		}
		SetFieldIf(FIELD_ID_GeoLocation_YawDegree, ParseXMP::Value(document, "Camera:Yaw", GeoLocation.YawDegree)) ||
		SetFieldIf(FIELD_ID_GeoLocation_YawDegree, ParseXMP::Value(document, "drone-parrot:CameraYawDegree", GeoLocation.YawDegree));
		SetFieldIf(FIELD_ID_GeoLocation_RelativeAltitude, ParseXMP::Value(document, "Camera:AboveGroundAltitude", GeoLocation.RelativeAltitude));
	}
	// the accuracy and the lens distortion any camera or software, as Pix4D, can write under the
	// Camera prefix; they only fill in what is still missing
	if (!HasField(FIELD_ID_GeoLocation_AccuracyXY))
		SetFieldIf(FIELD_ID_GeoLocation_AccuracyXY, ParseXMP::PositiveValue(document, "Camera:GPSXYAccuracy", GeoLocation.AccuracyXY));
	if (!HasField(FIELD_ID_GeoLocation_AccuracyZ))
		SetFieldIf(FIELD_ID_GeoLocation_AccuracyZ, ParseXMP::PositiveValue(document, "Camera:GPSZAccuracy", GeoLocation.AccuracyZ));
	double distortion[5]; // K1, K2, K3, P1, P2
	if (!HasField(FIELD_ID_Distortion_K1) && ParseXMP::Value(document, "Camera:PerspectiveDistortion", distortion))
		setDistortion(distortion[0], distortion[1], distortion[3], distortion[4], distortion[2]);

	// Try parsing the XMP content for spherical (GPano) metadata.
	// GPano:ProjectionType is parsed once, into the raw spec string; the existing numeric
	// ProjectionType is derived from it below instead of being parsed independently, so the
	// two fields can never drift out of sync with each other.
	if (SetFieldIf(FIELD_ID_GPano_ProjectionType, ParseXMP::Value(document, "GPano:ProjectionType", GPano.ProjectionType))) {
		if (0 == strcasecmp(GPano.ProjectionType.c_str(), "perspective")) {
			ProjectionType = 1;
			SetField(FIELD_ID_ProjectionType);
		} else
		if (GPano.isEquirectangular()) {
			ProjectionType = 2;
			SetField(FIELD_ID_ProjectionType);
		}
	}
	SetFieldIf(FIELD_ID_GPano_PoseHeadingDegrees, ParseXMP::Value(document, "GPano:PoseHeadingDegrees", GPano.PoseHeadingDegrees));
	SetFieldIf(FIELD_ID_GPano_PosePitchDegrees, ParseXMP::Value(document, "GPano:PosePitchDegrees", GPano.PosePitchDegrees));
	SetFieldIf(FIELD_ID_GPano_PoseRollDegrees, ParseXMP::Value(document, "GPano:PoseRollDegrees", GPano.PoseRollDegrees));
	SetFieldIf(FIELD_ID_GPano_CroppedAreaImageWidthPixels, ParseXMP::Value(document, "GPano:CroppedAreaImageWidthPixels", GPano.CroppedAreaImageWidthPixels));
	SetFieldIf(FIELD_ID_GPano_CroppedAreaImageHeightPixels, ParseXMP::Value(document, "GPano:CroppedAreaImageHeightPixels", GPano.CroppedAreaImageHeightPixels));
	SetFieldIf(FIELD_ID_GPano_FullPanoWidthPixels, ParseXMP::Value(document, "GPano:FullPanoWidthPixels", GPano.FullPanoWidthPixels));
	SetFieldIf(FIELD_ID_GPano_FullPanoHeightPixels, ParseXMP::Value(document, "GPano:FullPanoHeightPixels", GPano.FullPanoHeightPixels));
	SetFieldIf(FIELD_ID_GPano_CroppedAreaLeftPixels, ParseXMP::Value(document, "GPano:CroppedAreaLeftPixels", GPano.CroppedAreaLeftPixels));
	SetFieldIf(FIELD_ID_GPano_CroppedAreaTopPixels, ParseXMP::Value(document, "GPano:CroppedAreaTopPixels", GPano.CroppedAreaTopPixels));

	// parse GCamera:MicroVideo
	if (ParseXMP::Has(document, "GCamera:MicroVideo")) {
		SetFieldIf(FIELD_ID_MicroVideo_HasMicroVideo, ParseXMP::Value(document, "GCamera:MicroVideo", MicroVideo.HasMicroVideo));
		SetFieldIf(FIELD_ID_MicroVideo_MicroVideoVersion, ParseXMP::Value(document, "GCamera:MicroVideoVersion", MicroVideo.MicroVideoVersion));
		SetFieldIf(FIELD_ID_MicroVideo_MicroVideoOffset, ParseXMP::Value(document, "GCamera:MicroVideoOffset", MicroVideo.MicroVideoOffset));
	}
	// parse GCamera:MotionPhoto, the container format that supersedes GCamera:MicroVideo;
	// deliberately not an "else" of the block above: the two write to disjoint fields, so a
	// transitional file declaring both attributes reports both instead of losing one of them,
	// and neither can overwrite the other's data
	if (ParseXMP::Has(document, "GCamera:MotionPhoto")) {
		SetFieldIf(FIELD_ID_MicroVideo_HasMotionPhoto, ParseXMP::Value(document, "GCamera:MotionPhoto", MicroVideo.HasMotionPhoto));
		// the container gives the video item's *length*; it is deliberately not stored in
		// MicroVideoOffset, which is an offset from the end of the file - a different
		// quantity as soon as the container lists any item after the video.
		// it is only walked when the file actually claims a motion photo: one saying
		// GCamera:MotionPhoto="0" while carrying a container for something else (an Ultra HDR
		// gain map, say) must not come back with the payload fields filled in, or
		// HasMotionPhoto would no longer tell "no motion photo" from "length unknown"
		if (MicroVideo.HasMotionPhoto) {
			bool hasLength(false);
			if (SetFieldIf(FIELD_ID_MicroVideo_MotionPhotoMime, ParseXMP::VideoItem(document, MicroVideo.MotionPhotoMime, MicroVideo.MotionPhotoLength, hasLength)))
				SetFieldIf(FIELD_ID_MicroVideo_MotionPhotoLength, hasLength);
		}
	}
	return PARSE_SUCCESS;
}

#endif // TINYEXIF_NO_XMP_SUPPORT

bool EXIFInfo::Calibration_t::hasCalibration() const {
	return FocalLength > 0.0 && OpticalCenterX > 0.0 && OpticalCenterY > 0.0;
}

bool EXIFInfo::Distortion_t::hasDewarpFlag() const {
	return DewarpFlag != UINT32_MAX;
}
bool EXIFInfo::Distortion_t::hasDistortion() const {
	return K1 != 0.0 || K2 != 0.0 || P1 != 0.0 || P2 != 0.0 || K3 != 0.0;
}

// Negate a magnitude without turning 0 into IEEE 754 -0.0, which prints as "-0": a
// position on the equator, the prime meridian or at sea level is 0 whatever its ref
static double Negate(double magnitude) {
	return magnitude == 0 ? 0.0 : -magnitude;
}

void EXIFInfo::Geolocation_t::parseCoords() {
	// Convert GPS latitude
	if (LatComponents.degrees != DBL_MAX ||
		LatComponents.minutes != 0 ||
		LatComponents.seconds != 0) {
		Latitude =
			LatComponents.degrees +
			LatComponents.minutes / 60 +
			LatComponents.seconds / 3600;
		if ('S' == LatComponents.direction)
			Latitude = Negate(Latitude);
	}
	// Convert GPS longitude
	if (LonComponents.degrees != DBL_MAX ||
		LonComponents.minutes != 0 ||
		LonComponents.seconds != 0) {
		Longitude =
			LonComponents.degrees +
			LonComponents.minutes / 60 +
			LonComponents.seconds / 3600;
		if ('W' == LonComponents.direction)
			Longitude = Negate(Longitude);
	}
	// Convert GPS altitude
	if (hasAltitude() &&
		(AltitudeRef == 1 || AltitudeRef == 3)) {
		Altitude = Negate(std::abs(Altitude));
	}
}

bool EXIFInfo::Geolocation_t::hasLatLon() const {
	return Latitude != DBL_MAX && Longitude != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasAltitude() const {
	return Altitude != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasRelativeAltitude() const {
	return RelativeAltitude != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasOrientation() const {
	return RollDegree != DBL_MAX && PitchDegree != DBL_MAX && YawDegree != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasSpeed() const {
	return SpeedX != DBL_MAX && SpeedY != DBL_MAX && SpeedZ != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasAccuracy() const {
	return AccuracyXY != 0 && AccuracyZ != 0;
}
bool EXIFInfo::Geolocation_t::hasImgDirection() const {
	return GPSImgDirection != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasGPSSpeed() const {
	return GPSSpeed != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasTrack() const {
	return GPSTrack != DBL_MAX;
}
bool EXIFInfo::Geolocation_t::hasRtkFlag() const {
	return RtkFlag != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasPosePitchDegrees() const {
	return PosePitchDegrees != DBL_MAX;
}

bool EXIFInfo::GPano_t::hasPoseRollDegrees() const {
	return PoseRollDegrees != DBL_MAX;
}

bool EXIFInfo::GPano_t::hasPoseHeadingDegrees() const {
	return PoseHeadingDegrees != DBL_MAX;
}

bool EXIFInfo::GPano_t::hasCroppedAreaImageWidthPixels() const {
	return CroppedAreaImageWidthPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasCroppedAreaImageHeightPixels() const {
	return CroppedAreaImageHeightPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasFullPanoWidthPixels() const {
	return FullPanoWidthPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasFullPanoHeightPixels() const {
	return FullPanoHeightPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasCroppedAreaLeftPixels() const {
	return CroppedAreaLeftPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::hasCroppedAreaTopPixels() const {
	return CroppedAreaTopPixels != UINT32_MAX;
}

bool EXIFInfo::GPano_t::isEquirectangular() const {
	return 0 == strcasecmp(ProjectionType.c_str(), "equirectangular") ||
		0 == strcasecmp(ProjectionType.c_str(), "spherical");
}

bool EXIFInfo::MPImage_t::isLargeThumbnail() const {
	return (Type & 0xff0000) == 0x010000;
}

void EXIFInfo::clear() {
	Fields = FIELD_NA;

	// Presence bits: nothing was found yet
	FieldsPresent.assign(FIELD_ID_WORDS, 0);

	// Strings
	ImageDescription  = "";
	Make              = "";
	Model             = "";
	SerialNumber      = "";
	Software          = "";
	DateTime          = "";
	DateTimeOriginal  = "";
	DateTimeDigitized = "";
	SubSecTimeOriginal= "";
	Copyright         = "";
	ShutterType       = "";

	// Shorts / unsigned / double
	ImageWidth        = 0;
	ImageHeight       = 0;
	RelatedImageWidth = 0;
	RelatedImageHeight= 0;
	Orientation       = 0;
	XResolution       = 0;
	YResolution       = 0;
	ResolutionUnit    = 0;
	BitsPerSample     = 0;
	ExposureTime      = 0;
	FNumber           = 0;
	ExposureProgram   = 0;
	ISOSpeedRatings   = 0;
	ShutterSpeedValue = 0;
	ApertureValue     = 0;
	MaxApertureValue  = 0;
	BrightnessValue   = 0;
	ExposureBiasValue = 0;
	SubjectDistance   = 0;
	FocalLength       = 0;
	Flash             = 0;
	MeteringMode      = 0;
	LightSource       = 0;
	ProjectionType    = 0;
	SubjectArea.clear();

	// Calibration
	Calibration.FocalLength = 0;
	Calibration.OpticalCenterX = 0;
	Calibration.OpticalCenterY = 0;

	// LensInfo
	LensInfo.FocalLengthMax = 0;
	LensInfo.FocalLengthMin = 0;
	LensInfo.FStopMax = 0;
	LensInfo.FStopMin = 0;
	LensInfo.DigitalZoomRatio = 0;
	LensInfo.FocalLengthIn35mm = 0;
	LensInfo.FocalPlaneXResolution = 0;
	LensInfo.FocalPlaneYResolution = 0;
	LensInfo.FocalPlaneResolutionUnit = 0;
	LensInfo.Make = "";
	LensInfo.Model = "";

	// Geolocation
	GeoLocation.Latitude                = DBL_MAX;
	GeoLocation.Longitude               = DBL_MAX;
	GeoLocation.Altitude                = DBL_MAX;
	GeoLocation.AltitudeRef             = 0;
	GeoLocation.RelativeAltitude        = DBL_MAX;
	GeoLocation.RollDegree              = DBL_MAX;
	GeoLocation.PitchDegree             = DBL_MAX;
	GeoLocation.YawDegree               = DBL_MAX;
	GeoLocation.SpeedX                  = DBL_MAX;
	GeoLocation.SpeedY                  = DBL_MAX;
	GeoLocation.SpeedZ                  = DBL_MAX;
	GeoLocation.AccuracyXY              = 0;
	GeoLocation.AccuracyZ               = 0;
	GeoLocation.GPSDOP                  = 0;
	GeoLocation.GPSDifferential         = 0;
	GeoLocation.GPSImgDirection         = DBL_MAX;
	GeoLocation.GPSImgDirectionRef      = 0;
	GeoLocation.GPSSpeed                = DBL_MAX;
	GeoLocation.GPSSpeedRef             = 0;
	GeoLocation.GPSTrack                = DBL_MAX;
	GeoLocation.GPSTrackRef             = 0;
	GeoLocation.RtkFlag                 = UINT32_MAX;
	GeoLocation.GPSMapDatum             = "";
	GeoLocation.GPSTimeStamp            = "";
	GeoLocation.GPSDateStamp            = "";
	GeoLocation.LatComponents.degrees   = DBL_MAX;
	GeoLocation.LatComponents.minutes   = 0;
	GeoLocation.LatComponents.seconds   = 0;
	GeoLocation.LatComponents.direction = 0;
	GeoLocation.LonComponents.degrees   = DBL_MAX;
	GeoLocation.LonComponents.minutes   = 0;
	GeoLocation.LonComponents.seconds   = 0;
	GeoLocation.LonComponents.direction = 0;

	// Distortion
	Distortion.DewarpFlag = UINT32_MAX;
	Distortion.K1 = 0;
	Distortion.K2 = 0;
	Distortion.P1 = 0;
	Distortion.P2 = 0;
	Distortion.K3 = 0;

	// GPano
	GPano.PosePitchDegrees = DBL_MAX;
	GPano.PoseRollDegrees = DBL_MAX;
	GPano.PoseHeadingDegrees = DBL_MAX;
	GPano.ProjectionType = "";
	GPano.CroppedAreaImageWidthPixels = UINT32_MAX;
	GPano.CroppedAreaImageHeightPixels = UINT32_MAX;
	GPano.FullPanoWidthPixels = UINT32_MAX;
	GPano.FullPanoHeightPixels = UINT32_MAX;
	GPano.CroppedAreaLeftPixels = UINT32_MAX;
	GPano.CroppedAreaTopPixels = UINT32_MAX;

	// Video metadata
	MicroVideo.HasMicroVideo = 0;
	MicroVideo.MicroVideoVersion = 0;
	MicroVideo.MicroVideoOffset = 0;
	MicroVideo.HasMotionPhoto = 0;
	MicroVideo.MotionPhotoLength = 0;
	MicroVideo.MotionPhotoMime = "";

	// Multi-Picture Format
	MPImages.clear();
}

} // namespace TinyEXIF
