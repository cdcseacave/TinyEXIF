// tests.cpp -- tests of what the demo run by TestSamples.py can not reach: the entry points
// other than a file stream, the decompression function, and every truncation and thousands
// of corruptions of each file format. The files are generated in memory.
//
//   TinyEXIFtests [--verbose]                 run the tests; exits 1 if any fails
//   TinyEXIFtests --pipe file...              compare the metadata of each JPEG read from a pipe
//                                             with the one read from memory
//   TinyEXIFtests --write [file]              write the file, or a generated JPEG, to the output;
//                                             the other end of these pipes
//   TinyEXIFtests --mutate COUNT [--start INDEX] [file...]
//                                             parse COUNT random corruptions, spread over the
//                                             generated files and the given ones; meant for a
//                                             build with sanitizers, which do the checking.
//                                             They are the same on every platform, and INDEX
//                                             repeats the one a failure names
#include "TinyEXIF.h"
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <sstream>
#include <streambuf>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <stdio.h>
#endif

#if defined(__SANITIZE_ADDRESS__)
#define TESTS_ADDRESS_SANITIZER
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TESTS_ADDRESS_SANITIZER
#endif
#endif

using namespace TinyEXIF;

typedef std::vector<uint8_t> Bytes;

static bool g_verbose(false);
static unsigned g_checks(0), g_failures(0);
static void Check(bool passed, const char* expression, int line, const std::string& what) {
	++g_checks;
	if (passed)
		return;
	++g_failures;
	std::printf("FAILED line %d: %s [%s]\n", line, expression, what.c_str());
}
#define CHECK(expression, what) Check((expression), #expression, __LINE__, what)


//// building files

static void Append(Bytes& data, const Bytes& other) {
	data.insert(data.end(), other.begin(), other.end());
}
static Bytes Text(const std::string& text) {
	return Bytes(text.begin(), text.end());
}
static Bytes Number(uint64_t value, unsigned size, bool intel) {
	Bytes data(size);
	for (unsigned i=0; i<size; ++i)
		data[intel ? i : size-1-i] = (uint8_t)(value >> (8*i));
	return data;
}

// Builds a TIFF or BigTIFF file; the values too large for an entry are stored before the
// IFD that points to them, so that the first IFD comes last, as many writers do it
class TIFFBuilder {
public:
	struct Tag {
		uint16_t tag, format;
		uint64_t count;
		Bytes value;
	};
	typedef std::vector<Tag> Tags;

	const bool intel, big;
	Bytes data;

	TIFFBuilder(bool _intel, bool _big) : intel(_intel), big(_big) {
		Append(data, Text(intel ? "II" : "MM"));
		Append(data, Number(big ? 43 : 42, 2, intel));
		if (big) {
			Append(data, Number(8, 2, intel));
			Append(data, Number(0, 2, intel));
		}
		Append(data, Number(0, big ? 8 : 4, intel));
	}

	Tag Ascii(uint16_t tag, const std::string& text) const {
		// the text with its terminator
		const Tag result = {tag, 2, text.size()+1, Bytes(text.c_str(), text.c_str()+text.size()+1)};
		return result;
	}
	Tag Integers(uint16_t tag, uint16_t format, const std::vector<uint64_t>& values) const {
		const unsigned size(format == 3 ? 2 : format == 4 || format == 13 ? 4 : 8);
		Tag result = {tag, format, values.size(), Bytes()};
		for (size_t i=0; i<values.size(); ++i)
			Append(result.value, Number(values[i], size, intel));
		return result;
	}
	Tag Integer(uint16_t tag, uint16_t format, uint64_t value) const {
		return Integers(tag, format, std::vector<uint64_t>(1, value));
	}
	Tag Rationals(uint16_t tag, const std::vector<uint32_t>& values) const {
		Tag result = {tag, 5, values.size()/2, Bytes()};
		for (size_t i=0; i<values.size(); ++i)
			Append(result.value, Number(values[i], 4, intel));
		return result;
	}
	Tag Raw(uint16_t tag, uint16_t format, const Bytes& value) const {
		const Tag result = {tag, format, value.size(), value};
		return result;
	}

	// Add an IFD and return its offset
	uint64_t AddIFD(const Tags& tags, uint64_t next = 0) {
		const unsigned offsetSize(big ? 8 : 4);
		Bytes entries;
		for (size_t i=0; i<tags.size(); ++i) {
			const Tag& tag(tags[i]);
			Append(entries, Number(tag.tag, 2, intel));
			Append(entries, Number(tag.format, 2, intel));
			Append(entries, Number(tag.count, offsetSize, intel));
			if (tag.value.size() <= offsetSize) {
				Bytes value(tag.value);
				value.resize(offsetSize, 0);
				Append(entries, value);
			} else {
				Append(entries, Number(data.size(), offsetSize, intel));
				Append(data, tag.value);
			}
		}
		const uint64_t offset(data.size());
		Append(data, Number(tags.size(), big ? 8 : 2, intel));
		Append(data, entries);
		Append(data, Number(next, offsetSize, intel));
		return offset;
	}
	const Bytes& Finish(uint64_t firstIFD) {
		const Bytes offset(Number(firstIFD, big ? 8 : 4, intel));
		std::copy(offset.begin(), offset.end(), data.begin() + (big ? 8 : 4));
		return data;
	}
};

static std::string XMP(const std::string& descriptions) {
	return "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?><x:xmpmeta xmlns:x='adobe:ns:meta/'>"
		"<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>" + descriptions +
		"</rdf:RDF></x:xmpmeta><?xpacket end='w'?>";
}
// each property in a description of its own, one as an attribute and the others as elements
static const std::string g_XMP(XMP(
	"<rdf:Description rdf:about='' xmlns:dc='http://purl.org/dc/elements/1.1/'><dc:format>image/tiff</dc:format></rdf:Description>"
	"<rdf:Description rdf:about='' xmlns:drone-dji='http://www.dji.com/drone-dji/1.0/' drone-dji:GimbalYawDegree='+12.5'/>"
	"<rdf:Description rdf:about='' xmlns:drone-dji='http://www.dji.com/drone-dji/1.0/'>"
		"<drone-dji:CalibratedFocalLength>3456.78</drone-dji:CalibratedFocalLength>"
		"<drone-dji:AbsoluteAltitude>+234.5</drone-dji:AbsoluteAltitude></rdf:Description>"));

// A camera image: the tags of all three IFDs, two pages, a SubIFD and the XMP
static Bytes MakeTIFF(bool intel, bool big, bool hasXMP=true) {
	TIFFBuilder tiff(intel, big);
	const uint16_t pointer(big ? 18 : 4);
	// the metadata of the second page and of the SubIFD must not be mistaken for the image's
	TIFFBuilder::Tags other;
	other.push_back(tiff.Integer(0x0100, 4, 1));
	other.push_back(tiff.Ascii(0x010f, "Other camera"));
	other.push_back(tiff.Integer(0x0112, 3, 3));
	const uint64_t page(tiff.AddIFD(other)), sub(tiff.AddIFD(other));
	TIFFBuilder::Tags exif;
	exif.push_back(tiff.Rationals(0x829a, {1, 500}));
	exif.push_back(tiff.Rationals(0x920a, {1234, 100}));
	exif.push_back(tiff.Integer(0xa405, 3, 28));
	const uint64_t exifIFD(tiff.AddIFD(exif));
	TIFFBuilder::Tags gps;
	gps.push_back(tiff.Ascii(1, "N"));
	gps.push_back(tiff.Rationals(2, {12, 1, 34, 1, 567, 10}));
	gps.push_back(tiff.Ascii(3, "W"));
	gps.push_back(tiff.Rationals(4, {34, 1, 56, 1, 78, 10}));
	gps.push_back(tiff.Rationals(6, {12345, 100}));
	const uint64_t gpsIFD(tiff.AddIFD(gps));
	TIFFBuilder::Tags image;
	image.push_back(tiff.Integer(0x0100, 3, 640));
	image.push_back(tiff.Integer(0x0101, 4, 480));
	image.push_back(tiff.Integers(0x0102, 3, {8, 8, 8}));
	image.push_back(tiff.Ascii(0x010f, "DJI"));
	image.push_back(tiff.Ascii(0x0110, "TEST-1"));
	image.push_back(tiff.Integer(0x0112, 3, 6));
	image.push_back(tiff.Integer(0x014a, pointer, sub));
	if (hasXMP)
		image.push_back(tiff.Raw(0x02bc, 1, Text(g_XMP)));
	image.push_back(tiff.Integer(0x8769, pointer, exifIFD));
	image.push_back(tiff.Integer(0x8825, pointer, gpsIFD));
	return tiff.Finish(tiff.AddIFD(image, page));
}

enum BoxSize { SIZE_32, SIZE_64, SIZE_TO_END };
static Bytes MakeBox(const std::string& type, const Bytes& content, BoxSize size=SIZE_32) {
	Bytes box(Number(size == SIZE_32 ? content.size()+8 : size == SIZE_64 ? 1 : 0, 4, false));
	Append(box, Text(type));
	if (size == SIZE_64)
		Append(box, Number(content.size()+16, 8, false));
	Append(box, content);
	return box;
}
// the test's stand-in for Brotli: the data as is, after a byte telling it apart
static Bytes MakeBrob(const std::string& type, const Bytes& content) {
	Bytes data(Text(type));
	data.push_back(0x5a);
	Append(data, content);
	return MakeBox("brob", data);
}
static bool Unstore(const uint8_t* data, size_t length, Bytes& output, size_t maxLength, void* userData) {
	if (userData != NULL)
		++*static_cast<unsigned*>(userData);
	if (length == 0 || data[0] != 0x5a || length-1 > maxLength)
		return false;
	output.assign(data+1, data+length);
	return true;
}
static bool Overflow(const uint8_t*, size_t, Bytes& output, size_t maxLength, void*) {
	output.assign(maxLength+1, ' '); // ignores the limit
	return true;
}

static Bytes MakeJXL(const std::vector<Bytes>& boxes) {
	Bytes file(MakeBox("JXL ", Number(0x0d0a870a, 4, false)));
	Append(file, MakeBox("ftyp", Text(std::string("jxl \0\0\0\0jxl ", 12))));
	for (size_t i=0; i<boxes.size(); ++i)
		Append(file, boxes[i]);
	return file;
}
static Bytes EXIFBox(uint32_t offset, const Bytes& prefix, const Bytes& tiff) {
	Bytes box(Number(offset, 4, false));
	Append(box, prefix);
	Append(box, tiff);
	return box;
}
static Bytes EXIFBox(const Bytes& tiff) {
	return EXIFBox(0, Bytes(), tiff);
}
static Bytes Marker() {
	return Text(std::string("Exif\0\0", 6));
}
static Bytes MakeSegment(uint8_t marker, const Bytes& content) {
	Bytes segment({0xff, marker});
	Append(segment, Number(2+content.size(), 2, false));
	Append(segment, content);
	return segment;
}
static Bytes MakeJPEG(const std::vector<Bytes>& segments) {
	Bytes file({0xff, 0xd8});
	for (size_t i=0; i<segments.size(); ++i)
		Append(file, segments[i]);
	Append(file, {0xff, 0xd9});
	return file;
}
static Bytes EXIFSegment(const Bytes& tiff) {
	Bytes content(Marker());
	Append(content, tiff);
	return MakeSegment(0xe1, content);
}
static Bytes MakeJPEG(const Bytes& tiff) {
	return MakeJPEG(std::vector<Bytes>(1, EXIFSegment(tiff)));
}

static uint32_t PNGCRC32(const Bytes& type, const Bytes& data) {
	uint32_t crc(0xffffffffu);
	const auto feed = [&crc](const Bytes& buf) {
		for (size_t i=0; i<buf.size(); ++i) {
			crc ^= buf[i];
			for (int b=0; b<8; ++b)
				crc = (crc & 1u) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1);
		}
	};
	feed(type);
	feed(data);
	return crc ^ 0xffffffffu;
}
static Bytes MakePNGChunk(const std::string& type, const Bytes& data, bool badCRC=false) {
	const Bytes typeBytes(Text(type));
	Bytes chunk(Number(data.size(), 4, false));
	Append(chunk, typeBytes);
	Append(chunk, data);
	uint32_t crc(PNGCRC32(typeBytes, data));
	if (badCRC)
		crc ^= 0x1u;
	Append(chunk, Number(crc, 4, false));
	return chunk;
}
static Bytes MakeITXtChunk(const std::string& keyword, uint8_t compFlag, const std::string& lang, const std::string& trans, const std::string& text, bool badCRC=false) {
	Bytes data(Text(keyword));
	data.push_back(0);
	data.push_back(compFlag);
	data.push_back(0); // compression method
	Append(data, Text(lang));
	data.push_back(0);
	Append(data, Text(trans));
	data.push_back(0);
	Append(data, Text(text));
	return MakePNGChunk("iTXt", data, badCRC);
}
static Bytes MakePNG(const std::vector<Bytes>& chunks) {
	Bytes file({0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a});
	Bytes ihdr(13, 0);
	ihdr[3] = 1; ihdr[7] = 1; ihdr[8] = 8; ihdr[9] = 2; // 1x1 8-bit RGB
	Append(file, MakePNGChunk("IHDR", ihdr));
	for (size_t i=0; i<chunks.size(); ++i)
		Append(file, chunks[i]);
	Append(file, MakePNGChunk("IEND", Bytes()));
	return file;
}

static Bytes MakeWebPChunk(const std::string& type, const Bytes& data, bool addPad=true) {
	Bytes chunk(Text(type));
	Append(chunk, Number(data.size(), 4, true));
	Append(chunk, data);
	if (addPad && (data.size() & 1u))
		chunk.push_back(0);
	return chunk;
}
static Bytes MakeWebP(const std::vector<Bytes>& chunks) {
	Bytes body(Text("WEBP"));
	for (size_t i=0; i<chunks.size(); ++i)
		Append(body, chunks[i]);
	Bytes file(Text("RIFF"));
	Append(file, Number(body.size(), 4, true));
	Append(file, body);
	return file;
}

struct File {
	std::string name;
	Bytes data;
};
// One valid file per layout; all but the last one hold the metadata CheckCamera() expects
static std::vector<File> MakeFiles() {
	std::vector<File> files;
	const auto add = [&files](const std::string& name, const Bytes& data) {
		const File file = {name, data};
		files.push_back(file);
	};
	add("tiff II", MakeTIFF(true, false));
	add("tiff MM", MakeTIFF(false, false));
	add("bigtiff II", MakeTIFF(true, true));
	add("bigtiff MM", MakeTIFF(false, true));
	const Bytes rawTiff(MakeTIFF(true, false, false));
	const Bytes exif(EXIFBox(rawTiff)), xml(Text(g_XMP)), image(64, 0xa5);
	add("jxl", MakeJXL({MakeBox("jxlp", image), MakeBox("Exif", exif), MakeBox("xml ", xml), MakeBox("jxlp", image)}));
	add("jxl xml first", MakeJXL({MakeBox("xml ", xml), MakeBox("Exif", exif), MakeBox("jxlc", image, SIZE_TO_END)}));
	add("jxl last to end", MakeJXL({MakeBox("jxlc", image), MakeBox("xml ", xml), MakeBox("Exif", exif, SIZE_TO_END)}));
	add("jxl 64-bit sizes", MakeJXL({MakeBox("jxlc", image, SIZE_64), MakeBox("Exif", exif, SIZE_64), MakeBox("xml ", xml, SIZE_64)}));
	add("jxl other xml", MakeJXL({MakeBox("xml ", Text("<svg/>")), MakeBox("jumb", image), MakeBox("Exif", exif), MakeBox("xml ", xml)}));
	add("jxl brob", MakeJXL({MakeBox("jxlc", image), MakeBrob("Exif", exif), MakeBrob("xml ", xml)}));
	add("png", MakePNG({MakePNGChunk("IDAT", image), MakePNGChunk("eXIf", rawTiff), MakeITXtChunk("XML:com.adobe.xmp", 0, "", "", g_XMP)}));
	add("png xmp first", MakePNG({MakeITXtChunk("XML:com.adobe.xmp", 0, "en", "XMP", g_XMP), MakePNGChunk("eXIf", rawTiff), MakePNGChunk("IDAT", image)}));
	add("webp", MakeWebP({MakeWebPChunk("VP8 ", image), MakeWebPChunk("EXIF", rawTiff), MakeWebPChunk("XMP ", xml)}));
	add("webp xmp first", MakeWebP({MakeWebPChunk("XMP ", xml), MakeWebPChunk("EXIF", rawTiff), MakeWebPChunk("VP8 ", image)}));
	Bytes webpPrefixed(Marker());
	Append(webpPrefixed, rawTiff);
	add("webp exif prefix", MakeWebP({MakeWebPChunk("EXIF", webpPrefixed), MakeWebPChunk("XMP ", xml)}));
	add("jpeg", MakeJPEG(MakeTIFF(false, false, false)));
	add("jxl codestream", Bytes({0xff, 0x0a, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5}));
	return files;
}


//// reading files

// A source that counts what is read, and can fail after a number of reads or only at one
class TestSource : public EXIFSource {
public:
	uint64_t bytes;
	unsigned reads, maxReads, failedRead;
	bool outOfRange;
	explicit TestSource(const Bytes& _data, unsigned _maxReads=UINT32_MAX, unsigned _failedRead=0)
		: bytes(0), reads(0), maxReads(_maxReads), failedRead(_failedRead), outOfRange(false), data(_data) {}
	uint64_t GetSize() const override {
		return data.size();
	}
	bool Read(uint64_t offset, uint8_t* buf, unsigned length) override {
		if (offset > data.size() || data.size() - offset < length) {
			outOfRange = true;
			return false;
		}
		if (++reads > maxReads || reads == failedRead)
			return false;
		bytes += length;
		std::copy(data.begin() + (std::ptrdiff_t)offset, data.begin() + (std::ptrdiff_t)(offset + length), buf);
		return true;
	}
private:
	const Bytes& data;
};

// A stream that can only move forward by reading, like a pipe. A failed seek loses what is
// buffered, as with the pipes of the MSVC runtime.
class PipeBuffer : public std::streambuf {
public:
	explicit PipeBuffer(const Bytes& _data) : data(_data.begin(), _data.end()), position(0) {}
protected:
	int_type underflow() override {
		if (position == data.size())
			return traits_type::eof();
		const size_t length(std::min<size_t>(data.size() - position, 100));
		setg(&data[position], &data[position], &data[position] + length);
		position += length;
		return traits_type::to_int_type(*gptr());
	}
	pos_type seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) override {
		setg(NULL, NULL, NULL);
		return pos_type(off_type(-1));
	}
private:
	std::string data;
	size_t position; // of the end of the buffered part
};

// The buffer of a stream that fails at one of the reads
class FailingBuffer : public std::stringbuf {
public:
	FailingBuffer(const Bytes& data, unsigned _failedRead)
		: std::stringbuf(std::string(data.begin(), data.end()), std::ios::in), reads(0), failedRead(_failedRead) {}
protected:
	std::streamsize xsgetn(char* buf, std::streamsize length) override {
		return ++reads == failedRead ? 0 : std::stringbuf::xsgetn(buf, length);
	}
private:
	unsigned reads, failedRead;
};

static bool Near(double a, double b) {
	return std::fabs(a - b) < 1e-9;
}
static bool Same(const EXIFInfo& a, const EXIFInfo& b) {
	return a.Fields == b.Fields && a.GetFields() == b.GetFields() && a.Make == b.Make && a.Orientation == b.Orientation &&
		Near(a.FocalLength, b.FocalLength) && a.GeoLocation.Latitude == b.GeoLocation.Latitude && Near(a.Calibration.FocalLength, b.Calibration.FocalLength);
}

// Parse a file through every entry that takes one, which must all agree
static int Parse(const Bytes& data, EXIFInfo& info, const std::string& name, EXIFDecompressor decompressor=Unstore) {
	const int ret(info.parseFrom(data.data(), (unsigned)data.size(), decompressor, NULL));
	EXIFInfo other;
	TestSource source(data);
	CHECK(other.parseFrom(source, decompressor, NULL) == ret && Same(info, other), name);
	CHECK(!source.outOfRange, name);
	std::istringstream stream(std::string(data.begin(), data.end()));
	CHECK(other.parseFrom(stream, decompressor, NULL) == ret && Same(info, other), name);
	return ret;
}

static void CheckCamera(const EXIFInfo& info, bool hasXMP, const std::string& name) {
#ifdef TINYEXIF_NO_XMP_SUPPORT
	hasXMP = false;
#endif // TINYEXIF_NO_XMP_SUPPORT
	CHECK(info.Fields == (uint32_t)(hasXMP ? FIELD_ALL : FIELD_EXIF), name);
	CHECK(info.Make == "DJI" && info.Model == "TEST-1", name);
	CHECK(info.Orientation == 6, name);
	CHECK(Near(info.ExposureTime, 0.002) && Near(info.FocalLength, 12.34) && Near(info.LensInfo.FocalLengthIn35mm, 28), name);
	CHECK(Near(info.GeoLocation.Latitude, 12+34/60.+56.7/3600) && Near(info.GeoLocation.Longitude, -(34+56/60.+7.8/3600)), name);
	// the XMP is parsed after the EXIF and, as in a JPEG, its altitude wins
	CHECK(Near(info.GeoLocation.Altitude, hasXMP ? 234.5 : 123.45), name);
	if (hasXMP)
		CHECK(Near(info.GeoLocation.YawDegree, 12.5) && Near(info.Calibration.FocalLength, 3456.78), name);
}


//// tests

static void TestFormats(const std::vector<File>& files) {
	for (size_t i=0; i<files.size(); ++i) {
		const File& file(files[i]);
		EXIFInfo info;
		const int ret(Parse(file.data, info, file.name));
		if (file.name == "jxl codestream") {
			CHECK(ret == PARSE_BARE_CODESTREAM && info.Fields == FIELD_NA && info.GetFields().empty(), file.name);
			continue;
		}
		CHECK(ret == PARSE_SUCCESS, file.name);
		CheckCamera(info, file.name != "jpeg", file.name);
		if (file.name.find("tiff") != std::string::npos)
			CHECK(info.ImageWidth == 640 && info.ImageHeight == 480 && info.BitsPerSample == 8, file.name);
		CHECK(!info.HasField(FIELD_ID_CompressedEXIF) && !info.HasField(FIELD_ID_CompressedXMP), file.name);
	}
	// neither too short nor unknown files are taken for one of the formats
	EXIFInfo info;
	for (unsigned length=0; length<=100; length+=20) {
		info.Make = "Maker";
		CHECK(info.parseFrom((const uint8_t*)NULL, length) == PARSE_INVALID_JPEG && info.Make.empty(), "null");
		CHECK(info.parseFromTIFFBlock(NULL, length) == PARSE_ABSENT_DATA && info.parseFromEXIFBox(NULL, length) == PARSE_ABSENT_DATA, "null");
		CHECK(info.parseFromEXIFSegment(NULL, length) == PARSE_ABSENT_DATA, "null");
#ifndef TINYEXIF_NO_XMP_SUPPORT
		CHECK(info.parseFromXMPSegment(NULL, length) == PARSE_ABSENT_DATA && info.parseFromXMPSegmentXML(NULL, length) == PARSE_ABSENT_DATA, "null");
#endif // TINYEXIF_NO_XMP_SUPPORT
	}
	CHECK(Parse(Bytes(), info, "empty") == PARSE_INVALID_JPEG, "empty");
	CHECK(Parse(Text("II"), info, "short") == PARSE_INVALID_JPEG, "short");
	CHECK(Parse(Text("MMMMMMMMMMMMMMMM"), info, "text") == PARSE_INVALID_JPEG, "text");
	// the metadata of the previous file is cleared even if the next one has none
	Parse(files.front().data, info, "reuse");
	CHECK(Parse(Text("\x89PNG\r\n"), info, "reuse") == PARSE_INVALID_JPEG && info.Make.empty() && info.Fields == FIELD_NA, "reuse");
	CHECK(Parse(Text("RIFF\x04\x00\x00\x00WAVE"), info, "reuse wav") == PARSE_INVALID_JPEG && info.Make.empty() && info.Fields == FIELD_NA, "reuse wav");
}

static void TestPNG() {
	// Verify test CRC helper against standard IEEE 802.3 vector ("123456789" -> 0xCBF43926)
	CHECK(PNGCRC32(Text("1234"), Text("56789")) == 0xcbf43926u, "png crc vector");

	const Bytes rawTiff(MakeTIFF(true, false, false));
	EXIFInfo info;
	// No metadata chunks
	CHECK(Parse(MakePNG({MakePNGChunk("IDAT", Bytes(32, 0xaa))}), info, "png absent") == PARSE_ABSENT_DATA, "png absent");
	// Bad CRC on first eXIf skipped; falls back to second valid eXIf
	CHECK(Parse(MakePNG({MakePNGChunk("eXIf", rawTiff, true), MakePNGChunk("eXIf", rawTiff, false)}), info, "png bad crc fallback") == PARSE_SUCCESS, "png bad crc fallback");
	CheckCamera(info, false, "png bad crc fallback");
	// Only bad CRC -> corrupt
	CHECK(Parse(MakePNG({MakePNGChunk("eXIf", rawTiff, true)}), info, "png only bad crc") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "png only bad crc");
	// Large IDAT skipped without reading pixel bytes
	const Bytes largeIDAT(MakePNG({MakePNGChunk("IDAT", Bytes(4*1024*1024, 0x55)), MakePNGChunk("eXIf", rawTiff)}));
	TestSource idatSource(largeIDAT);
	CHECK(info.parseFrom(idatSource) == PARSE_SUCCESS && idatSource.bytes < 2048, "png skip idat");
	// High-bit chunk length (> 0x7fffffff) stops scan cleanly
	Bytes badLen(MakePNG({}));
	Bytes evilChunk(Number(0x80000001u, 4, false));
	Append(evilChunk, Text("eXIf"));
	Append(evilChunk, rawTiff);
	Append(badLen, evilChunk);
	CHECK(Parse(badLen, info, "png high bit len") == PARSE_ABSENT_DATA, "png high bit len");
#ifndef TINYEXIF_NO_XMP_SUPPORT
	// Compressed iTXt (flag=1) and unrelated keyword skipped; valid uncompressed XMP read
	std::vector<Bytes> manyComp(9, MakeITXtChunk("XML:com.adobe.xmp", 1, "", "", g_XMP));
	manyComp.push_back(MakeITXtChunk("Description", 0, "", "", g_XMP));
	manyComp.push_back(MakeITXtChunk("XML:com.adobe.xmp", 0, "", "", g_XMP, true));
	manyComp.push_back(MakePNGChunk("eXIf", rawTiff));
	manyComp.push_back(MakeITXtChunk("XML:com.adobe.xmp", 0, "en-US", "xmp", g_XMP));
	CHECK(Parse(MakePNG(manyComp), info, "png itxt filtering") == PARSE_SUCCESS, "png itxt filtering");
	CheckCamera(info, true, "png itxt filtering");
	// Malformed iTXt (missing NUL terminators) rejected cleanly
	Bytes badITXt(Text("XML:com.adobe.xmp"));
	badITXt.push_back(0); badITXt.push_back(0); badITXt.push_back(0);
	Append(badITXt, Text("no-nul-here-at-all"));
	CHECK(Parse(MakePNG({MakePNGChunk("iTXt", badITXt)}), info, "png malformed itxt") == PARSE_CORRUPT_DATA, "png malformed itxt");
	// Corrupt eXIf cleared before valid XMP (rdf:about='DJI Meta Data' so drone-dji: parses with empty Make)
	const std::string djiXMP(XMP("<rdf:Description rdf:about='DJI Meta Data' xmlns:drone-dji='http://www.dji.com/drone-dji/1.0/' drone-dji:GimbalYawDegree='+12.5'/>"));
	TIFFBuilder half(true, false);
	Bytes partial(half.Finish(half.AddIFD({half.Ascii(0x010f, "Other"), half.Integer(0x8769, 4, 8)})));
	partial.resize(partial.size() + 2);
	partial[8] = 0xff;
	CHECK(Parse(MakePNG({MakePNGChunk("eXIf", partial), MakeITXtChunk("XML:com.adobe.xmp", 0, "", "", djiXMP)}), info, "png corrupt exif with xmp") == PARSE_SUCCESS, "png corrupt exif with xmp");
	CHECK(info.Fields == FIELD_XMP && info.Make.empty() && Near(info.GeoLocation.YawDegree, 12.5), "png corrupt exif cleared");
	// Oversized XMP payload rejected, and oversized iTXt chunk rejected without reading payload
	const Bytes overXML(MakePNG({MakeITXtChunk("XML:com.adobe.xmp", 0, "", "", std::string(1024*1024 + 100, ' '))}));
	CHECK(Parse(overXML, info, "png xml over budget") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "png xml over budget");
	const Bytes hugeXMP(MakePNG({MakeITXtChunk("XML:com.adobe.xmp", 0, "", "", std::string(1024*1024 + 5000, ' '))}));
	TestSource hugeSource(hugeXMP);
	CHECK(info.parseFrom(hugeSource) == PARSE_CORRUPT_DATA && hugeSource.bytes < 1024, "png huge xmp");
#endif // TINYEXIF_NO_XMP_SUPPORT
	// Chunk flood ends cleanly
	std::vector<Bytes> floodChunks(70000, MakePNGChunk("tIME", Bytes(7, 0)));
	const Bytes flood(MakePNG(floodChunks));
	TestSource floodSource(flood);
	CHECK(info.parseFrom(floodSource) == PARSE_ABSENT_DATA && floodSource.reads < 70000, "png chunk flood");
}

static void TestWebP() {
	const Bytes rawTiff(MakeTIFF(true, false, false));
	EXIFInfo info;
	// No metadata chunks
	CHECK(Parse(MakeWebP({MakeWebPChunk("VP8 ", Bytes(32, 0xaa))}), info, "webp absent") == PARSE_ABSENT_DATA, "webp absent");
	// Odd-length chunk padded correctly before EXIF
	CHECK(Parse(MakeWebP({MakeWebPChunk("VP8 ", Bytes(13, 0xbb), true), MakeWebPChunk("EXIF", rawTiff)}), info, "webp odd pad") == PARSE_SUCCESS, "webp odd pad");
	CheckCamera(info, false, "webp odd pad");
	// Odd-length final chunk with pad byte omitted
	Bytes oddTiff(rawTiff);
	if ((oddTiff.size() & 1u) == 0)
		oddTiff.push_back(0);
	CHECK(Parse(MakeWebP({MakeWebPChunk("EXIF", oddTiff, false)}), info, "webp omitted trailing pad") == PARSE_SUCCESS, "webp omitted trailing pad");
	CheckCamera(info, false, "webp omitted trailing pad");
	// riffSize < 4 rejected as corrupt
	Bytes badRiff(Text("RIFF"));
	Append(badRiff, Number(3, 4, true));
	Append(badRiff, Text("WEBP"));
	CHECK(Parse(badRiff, info, "webp tiny riffSize") == PARSE_CORRUPT_DATA, "webp tiny riffSize");
	// riffSize == 0xffffffffu clamped cleanly to fileSize without overflow
	Bytes maxRiff(MakeWebP({MakeWebPChunk("EXIF", rawTiff)}));
	std::fill(maxRiff.begin() + 4, maxRiff.begin() + 8, (uint8_t)0xff);
	CHECK(Parse(maxRiff, info, "webp max riffSize") == PARSE_SUCCESS, "webp max riffSize");
	CheckCamera(info, false, "webp max riffSize");
	// "Exif\0\0"-prefixed corrupt TIFF must NOT fall through to parseFromTIFFBlock
	Bytes prefixedCorrupt(Marker());
	Append(prefixedCorrupt, Text("II\x2a\x00\x00\x00\x00\x00")); // first IFD offset 0 < 4
	CHECK(Parse(MakeWebP({MakeWebPChunk("EXIF", prefixedCorrupt)}), info, "webp prefixed corrupt") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "webp prefixed corrupt");
	// Large VP8 skipped without reading pixel bytes
	const Bytes largeVP8(MakeWebP({MakeWebPChunk("VP8 ", Bytes(4*1024*1024, 0x55)), MakeWebPChunk("EXIF", rawTiff)}));
	TestSource vp8Source(largeVP8);
	CHECK(info.parseFrom(vp8Source) == PARSE_SUCCESS && vp8Source.bytes < 2048, "webp skip vp8");
	// Corrupt first EXIF cleared; falls back to second valid EXIF
	TIFFBuilder half(true, false);
	Bytes partial(half.Finish(half.AddIFD({half.Ascii(0x010f, "Other"), half.Integer(0x8769, 4, 8)})));
	partial.resize(partial.size() + 2);
	partial[8] = 0xff;
	CHECK(Parse(MakeWebP({MakeWebPChunk("EXIF", partial), MakeWebPChunk("EXIF", rawTiff)}), info, "webp corrupt exif fallback") == PARSE_SUCCESS, "webp corrupt exif fallback");
	CheckCamera(info, false, "webp corrupt exif fallback");
#ifndef TINYEXIF_NO_XMP_SUPPORT
	// Corrupt EXIF cleared before valid XMP (odd-length XML, rdf:about='DJI Meta Data')
	const std::string oddXMP(XMP("<rdf:Description rdf:about='DJI Meta Data' xmlns:drone-dji='http://www.dji.com/drone-dji/1.0/' drone-dji:GimbalYawDegree='+12.5'/>") + " ");
	CHECK(Parse(MakeWebP({MakeWebPChunk("EXIF", partial), MakeWebPChunk("XMP ", Text(oddXMP))}), info, "webp corrupt exif with xmp") == PARSE_SUCCESS, "webp corrupt exif with xmp");
	CHECK(info.Fields == FIELD_XMP && info.Make.empty() && Near(info.GeoLocation.YawDegree, 12.5), "webp corrupt exif cleared");
	// Oversized XMP chunk rejected without reading
	const Bytes hugeXMP(MakeWebP({MakeWebPChunk("XMP ", Bytes(1024*1024 + 1, ' '))}));
	TestSource hugeSource(hugeXMP);
	CHECK(info.parseFrom(hugeSource) == PARSE_CORRUPT_DATA && hugeSource.bytes < 1024, "webp huge xmp");
#endif // TINYEXIF_NO_XMP_SUPPORT
	// Chunk flood ends cleanly
	std::vector<Bytes> floodChunks(70000, MakeWebPChunk("JUNK", Bytes(2, 0)));
	const Bytes flood(MakeWebP(floodChunks));
	TestSource floodSource(flood);
	CHECK(info.parseFrom(floodSource) == PARSE_ABSENT_DATA && floodSource.reads < 70000, "webp chunk flood");
}

static void TestTIFF() {
	// a thumbnail in the first IFD, as raw formats have: its size is not that of the image
	TIFFBuilder tiff(true, false);
	TIFFBuilder::Tags tags;
	tags.push_back(tiff.Integer(0x00fe, 4, 1));
	tags.push_back(tiff.Integer(0x0100, 4, 160));
	tags.push_back(tiff.Integer(0x0101, 4, 120));
	tags.push_back(tiff.Ascii(0x010f, "Maker"));
	EXIFInfo info;
	CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, "thumbnail") == PARSE_SUCCESS, "thumbnail");
	CHECK(info.Make == "Maker" && !info.HasField(FIELD_ID_ImageWidth) && info.ImageWidth == 0, "thumbnail");
	// the metadata of a large file is reached without reading the image
	TIFFBuilder large(false, true);
	large.data.resize(8*1024*1024, 0);
	tags.assign(1, large.Ascii(0x010f, "Maker"));
	const uint16_t tables[] = {0x0111, 0x0117, 0x0140, 0x0144, 0x0145, 0x8649, 0x8773};
	for (size_t i=0; i<sizeof(tables)/sizeof(tables[0]); ++i)
		tags.push_back(large.Raw(tables[i], 1, Bytes(20000)));
	tags.push_back(large.Raw(0xc000, 1, Bytes(200000))); // over the limit of any tag
	const Bytes& data(large.Finish(large.AddIFD(tags)));
	TestSource source(data);
	CHECK(info.parseFrom(source) == PARSE_SUCCESS && info.Make == "Maker" && source.bytes < 1024, "large");
}

// An entry says the width of its value twice, through its format and through the type of the
// file, and only some formats are offsets. The pointer is the last entry, for the sanitizers
// to see a read wider than its field.
static void TestTIFFPointers() {
	EXIFInfo info;
	for (int variant=0; variant<4; ++variant) {
		const bool intel(variant%2 == 0), big(variant >= 2);
		for (uint16_t format=0; format<20; ++format) {
			for (uint16_t count=0; count<3; ++count) {
				TIFFBuilder tiff(intel, big);
				TIFFBuilder::Tags gps, tags;
				gps.push_back(tiff.Rationals(6, {12345, 100}));
				const uint64_t gpsIFD(tiff.AddIFD(gps));
				const bool is32(format == 4 || format == 13), is64(format == 16 || format == 18);
				tags.push_back(tiff.Ascii(0x010f, "Maker"));
				const TIFFBuilder::Tag pointer = {0x8825, format, count, Number(gpsIFD, big && !is32 ? 8 : 4, intel)};
				tags.push_back(pointer);
				const std::string name("pointer " + std::to_string(variant) + " " + std::to_string(format) + " " + std::to_string(count));
				CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, name) == PARSE_SUCCESS && info.Make == "Maker", name);
				CHECK(info.GeoLocation.hasAltitude() == (count == 1 && (is32 || (big && is64))), name);
			}
		}
	}
	// the size of the image as LONG8, which only a BigTIFF can hold in an entry
	for (int variant=0; variant<4; ++variant) {
		const bool big(variant >= 2);
		TIFFBuilder tiff(variant%2 == 0, big);
		TIFFBuilder::Tags tags;
		tags.push_back(tiff.Integer(0x0100, 16, 640));
		tags.push_back(tiff.Integer(0x0101, 16, 480));
		CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, "LONG8") == PARSE_SUCCESS, "LONG8");
		CHECK(info.ImageWidth == (big ? 640u : 0u) && info.ImageHeight == (big ? 480u : 0u), "LONG8");
		tags[0] = tiff.Integer(0x0100, 16, (1ull << 32) + 640);
		CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, "over 32 bits") == PARSE_SUCCESS && info.ImageWidth == 0, "over 32 bits");
	}
	// a size is a single value: two LONGs, whose offset a classic entry holds, are none
	for (int big=0; big<2; ++big) {
		TIFFBuilder tiff(true, big != 0);
		TIFFBuilder::Tags tags;
		tags.push_back(tiff.Integers(0x00fe, 4, {0, 1}));
		tags.push_back(tiff.Integers(0x0100, 4, {640, 1}));
		tags.push_back(tiff.Integers(0x0101, 4, {480, 1}));
		CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, "two sizes") == PARSE_SUCCESS, "two sizes");
		CHECK(info.ImageWidth == 0 && info.ImageHeight == 0, "two sizes");
	}
}

// The fixed values of the header of a BigTIFF, and an IFD that would overlap it
static void TestBigTIFFHeader() {
	EXIFInfo info;
	for (int intel=0; intel<2; ++intel) {
		const Bytes valid(MakeTIFF(intel != 0, true));
		for (size_t position=4; position<8; ++position) {
			Bytes file(valid);
			file[position] ^= 1;
			CHECK(Parse(file, info, "BigTIFF header") == PARSE_CORRUPT_DATA, "BigTIFF header");
		}
		for (unsigned offset=0; offset<16; ++offset) {
			Bytes file(valid);
			const Bytes number(Number(offset, 8, intel != 0));
			std::copy(number.begin(), number.end(), file.begin() + 8);
			CHECK(Parse(file, info, "BigTIFF offset") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "BigTIFF offset " + std::to_string(offset));
		}
	}
}

// SHORTs are in the entry if they fit, two of them in a classic one and four in a BigTIFF, and
// at its offset if not
static void TestShortValues() {
	EXIFInfo info;
	for (int variant=0; variant<6; ++variant) {
		const bool intel(variant%2 == 0), big(variant/2 == 1), jpeg(variant/2 == 2);
		for (unsigned count=1; count<=5; ++count) {
			const std::string name("shorts " + std::to_string(variant) + " " + std::to_string(count));
			std::vector<uint64_t> bits, area;
			for (unsigned i=0; i<count; ++i) {
				bits.push_back(12 + i);
				area.push_back(1001 + i);
			}
			TIFFBuilder tiff(intel, big);
			TIFFBuilder::Tags exif, image;
			exif.push_back(tiff.Integers(0x9214, 3, area));
			const uint64_t exifIFD(tiff.AddIFD(exif));
			image.push_back(tiff.Integers(0x0102, 3, bits));
			image.push_back(tiff.Integer(0x8769, 4, exifIFD));
			Bytes file(tiff.Finish(tiff.AddIFD(image)));
			if (jpeg)
				file = MakeJPEG(file);
			CHECK(Parse(file, info, name) == PARSE_SUCCESS, name);
			CHECK(info.HasField(FIELD_ID_BitsPerSample) && info.BitsPerSample == 12, name);
			// 2 to 4 values are valid
			const bool isValid(count >= 2 && count <= 4);
			CHECK(info.HasField(FIELD_ID_SubjectArea) == isValid, name);
			CHECK(isValid ? info.SubjectArea.size() == count && std::equal(area.begin(), area.end(), info.SubjectArea.begin()) : info.SubjectArea.empty(), name);
		}
		// three values past the end of the file are absent, not read from the entry
		TIFFBuilder tiff(intel, false);
		TIFFBuilder::Tags image;
		for (unsigned i=0; i<2; ++i) {
			const TIFFBuilder::Tag tag = {(uint16_t)(i ? 0x9214 : 0x0102), 3, 3, Number(60000, 4, intel)};
			image.push_back(tag);
		}
		const Bytes file(tiff.Finish(tiff.AddIFD(image)));
		CHECK(Parse(jpeg ? MakeJPEG(file) : file, info, "shorts outside") == PARSE_SUCCESS, "shorts outside");
		CHECK(!info.HasField(FIELD_ID_BitsPerSample) && !info.HasField(FIELD_ID_SubjectArea) && info.SubjectArea.empty(), "shorts outside");
	}
}

// The same for the fields of a single value, if a file states more: the first is the one read
static void TestExtraValues() {
	EXIFInfo info;
	for (int intel=0; intel<2; ++intel)
		for (unsigned count=1; count<=6; ++count)
			for (int isOutside=0; isOutside<2; ++isOutside) {
				const std::string name("values " + std::to_string(count) + (isOutside ? " outside" : ""));
				TIFFBuilder tiff(intel != 0, false);
				// entries that point past the end of the file, unless the values are in them
				const auto outside = [&](TIFFBuilder::Tag tag) {
					if (isOutside && tag.value.size() > 4)
						tag.value = Number(60000, 4, tiff.intel);
					return tag;
				};
				std::vector<uint64_t> widths, floats;
				for (unsigned i=0; i<count; ++i) {
					widths.push_back(1001 + i);
					floats.push_back(i ? 0x40000000 : 0x3fc00000); // 1.5, then 2
				}
				Bytes refs(count, 7);
				refs[0] = 1;
				TIFFBuilder::Tag speed(tiff.Integers(3, 4, floats));
				speed.format = 11;
				// the MakerNote of a DJI: an IFD, whose offsets count from the start of the EXIF
				const size_t noteIFD((size_t)tiff.AddIFD({tiff.Ascii(1, "DJI"), outside(speed)}));
				const Bytes note(tiff.data.begin() + (std::ptrdiff_t)noteIFD, tiff.data.end());
				const uint64_t exifIFD(tiff.AddIFD({tiff.Raw(0x927c, 7, note), outside(tiff.Integers(0xa002, 4, widths))}));
				const uint64_t gpsIFD(tiff.AddIFD({outside(tiff.Raw(5, 1, refs)), tiff.Rationals(6, {12345, 100})}));
				const Bytes& data(tiff.Finish(tiff.AddIFD({tiff.Ascii(0x010f, "DJI"), tiff.Integer(0x8769, 4, exifIFD), tiff.Integer(0x8825, 4, gpsIFD)})));
				CHECK(Parse(MakeJPEG(data), info, name) == PARSE_SUCCESS, name);
				const bool has32(count == 1 || !isOutside), has8(count <= 4 || !isOutside);
				CHECK(info.HasField(FIELD_ID_ImageWidth) == has32 && info.ImageWidth == (has32 ? 1001u : 0u), name);
				CHECK(info.HasField(FIELD_ID_GeoLocation_SpeedX) == has32 && (!has32 || Near(info.GeoLocation.SpeedX, 1.5)), name);
				CHECK(info.HasField(FIELD_ID_GeoLocation_AltitudeRef) == has8 && Near(info.GeoLocation.Altitude, has8 ? -123.45 : 123.45), name);
			}
}

static void TestTIFFLimits() {
	EXIFInfo info;
	// thousands of pointers to the same IFD, or to the one holding them, are followed once
	for (int self=0; self<2; ++self) {
		TIFFBuilder tiff(true, false);
		TIFFBuilder::Tags sub;
		for (uint32_t i=0; i<4096; ++i)
			sub.push_back(tiff.Integer((uint16_t)(0x9000+i), 4, i));
		const uint64_t target(self ? tiff.data.size() : tiff.AddIFD(sub));
		TIFFBuilder::Tags tags;
		for (uint32_t i=0; i<4096; ++i)
			tags.push_back(tiff.Integer(i%2 ? 0x8769 : 0x8825, 4, target));
		const Bytes& data(tiff.Finish(tiff.AddIFD(tags)));
		TestSource source(data);
		info.parseFrom(source);
		CHECK(source.reads < 20 && source.bytes < 200*1024, "repeated pointers");
	}
	// more entries than any IFD has, all in the file
	TIFFBuilder tiff(true, false);
	TIFFBuilder::Tags tags;
	for (uint32_t i=0; i<5000; ++i)
		tags.push_back(tiff.Integer((uint16_t)i, 4, i));
	CHECK(Parse(tiff.Finish(tiff.AddIFD(tags)), info, "many entries") == PARSE_CORRUPT_DATA, "many entries");
	// every entry holding the largest value read, all of them the same bytes: the copies are bounded
	TIFFBuilder copies(true, false);
	copies.data.resize(8 + 64*1024, 0);
	const uint64_t position(copies.data.size());
	Append(copies.data, Number(4096, 2, true));
	for (uint32_t i=0; i<4096; ++i) {
		Append(copies.data, Number(0xc000+i, 2, true));
		Append(copies.data, Number(1, 2, true));
		Append(copies.data, Number(64*1024, 4, true));
		Append(copies.data, Number(8, 4, true));
	}
	Append(copies.data, Number(0, 4, true));
	const Bytes& data(copies.Finish(position));
	TestSource source(data);
	CHECK(info.parseFrom(source) == PARSE_SUCCESS && source.bytes < 17*1024*1024, "large values");
}

static void TestBlocks() {
	const Bytes tiff(MakeTIFF(false, false, false));
	EXIFInfo info;
	info.clear();
	CHECK(info.parseFromTIFFBlock(tiff.data(), (unsigned)tiff.size()) == PARSE_SUCCESS && info.Make == "DJI", "block");
	CHECK(info.parseFromTIFFBlock(NULL, 0) == PARSE_ABSENT_DATA, "no block");
	CHECK(info.parseFromTIFFBlock(tiff.data(), 7) == PARSE_CORRUPT_DATA, "short block");
	const struct {
		const char* name;
		Bytes box;
		int ret;
	} boxes[] = {
		{"offset 0", EXIFBox(tiff), PARSE_SUCCESS},
		{"offset to the header", EXIFBox(6, Marker(), tiff), PARSE_SUCCESS},
		{"marker not counted", EXIFBox(0, Marker(), tiff), PARSE_SUCCESS},
		{"padding", EXIFBox(3, Bytes(3, 0), tiff), PARSE_SUCCESS},
		{"offset past the end", EXIFBox((uint32_t)tiff.size(), Bytes(), tiff), PARSE_CORRUPT_DATA},
		{"offset wrapping around", EXIFBox(0xffffffff, Bytes(), tiff), PARSE_CORRUPT_DATA},
		{"offset only", Bytes(4, 0), PARSE_CORRUPT_DATA},
		{"cut offset", Bytes(3, 0), PARSE_CORRUPT_DATA},
		{"empty", Bytes(), PARSE_ABSENT_DATA},
	};
	for (size_t i=0; i<sizeof(boxes)/sizeof(boxes[0]); ++i) {
		info.clear();
		CHECK(info.parseFromEXIFBox(boxes[i].box.data(), (unsigned)boxes[i].box.size()) == boxes[i].ret, boxes[i].name);
		CHECK((info.Make == "DJI") == (boxes[i].ret == PARSE_SUCCESS), boxes[i].name);
	}
}

static void TestCompressed() {
#ifndef TINYEXIF_NO_XMP_SUPPORT
	const bool withXMP(true);
#else
	const bool withXMP(false); // the xml boxes are not looked at
#endif // TINYEXIF_NO_XMP_SUPPORT
	const Bytes exif(EXIFBox(MakeTIFF(true, false, false))), xml(Text(g_XMP));
	const Bytes both(MakeJXL({MakeBrob("Exif", exif), MakeBrob("xml ", xml)}));
	const Bytes onlyXMP(MakeJXL({MakeBox("Exif", exif), MakeBrob("xml ", xml)}));
	EXIFInfo info;
	// no function: reported, never silently dropped
	CHECK(Parse(both, info, "none", NULL) == PARSE_COMPRESSED_DATA && info.Fields == FIELD_NA, "none");
	CHECK(info.HasField(FIELD_ID_CompressedEXIF) && info.HasField(FIELD_ID_CompressedXMP) == withXMP, "none");
	CHECK(Parse(onlyXMP, info, "XMP", NULL) == PARSE_SUCCESS && info.Fields == FIELD_EXIF, "XMP");
	CHECK(!info.HasField(FIELD_ID_CompressedEXIF) && info.HasField(FIELD_ID_CompressedXMP) == withXMP, "XMP");
	CHECK(std::string(FieldName(FIELD_ID_CompressedXMP)) == "CompressedXMP", "name");
	// the user data gets to the function, called once per box
	unsigned calls(0);
	CHECK(info.parseFrom(both.data(), (unsigned)both.size(), Unstore, &calls) == PARSE_SUCCESS && calls == (withXMP ? 2u : 1u), "calls");
	CheckCamera(info, true, "calls");
	// but not for an empty box, which is corrupt with or without a function
	const Bytes empty(MakeJXL({MakeBox("brob", Text("Exif")), MakeBox("brob", Text("xml "))}));
	calls = 0;
	CHECK(info.parseFrom(empty.data(), (unsigned)empty.size(), Unstore, &calls) == PARSE_CORRUPT_DATA && calls == 0, "empty");
	CHECK(Parse(empty, info, "empty", NULL) == PARSE_CORRUPT_DATA && info.GetFields().empty(), "empty");
	// a function that fails or ignores the limit
	Bytes corrupt(both);
	std::replace(corrupt.begin(), corrupt.end(), (uint8_t)0x5a, (uint8_t)0x5b);
	CHECK(Parse(corrupt, info, "corrupt") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "corrupt");
	CHECK(Parse(both, info, "overflow", Overflow) == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA, "overflow");
}

static void TestJXLBoxes() {
	const Bytes exif(EXIFBox(MakeTIFF(true, false, false)));
	EXIFInfo info;
	CHECK(Parse(MakeJXL({MakeBox("jxlc", Bytes(9))}), info, "no metadata") == PARSE_ABSENT_DATA, "no metadata");
	// what precedes a malformed box is kept, what follows it can not be found
	Bytes broken(MakeBox("jxlp", Bytes(8)));
	broken[3] = 7;
	CHECK(Parse(MakeJXL({MakeBox("Exif", exif), broken}), info, "broken after") == PARSE_SUCCESS, "broken after");
	CHECK(Parse(MakeJXL({broken, MakeBox("Exif", exif)}), info, "broken before") == PARSE_ABSENT_DATA, "broken before");
	Bytes wrap(MakeBox("jxlp", Bytes(8), SIZE_64));
	std::fill(wrap.begin()+8, wrap.begin()+16, (uint8_t)0xff);
	CHECK(Parse(MakeJXL({wrap, MakeBox("Exif", exif)}), info, "64-bit wrap") == PARSE_ABSENT_DATA, "64-bit wrap");
	// a compressed box too short for its type does not hide what follows it
	for (unsigned size=0; size<4; ++size) {
		const Bytes shortBox(MakeBox("brob", Bytes(size, 'E')));
		CHECK(Parse(MakeJXL({shortBox}), info, "short brob") == PARSE_ABSENT_DATA, "short brob");
		CHECK(Parse(MakeJXL({shortBox, MakeBox("Exif", exif)}), info, "short brob") == PARSE_SUCCESS, "short brob");
		CheckCamera(info, false, "short brob");
	}
	// a flood of empty boxes ends after a while
	Bytes flood(MakeJXL({}));
	for (unsigned i=0; i<100000; ++i)
		Append(flood, MakeBox("free", Bytes()));
	TestSource source(flood);
	CHECK(info.parseFrom(source) == PARSE_ABSENT_DATA && source.reads < 70000, "flood");
	// the first EXIF box that can be parsed is used, without anything of the ones before it
	TIFFBuilder half(true, false);
	const TIFFBuilder::Tags other = {half.Ascii(0x010f, "Other camera"), half.Ascii(0x0131, "Software"), half.Integer(0x8769, 4, 8)};
	Bytes partial(half.Finish(half.AddIFD(other)));
	partial.resize(partial.size() + 2);
	partial[8] = 0xff; // the entries of the Exif IFD, which do not fit
	const Bytes corrupt(EXIFBox(partial)), brob(MakeBrob("Exif", exif));
	CHECK(Parse(MakeJXL({MakeBox("Exif", corrupt)}), info, "corrupt box") == PARSE_CORRUPT_DATA, "corrupt box");
	CHECK(info.Fields == FIELD_NA && info.GetFields().empty() && info.Make.empty() && info.Software.empty(), "corrupt box");
#ifndef TINYEXIF_NO_XMP_SUPPORT
	// the same with an XMP packet in the corrupt box, which must not replace the one of the file
	const std::string roll("<rdf:Description rdf:about='DJI Meta Data' drone-dji:GimbalRollDegree=");
	TIFFBuilder packet(true, false);
	const TIFFBuilder::Tags withXMP = {packet.Ascii(0x010f, "Other camera"), packet.Raw(0x02bc, 7, Text(XMP(roll + "'1'/>"))), packet.Integer(0x8769, 4, 8)};
	partial = packet.Finish(packet.AddIFD(withXMP));
	partial[9] = 0xff;
	const Bytes corrupts[] = {corrupt, EXIFBox(partial)}, xml(MakeBox("xml ", Text(XMP(roll + "'2' tiff:Orientation='6'/>"))));
	for (int i=0; i<2; ++i) {
		const Bytes box(MakeBox("Exif", corrupts[i]));
		CHECK(Parse(MakeJXL({box}), info, "corrupt alone") == PARSE_CORRUPT_DATA && info.Fields == FIELD_NA && info.GetFields().empty(), "corrupt alone");
		CHECK(Parse(MakeJXL({box, xml}), info, "corrupt and xml") == PARSE_SUCCESS && info.Fields == FIELD_XMP, "corrupt and xml");
		CHECK(info.Make.empty() && info.Software.empty() && info.Orientation == 6 && Near(info.GeoLocation.RollDegree, 2), "corrupt and xml");
	}
#endif // TINYEXIF_NO_XMP_SUPPORT
	for (unsigned before=0; before<9; ++before) {
		std::vector<Bytes> boxes(before, MakeBox("Exif", corrupt));
		boxes.push_back(MakeBox("Exif", exif));
		boxes.push_back(MakeBox("Exif", corrupt));
		const int ret(Parse(MakeJXL(boxes), info, "corrupt boxes"));
		CHECK(ret == (before < 8 ? PARSE_SUCCESS : PARSE_CORRUPT_DATA), "corrupt boxes");
		if (ret == PARSE_SUCCESS) {
			CheckCamera(info, false, "corrupt boxes");
			CHECK(info.Software.empty(), "corrupt boxes");
		}
	}
	CHECK(Parse(MakeJXL({brob, MakeBox("Exif", exif)}), info, "after compressed", NULL) == PARSE_SUCCESS, "after compressed");
	CheckCamera(info, false, "after compressed");
	CHECK(info.HasField(FIELD_ID_CompressedEXIF), "after compressed");
	for (int order=0; order<2; ++order) {
		const Bytes file(order ? MakeJXL({brob, MakeBox("Exif", corrupt)}) : MakeJXL({MakeBox("Exif", corrupt), brob}));
		CHECK(Parse(file, info, "only compressed", NULL) == PARSE_COMPRESSED_DATA && info.HasField(FIELD_ID_CompressedEXIF), "only compressed");
	}
	// a metadata box over the size limit is not read
	const Bytes large(MakeJXL({MakeBox("xml ", Bytes(1024*1024+1, ' ')), MakeBox("Exif", Bytes(16*1024*1024+1))}));
	TestSource largeSource(large);
	CHECK(info.parseFrom(largeSource) == PARSE_CORRUPT_DATA && largeSource.bytes < 100, "large box");
}

// Every field, for two results to be compared in full
static std::string Describe(const EXIFInfo& info) {
	std::ostringstream os;
	os.precision(17);
	const std::vector<FieldID> fields(info.GetFields());
	for (size_t i=0; i<fields.size(); ++i)
		os << FieldName(fields[i]) << '|';
	const auto add = [&os](std::initializer_list<double> values) {
		for (double value: values)
			os << value << '|';
	};
	const auto addText = [&os](std::initializer_list<std::string> values) {
		for (const std::string& value: values)
			os << value.size() << ':' << value << '|';
	};
	add({(double)info.Fields, (double)info.ImageWidth, (double)info.ImageHeight, (double)info.RelatedImageWidth, (double)info.RelatedImageHeight,
		(double)info.Orientation, info.XResolution, info.YResolution, (double)info.ResolutionUnit, (double)info.BitsPerSample, info.ExposureTime, info.FNumber,
		(double)info.ExposureProgram, (double)info.ISOSpeedRatings, info.ShutterSpeedValue, info.ApertureValue, info.MaxApertureValue, info.BrightnessValue,
		info.ExposureBiasValue, info.SubjectDistance, info.FocalLength, (double)info.Flash, (double)info.MeteringMode, (double)info.LightSource, (double)info.ProjectionType});
	addText({info.ImageDescription, info.Make, info.Model, info.SerialNumber, info.Software, info.DateTime, info.DateTimeOriginal,
		info.DateTimeDigitized, info.SubSecTimeOriginal, info.Copyright});
	for (size_t i=0; i<info.SubjectArea.size(); ++i)
		add({(double)info.SubjectArea[i]});
	add({info.Calibration.FocalLength, info.Calibration.OpticalCenterX, info.Calibration.OpticalCenterY, (double)info.Distortion.DewarpFlag,
		info.Distortion.K1, info.Distortion.K2, info.Distortion.P1, info.Distortion.P2, info.Distortion.K3});
	const EXIFInfo::LensInfo_t& lens(info.LensInfo);
	add({lens.FStopMin, lens.FStopMax, lens.FocalLengthMin, lens.FocalLengthMax, lens.DigitalZoomRatio, lens.FocalLengthIn35mm,
		lens.FocalPlaneXResolution, lens.FocalPlaneYResolution, (double)lens.FocalPlaneResolutionUnit});
	const EXIFInfo::Geolocation_t& geo(info.GeoLocation);
	add({geo.Latitude, geo.Longitude, geo.Altitude, (double)geo.AltitudeRef, geo.RelativeAltitude, geo.RollDegree, geo.PitchDegree, geo.YawDegree,
		geo.SpeedX, geo.SpeedY, geo.SpeedZ, geo.AccuracyXY, geo.AccuracyZ, geo.GPSDOP, (double)geo.GPSDifferential,
		geo.GPSImgDirection, (double)geo.GPSImgDirectionRef, geo.GPSSpeed, (double)geo.GPSSpeedRef, geo.GPSTrack, (double)geo.GPSTrackRef, (double)geo.RtkFlag,
		geo.LatComponents.degrees, geo.LatComponents.minutes, geo.LatComponents.seconds, (double)geo.LatComponents.direction,
		geo.LonComponents.degrees, geo.LonComponents.minutes, geo.LonComponents.seconds, (double)geo.LonComponents.direction});
	const EXIFInfo::GPano_t& pano(info.GPano);
	add({pano.PosePitchDegrees, pano.PoseRollDegrees, pano.PoseHeadingDegrees, (double)pano.CroppedAreaImageWidthPixels, (double)pano.CroppedAreaImageHeightPixels,
		(double)pano.FullPanoWidthPixels, (double)pano.FullPanoHeightPixels, (double)pano.CroppedAreaLeftPixels, (double)pano.CroppedAreaTopPixels});
	const EXIFInfo::MicroVideo_t& video(info.MicroVideo);
	add({(double)video.HasMicroVideo, (double)video.MicroVideoVersion, (double)video.MicroVideoOffset, (double)video.HasMotionPhoto, (double)video.MotionPhotoLength});
	addText({info.ShutterType, lens.Make, lens.Model, geo.GPSMapDatum, geo.GPSTimeStamp, geo.GPSDateStamp, pano.ProjectionType, video.MotionPhotoMime});
	for (size_t i=0; i<info.MPImages.size(); ++i) {
		const EXIFInfo::MPImage_t& image(info.MPImages[i]);
		add({(double)image.Type, (double)image.Format, (double)image.Flags, (double)image.Length, (double)image.Offset});
	}
	return os.str();
}

// A JPEG whose skipped segments are larger than the buffer of any stream
static Bytes MakeLongJPEG() {
	const Bytes other(20000, 0xa5), xmp(Text(std::string("http://ns.adobe.com/xap/1.0/\0", 29) + g_XMP));
	return MakeJPEG(std::vector<Bytes>({MakeSegment(0xe0, Bytes(100, 0xa5)), MakeSegment(0xe2, other), EXIFSegment(MakeTIFF(true, false, false)),
		MakeSegment(0xe2, other), MakeSegment(0xed, Bytes(3000, 0xa5)), MakeSegment(0xe1, xmp), MakeSegment(0xdb, other)}));
}
static bool ReadFile(const char* path, Bytes& data) {
	std::ifstream stream(path, std::ios::binary);
	data.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
	return !data.empty();
}
static int WriteOutput(const Bytes& data) {
#ifdef _WIN32
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	return std::fwrite(data.data(), 1, data.size(), stdout) == data.size() ? 0 : 1;
}

// Parse a JPEG from a real pipe, written by another process of this program, and compare the
// result with the one of 'data'; 'path' is the file holding it, or empty for the generated one
static const char* g_program(NULL);
static bool IsSamePiped(const std::string& path, const Bytes& data) {
	std::string command("\"" + std::string(g_program) + "\" --write" + (path.empty() ? "" : " \"" + path + "\""));
	EXIFInfo info, reference;
	int ret(-1);
#if defined(_MSC_VER)
	command = "\"" + command + "\""; // cmd.exe removes the outer quotes
	std::FILE* const pipe(_popen(command.c_str(), "rb"));
	if (pipe == NULL)
		return false;
	{
		std::ifstream stream(pipe);
		ret = info.parseFrom(stream);
	}
	_pclose(pipe);
#elif !defined(_WIN32)
	std::FILE* const pipe(popen(command.c_str(), "r"));
	if (pipe == NULL)
		return false;
	{
		std::ifstream stream(("/dev/fd/" + std::to_string(fileno(pipe))).c_str(), std::ios::binary);
		ret = info.parseFrom(stream);
	}
	pclose(pipe);
#else
	return true; // the runtime has no way to make a stream of a pipe
#endif
	return ret == reference.parseFrom(data.data(), (unsigned)data.size()) && Describe(info) == Describe(reference);
}
static int ComparePiped(int count, const char** paths) {
	int differ(0);
	for (int i=0; i<count; ++i) {
		Bytes data;
		if (!ReadFile(paths[i], data)) {
			std::printf("error: can not read '%s'\n", paths[i]);
			return 1;
		}
		if (!IsSamePiped(paths[i], data)) {
			std::printf("FAILED: '%s' differs when read from a pipe\n", paths[i]);
			++differ;
		}
	}
	std::printf("%d files read from a pipe, %d differ\n", count, differ);
	return differ ? 1 : 0;
}

static void TestStreams() {
	EXIFInfo info;
	// a file inside a larger stream starts where the stream is
	const std::string prefix("some other data");
	const std::vector<File> files(MakeFiles());
	for (size_t i=0; i<files.size(); ++i) {
		std::istringstream stream(prefix + std::string(files[i].data.begin(), files[i].data.end()));
		stream.seekg((std::streamoff)prefix.size());
		EXIFInfo reference;
		const int ret(reference.parseFrom(files[i].data.data(), (unsigned)files[i].data.size(), Unstore, NULL));
		CHECK(info.parseFrom(stream, Unstore, NULL) == ret && Same(info, reference), files[i].name);
	}
	// a stream that can not seek still gives the metadata of a JPEG, and only of a JPEG
	for (size_t i=0; i<files.size(); ++i) {
		PipeBuffer buffer(files[i].data);
		std::istream stream(&buffer);
		CHECK(info.parseFrom(stream) == (files[i].name == "jpeg" ? PARSE_SUCCESS : PARSE_INVALID_JPEG), files[i].name);
	}
	// also of one with other segments around the metadata, and cut anywhere
	const Bytes other(300, 0xa5), xmp(Text(std::string("http://ns.adobe.com/xap/1.0/\0", 29) + g_XMP));
	const Bytes jpeg(MakeJPEG(std::vector<Bytes>({MakeSegment(0xe0, other), MakeSegment(0xfe, other), EXIFSegment(MakeTIFF(true, false, false)),
		MakeSegment(0xe2, other), MakeSegment(0xed, other), MakeSegment(0xe1, xmp), MakeSegment(0xdb, other)})));
	for (size_t length=1; length<=jpeg.size(); ++length) {
		const Bytes cut(jpeg.begin(), jpeg.begin() + (std::ptrdiff_t)length);
		EXIFInfo reference;
		const int ret(reference.parseFrom(cut.data(), (unsigned)cut.size()));
		PipeBuffer buffer(cut);
		std::istream stream(&buffer);
		CHECK(info.parseFrom(stream) == ret && Same(info, reference), "segments " + std::to_string(length));
		if (length == jpeg.size())
			CheckCamera(info, true, "segments");
	}
	CHECK(IsSamePiped("", MakeLongJPEG()), "pipe");
	// a file that can not be read any more from some point on
	for (size_t i=0; i<files.size(); ++i)
		for (unsigned reads=0; reads<40; ++reads) {
			TestSource source(files[i].data, reads);
			const int ret(info.parseFrom(source, Unstore, NULL));
			CHECK(reads > 0 || ret == PARSE_INVALID_JPEG, files[i].name);
		}
	// or only at one of the reads: the rest is read, from a stream as from a source. A stream
	// has one read more, of the 2 bytes that tell a JPEG.
	for (size_t i=0; i<files.size(); ++i)
		for (unsigned read=1; read<20 && files[i].name != "jpeg"; ++read) {
			TestSource source(files[i].data, UINT32_MAX, read);
			EXIFInfo reference;
			const int ret(reference.parseFrom(source, Unstore, NULL));
			FailingBuffer buffer(files[i].data, read+1);
			std::istream stream(&buffer);
			CHECK(info.parseFrom(stream, Unstore, NULL) == ret && Same(info, reference), files[i].name + " failed read " + std::to_string(read));
		}
}

#ifndef TINYEXIF_NO_XMP_SUPPORT
static void TestXMPDescriptions() {
	// the first description that has a property gives it
	const std::string xmp(XMP(
		"<rdf:Description rdf:about=''/>"
		"<rdf:Description rdf:about='DJI Meta Data' xmlns:drone-dji='d' drone-dji:GimbalRollDegree='1'/>"
		"<rdf:Description rdf:about='' xmlns:drone-dji='d' drone-dji:GimbalRollDegree='2' xmlns:GCamera='g'>"
			"<GCamera:MotionPhoto>1</GCamera:MotionPhoto></rdf:Description>"
		"<rdf:Description rdf:about='' xmlns:Container='c' xmlns:Item='i'><Container:Directory><rdf:Seq><rdf:li>"
			"<Container:Item Item:Mime='video/mp4' Item:Length='77'/></rdf:li></rdf:Seq></Container:Directory></rdf:Description>"));
	EXIFInfo info;
	info.clear();
	CHECK(info.parseFromXMPSegmentXML(xmp.data(), (unsigned)xmp.size()) == PARSE_SUCCESS, "descriptions");
	CHECK(Near(info.GeoLocation.RollDegree, 1), "descriptions");
	CHECK(info.MicroVideo.HasMotionPhoto == 1 && info.MicroVideo.MotionPhotoLength == 77, "descriptions");
	// a directory without a video does not hide the one that has it
	const char* const directories[] = {"", "<rdf:Seq/>", "<rdf:Seq><rdf:li/></rdf:Seq>",
		"<rdf:Seq><rdf:li><Container:Item Item:Mime='image/jpeg' Item:Length='5'/></rdf:li></rdf:Seq>",
		"<rdf:Seq><rdf:li><Container:Item Item:Mime='video/mp4' Item:Length='77'/></rdf:li></rdf:Seq>"};
	const std::string open("<rdf:Description rdf:about='' GCamera:MotionPhoto='1'><Container:Directory>"), close("</Container:Directory></rdf:Description>");
	for (int i=0; i<4; ++i) {
		const std::string packet(XMP(open + directories[i] + close + open + directories[4] + close));
		info.clear();
		CHECK(info.parseFromXMPSegmentXML(packet.data(), (unsigned)packet.size()) == PARSE_SUCCESS && info.MicroVideo.MotionPhotoLength == 77, directories[i]);
	}
}

static void TestXMPMalformed() {
	// a value that can not be used does not hide a valid one in a later description
	const std::string about("<rdf:Description rdf:about='DJI Meta Data' ");
	EXIFInfo info;
	const char* const malformed[] = {"x", "", "1/0", "1e999", "nan", "1/2/3"};
	for (size_t i=0; i<sizeof(malformed)/sizeof(malformed[0]); ++i) {
		info.clear();
		const std::string xmp(XMP(about + "drone-dji:GimbalRollDegree='" + malformed[i] + "'/>" + about + "drone-dji:GimbalRollDegree='2'/>" + about + "drone-dji:GimbalRollDegree='3'/>"));
		CHECK(info.parseFromXMPSegmentXML(xmp.data(), (unsigned)xmp.size()) == PARSE_SUCCESS && Near(info.GeoLocation.RollDegree, 2), malformed[i]);
	}
	const std::string xmp(XMP(
		about + "tiff:Orientation='65537' tiff:ImageWidth='-1' tiff:ImageLength='8x' drone-dji:DewarpData='d;1,2,3,4,5,6,7,8'/>" +
		about + "tiff:Orientation='6' tiff:ImageWidth='16' tiff:ImageLength='8' drone-dji:DewarpData='d;1,2,3,4,5,6,7,8,9'/>"));
	info.clear();
	CHECK(info.parseFromXMPSegmentXML(xmp.data(), (unsigned)xmp.size()) == PARSE_SUCCESS, "malformed");
	CHECK(info.Orientation == 6 && info.ImageWidth == 16 && info.ImageHeight == 8, "malformed");
	CHECK(Near(info.Distortion.K1, 5) && Near(info.Distortion.K3, 9), "malformed");
	// and leaves the field absent if it is the only one
	const std::string alone(XMP(about + "drone-dji:GimbalRollDegree='x'/>"));
	info.clear();
	CHECK(info.parseFromXMPSegmentXML(alone.data(), (unsigned)alone.size()) == PARSE_SUCCESS && !info.HasField(FIELD_ID_GeoLocation_RollDegree), "alone");
}

static int ParseXML(EXIFInfo& info, const std::string& xmp) {
	info.clear();
	return info.parseFromXMPSegmentXML(xmp.data(), (unsigned)xmp.size());
}
// A distinct attribute name for each number, as short as it gets
static std::string AttributeName(unsigned i) {
	std::string name;
	for (; name.empty() || i > 0; i/=52)
		name += (char)(i%52 < 26 ? 'a' + i%52 : 'A' + i%52 - 26);
	return name;
}
static std::string Attributes(unsigned count) {
	std::string attributes;
	for (unsigned i=0; i<count; ++i)
		attributes += " " + AttributeName(i) + "=''";
	return attributes;
}

// Tag 700 is read from the first IFD and the Exif one, as BYTE or UNDEFINED, the same way
// whatever holds the block
static void TestXMPFormats() {
	const std::string packet(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:GimbalRollDegree='1'/>"));
	for (uint16_t format=0; format<20; ++format)
		for (int where=0; where<3; ++where) {
			TIFFBuilder tiff(false, false);
			TIFFBuilder::Tags image(1, tiff.Ascii(0x010f, "Maker"));
			// (the count is right for the formats of 1 byte; the others are refused before it matters)
			const TIFFBuilder::Tag xmp(tiff.Raw(0x02bc, format, Text(packet)));
			if (where == 0)
				image.push_back(xmp);
			else
				image.push_back(tiff.Integer(where == 1 ? 0x8769 : 0x8825, 4, tiff.AddIFD(TIFFBuilder::Tags(1, xmp))));
			const Bytes& data(tiff.Finish(tiff.AddIFD(image)));
			const std::string name("tag 700 " + std::to_string(where) + " " + std::to_string(format));
			const bool isXMP(where < 2 && (format == 1 || format == 7));
			const uint32_t fields(isXMP ? FIELD_XMP : FIELD_NA);
			EXIFInfo info;
			CHECK(Parse(data, info, name) == PARSE_SUCCESS && info.Fields == (FIELD_EXIF | fields), name + " tiff");
			CHECK(Parse(MakeJPEG(data), info, name) == PARSE_SUCCESS && info.Fields == (FIELD_EXIF | fields), name + " jpeg");
			CHECK(Parse(MakeJXL({MakeBox("Exif", EXIFBox(data))}), info, name) == PARSE_SUCCESS && info.Fields == (FIELD_EXIF | fields), name + " jxl");
			info.clear();
			CHECK(info.parseFromTIFFBlock(data.data(), (unsigned)data.size()) == PARSE_SUCCESS && info.Fields == fields, name + " block");
			CHECK(info.HasField(FIELD_ID_GeoLocation_RollDegree) == isXMP && info.Make == "Maker", name + " block");
		}
}

static void TestXMPLimits() {
	const std::string roll("<rdf:Description rdf:about='DJI Meta Data' drone-dji:GimbalRollDegree='1'/>");
	EXIFInfo info;
	// the limits themselves: attributes of an element, nodes, and size
	CHECK(ParseXML(info, XMP(roll + "<a" + Attributes(512) + "/>")) == PARSE_SUCCESS && Near(info.GeoLocation.RollDegree, 1), "512 attributes");
	CHECK(ParseXML(info, XMP(roll + "<a" + Attributes(513) + "/>")) == PARSE_ABSENT_DATA, "513 attributes");
	std::string nodes;
	for (unsigned i=0; i<65000; ++i)
		nodes += "<a/>";
	CHECK(ParseXML(info, XMP(roll + nodes)) == PARSE_SUCCESS, "nodes");
	CHECK(ParseXML(info, XMP(roll + nodes + nodes.substr(0, 4*600))) == PARSE_ABSENT_DATA, "too many nodes");
	CHECK(ParseXML(info, XMP(roll + std::string(1024*1024 - 1000, ' '))) == PARSE_SUCCESS, "size");
	CHECK(ParseXML(info, XMP(roll + std::string(1024*1024, ' '))) == PARSE_ABSENT_DATA, "too large");
	// what looks like attributes or nodes where the syntax has none does not count, and the
	// other way around nothing hides them
	const std::string quotes(2000, '\''), tags(nodes + nodes.substr(0, 4*600)), many(Attributes(1000));
	CHECK(ParseXML(info, XMP("<!--" + quotes + tags + "-->" + quotes + "<![CDATA[" + quotes + tags + "]]>" + roll)) == PARSE_SUCCESS, "text");
	CHECK(ParseXML(info, XMP("<a b='" + tags + "' c=\"" + quotes + "\"/>" + roll)) == PARSE_SUCCESS, "quoted");
	const char* const hiding[] = {"<!-->-->", "<!---->", "<!-- ' -->", "<![CDATA[ ' ]]>", "'", "\"", "<?a ' ?>", "<!a '>", "<a b='>' c=\"'\"/>", "<a b='\"'/>"};
	for (size_t i=0; i<sizeof(hiding)/sizeof(hiding[0]); ++i)
		CHECK(ParseXML(info, XMP(hiding[i] + roll + "<a" + many + "/>")) == PARSE_ABSENT_DATA, hiding[i]);

	// the slowest and the largest trees within the limits, which must take well under a second;
	// the bound is loose, for sanitizers and emulated CPUs, but half a minute without the limits
	const size_t size(1024*1024 - 1000);
	std::vector<std::pair<std::string, std::string> > packets;
	const char* const elements[] = {"a", "rdf:Description"};
	for (size_t i=0; i<2; ++i) {
		const std::string element("<" + std::string(elements[i]) + Attributes(512) + "/>");
		std::string packet;
		while (packet.size() + element.size() < size)
			packet += element;
		packets.push_back(std::make_pair("attributes of " + std::string(elements[i]), packet));
	}
	const char* const small[] = {"<!>x", "<a/>x", "<rdf:Description/>"};
	for (size_t i=0; i<3; ++i) {
		std::string packet;
		for (unsigned j=0; j<(i==2 ? 58000u : 65000u); ++j)
			packet += small[i];
		packets.push_back(std::make_pair(small[i], packet));
	}
	std::string nested;
	for (unsigned i=0; i<60; ++i) {
		for (unsigned j=0; j<480; ++j)
			nested += "<a>";
		for (unsigned j=0; j<480; ++j)
			nested += "</a>";
	}
	packets.push_back(std::make_pair("nested", nested));
	packets.push_back(std::make_pair("slashes", "<rdf:Description tiff:XResolution='" + std::string(size - 100, '/') + "'/>"));
	packets.push_back(std::make_pair("digits", "<rdf:Description tiff:XResolution='" + std::string(size - 100, '1') + "'/>"));
	std::string numbers;
	while (numbers.size() < size - 100)
		numbers += "1,";
	packets.push_back(std::make_pair("numbers", "<rdf:Description drone-dji:DewarpData=';" + numbers + "'/>"));
	for (size_t i=0; i<packets.size(); ++i) {
		const std::clock_t start(std::clock());
		CHECK(ParseXML(info, XMP(roll + packets[i].second)) == PARSE_SUCCESS && Near(info.GeoLocation.RollDegree, 1), packets[i].first);
		const double seconds((double)(std::clock() - start) / CLOCKS_PER_SEC);
		CHECK(seconds < 20, packets[i].first + " in " + std::to_string(seconds) + " s");
		if (g_verbose)
			std::printf("%-30s %.3f s\n", packets[i].first.c_str(), seconds);
	}

	// the size of the XMP a TIFF, an EXIF block and all the boxes of a JPEG XL can hold
	const std::string valid(XMP(roll)), blank(XMP(std::string(700*1024, ' ')));
	for (int extra=0; extra<2; ++extra) {
		TIFFBuilder tiff(true, false);
		TIFFBuilder::Tags image(1, tiff.Raw(0x02bc, 1, Text(valid + std::string(1024*1024 - valid.size() + extra, ' '))));
		CHECK(Parse(tiff.Finish(tiff.AddIFD(image)), info, "tag 700") == PARSE_SUCCESS && info.Fields == (uint32_t)(extra ? FIELD_EXIF : FIELD_ALL), "tag 700");
		TIFFBuilder block(true, false);
		image.assign(1, block.Raw(0x02bc, 7, Text(valid + std::string(65535 - valid.size() + extra, ' '))));
		const Bytes& data(block.Finish(block.AddIFD(image)));
		info.clear();
		CHECK(info.parseFromTIFFBlock(data.data(), (unsigned)data.size()) == PARSE_SUCCESS && info.Fields == (uint32_t)(extra ? FIELD_NA : FIELD_XMP), "block");
	}
	const Bytes notXMP(Text("<svg>" + blank + "</svg>"));
	CHECK(Parse(MakeJXL({MakeBox("xml ", notXMP), MakeBox("xml ", Text(valid))}), info, "boxes") == PARSE_SUCCESS, "boxes");
	CHECK(Parse(MakeJXL({MakeBox("xml ", notXMP), MakeBox("xml ", notXMP), MakeBox("xml ", Text(valid))}), info, "boxes") == PARSE_SUCCESS, "boxes");
	CHECK(Parse(MakeJXL({MakeBox("xml ", notXMP), MakeBox("xml ", Text(valid + blank))}), info, "boxes") == PARSE_CORRUPT_DATA, "boxes");
}

static Bytes MakeEXIFWithGPS(const std::string& make, const std::vector<TIFFBuilder::Tag>& extraGPS, const std::string& xmp = "") {
	TIFFBuilder tiff(true, false);
	TIFFBuilder::Tags gps;
	gps.push_back(tiff.Ascii(1, "N"));
	gps.push_back(tiff.Rationals(2, {10, 1, 20, 1, 30, 1}));
	gps.push_back(tiff.Ascii(3, "E"));
	gps.push_back(tiff.Rationals(4, {20, 1, 30, 1, 40, 1}));
	gps.push_back(tiff.Rationals(6, {100, 1}));
	for (size_t i=0; i<extraGPS.size(); ++i)
		gps.push_back(extraGPS[i]);
	const uint64_t gpsIFD(tiff.AddIFD(gps));
	TIFFBuilder::Tags image;
	if (!make.empty())
		image.push_back(tiff.Ascii(0x010f, make));
	if (!xmp.empty())
		image.push_back(tiff.Raw(0x02bc, 1, Text(xmp)));
	image.push_back(tiff.Integer(0x8825, 4, gpsIFD));
	return tiff.Finish(tiff.AddIFD(image));
}

static void TestGPSAccuracy() {
	// 1. Version macro check
	CHECK(TINYEXIF_MAJOR_VERSION == 1 && TINYEXIF_MINOR_VERSION == 4 && TINYEXIF_PATCH_VERSION == 0, "version macros");
	CHECK(TINYEXIF_VERSION == 10400 && std::string(TINYEXIF_VERSION_STRING) == "1.4.0", "version numeric/string");

	EXIFInfo info;
	// 2. DJI drone-dji: RTK fixed (RtkFlag == 50) accepted; hypot(0.03, 0.04) == 0.05
	const std::string djiFixed(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' xmlns:drone-dji='http://www.dji.com/drone-dji/1.0/' "
		"drone-dji:RtkFlag='50' drone-dji:RtkStdLat='0.03' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='0.07'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, djiFixed), info, "dji rtk 50") == PARSE_SUCCESS, "dji rtk 50");
	CHECK(info.GeoLocation.hasAccuracy() && info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "dji rtk 50 flags");
	CHECK(Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.07), "dji rtk 50 values");

	// RtkFlag with surrounding whitespace
	const std::string djiFixedSpace(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag=' 50 ' "
		"drone-dji:RtkStdLat='0.03' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='0.08'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, djiFixedSpace), info, "dji rtk 50 ws") == PARSE_SUCCESS, "dji rtk 50 ws");
	CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.08), "dji rtk 50 ws values");

	// 3. DJI drone-dji: non-fixed / malformed RtkFlag rejected even with tiny RtkStd*
	const char* const badFlags[] = {"0", "16", "34", "49", "51", "-50", "+50", "50.0", "50x", "", "fixed"};
	for (size_t i=0; i<sizeof(badFlags)/sizeof(badFlags[0]); ++i) {
		const std::string xmp(XMP(
			std::string("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='") + badFlags[i] +
			"' drone-dji:RtkStdLat='0.002' drone-dji:RtkStdLon='0.002' drone-dji:RtkStdHgt='0.004'/>"));
		CHECK(Parse(MakeEXIFWithGPS("DJI", {}, xmp), info, std::string("dji bad flag ") + badFlags[i]) == PARSE_SUCCESS, badFlags[i]);
		CHECK(!info.GeoLocation.hasAccuracy() && !info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), std::string("dji reject flag ") + badFlags[i]);
		CHECK(info.GeoLocation.AccuracyXY == 0.0 && info.GeoLocation.AccuracyZ == 0.0, std::string("dji zero acc ") + badFlags[i]);
	}
	// Leading '+' rejected for uint32_t / uint16_t fields (e.g. "+50" RtkFlag, "+6" Orientation)
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='+50' tiff:Orientation='+6' drone-dji:DewarpFlag='+1'/>")), info, "reject leading plus") == PARSE_SUCCESS, "reject leading plus");
	CHECK(!info.GeoLocation.hasRtkFlag() && !info.HasField(FIELD_ID_Orientation) && !info.Distortion.hasDewarpFlag(), "reject leading plus absent");
	// DewarpData trailing, leading, and doubled commas rejected
	const char* const badDewarp[] = {
		"2025-01-01;3000,3000,0,0,-0.1,0.02,0.001,-0.002,0.003,",
		"2025-01-01;,3000,3000,0,0,-0.1,0.02,0.001,-0.002,0.003",
		"2025-01-01;3000,,0,0,-0.1,0.02,0.001,-0.002,0.003",
	};
	for (size_t i=0; i<sizeof(badDewarp)/sizeof(badDewarp[0]); ++i) {
		CHECK(Parse(MakeEXIFWithGPS("DJI", {}, XMP(std::string("<rdf:Description rdf:about='DJI Meta Data' drone-dji:DewarpData='") + badDewarp[i] + "'/>")), info, "bad dewarp " + std::to_string(i)) == PARSE_SUCCESS, "bad dewarp");
		CHECK(!info.Distortion.hasDistortion() && !info.HasField(FIELD_ID_Distortion_K1), "bad dewarp rejected " + std::to_string(i));
	}
	// Missing RtkFlag rejected
	const std::string djiNoFlag(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkStdLat='0.01' drone-dji:RtkStdLon='0.01' drone-dji:RtkStdHgt='0.02'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, djiNoFlag), info, "dji no flag") == PARSE_SUCCESS, "dji no flag");
	CHECK(!info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "dji no flag absent");

	// 4. Autel drone: namespace (both "Autel Robotics" and "Autel", with and without rdf:about="DJI Meta Data")
	const char* const autelMakes[] = {"Autel Robotics", "Autel"};
	const char* const autelAbouts[] = {"DJI Meta Data", ""};
	for (size_t m=0; m<2; ++m)
		for (size_t a=0; a<2; ++a) {
			const std::string xmp(XMP(
				std::string("<rdf:Description rdf:about='") + autelAbouts[a] +
				"' xmlns:drone='http://www.dji.com/drone-dji/1.0/' "
				"drone:AbsoluteAltitude='+250.5' drone:RelativeAltitude='+45.25' "
				"drone:GimbalRollDegree='1.25' drone:GimbalPitchDegree='-75.5' drone:GimbalYawDegree='-120.0' "
				"drone:FlightXSpeed='-1.5' drone:FlightYSpeed='2.5' drone:FlightZSpeed='0.5' "
				"drone:CalibratedFocalLength='4000.0' "
				"drone:DewarpFlag='0' drone:DewarpData='2025-01-01;3000,3000,0,0,-0.1,0.02,0.001,-0.002,0.003' "
				"drone:RtkFlag='50' drone:RtkStdLat='0.03' drone:RtkStdLon='0.04' drone:RtkStdHgt='0.06'/>"));
			const std::string label(std::string("autel ") + autelMakes[m] + " about=" + autelAbouts[a]);
			CHECK(Parse(MakeEXIFWithGPS(autelMakes[m], {}, xmp), info, label) == PARSE_SUCCESS, label);
			CHECK(Near(info.GeoLocation.Altitude, 250.5) && Near(info.GeoLocation.RelativeAltitude, 45.25), label + " alt");
			CHECK(Near(info.GeoLocation.RollDegree, 1.25) && Near(info.GeoLocation.PitchDegree, -75.5) && Near(info.GeoLocation.YawDegree, -120.0), label + " gimbal");
			CHECK(Near(info.GeoLocation.SpeedX, -1.5) && Near(info.GeoLocation.SpeedY, 2.5) && Near(info.GeoLocation.SpeedZ, 0.5), label + " speed");
			CHECK(info.Distortion.hasDewarpFlag() && info.Distortion.DewarpFlag == 0, label + " dewarpflag");
			CHECK(info.Distortion.hasDistortion() && Near(info.Distortion.K1, -0.1) && Near(info.Distortion.K3, 0.003), label + " dewarpdata");
			CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.06), label + " rtk");
			CHECK(!info.HasField(FIELD_ID_Calibration_FocalLength), label + " no autel calib focal");
		}
	// Autel non-fixed RtkFlag rejected and GpsStatus=Invalid skips AbsoluteAltitude
	const std::string autelBad(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' drone:GpsStatus='Invalid' drone:AbsoluteAltitude='+250.5' "
		"drone:RtkFlag='34' drone:RtkStdLat='0.002' drone:RtkStdLon='0.002' drone:RtkStdHgt='0.004'/>"));
	CHECK(Parse(MakeEXIFWithGPS("Autel Robotics", {}, autelBad), info, "autel bad") == PARSE_SUCCESS, "autel bad");
	CHECK(!info.GeoLocation.hasAccuracy() && !info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "autel rtk 34 rejected");
	CHECK(info.GeoLocation.Altitude == 100.0, "autel invalid status keeps exif alt");

	// 5. Generic Camera:GPSXYAccuracy / GPSZAccuracy fallback for any make
	const std::string camAcc(XMP(
		"<rdf:Description rdf:about='' xmlns:Camera='http://pix4d.com/camera/1.0' "
		"Camera:GPSXYAccuracy='0.12' Camera:GPSZAccuracy='0.24'/>"));
	const char* const genericMakes[] = {"TestCam", "senseFly", "Sentera", "PARROT"};
	for (size_t i=0; i<sizeof(genericMakes)/sizeof(genericMakes[0]); ++i) {
		CHECK(Parse(MakeEXIFWithGPS(genericMakes[i], {}, camAcc), info, std::string("camAcc ") + genericMakes[i]) == PARSE_SUCCESS, genericMakes[i]);
		CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 0.12) && Near(info.GeoLocation.AccuracyZ, 0.24), std::string("camAcc vals ") + genericMakes[i]);
	}
	// DJI with RtkFlag=50 prefers RTK over Camera:GPS*Accuracy
	const std::string djiBoth(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='50' "
		"drone-dji:RtkStdLat='0.03' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='0.07' "
		"Camera:GPSXYAccuracy='0.5' Camera:GPSZAccuracy='0.9'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, djiBoth), info, "dji prefers rtk") == PARSE_SUCCESS, "dji prefers rtk");
	CHECK(Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.07), "dji prefers rtk vals");
	// DJI with RtkFlag=34 falls back to Camera:GPS*Accuracy
	const std::string djiFloatFallback(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='34' "
		"drone-dji:RtkStdLat='0.002' drone-dji:RtkStdLon='0.002' drone-dji:RtkStdHgt='0.004' "
		"Camera:GPSXYAccuracy='0.5' Camera:GPSZAccuracy='0.9'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, djiFloatFallback), info, "dji float fallback") == PARSE_SUCCESS, "dji float fallback");
	CHECK(Near(info.GeoLocation.AccuracyXY, 0.5) && Near(info.GeoLocation.AccuracyZ, 0.9), "dji float fallback vals");

	// 6. Standard EXIF GPSHPositioningError (tag 0x001F)
	TIFFBuilder tb(true, false);
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {tb.Rationals(0x001F, {25, 10})}), info, "gps herr") == PARSE_SUCCESS, "gps herr");
	CHECK(info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "gps herr xy only");
	CHECK(!info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 2.5) && info.GeoLocation.AccuracyZ == 0.0, "gps herr val");
	// RTK fixed in XMP overrides GPSHPositioningError
	CHECK(Parse(MakeEXIFWithGPS("DJI", {tb.Rationals(0x001F, {25, 10})}, djiFixed), info, "gps herr overridden by rtk") == PARSE_SUCCESS, "gps herr overridden");
	CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.07), "gps herr overridden vals");
	// GPSHPositioningError preserved when RtkFlag != 50; Camera:GPSZAccuracy fills Z without overwriting XY
	CHECK(Parse(MakeEXIFWithGPS("DJI", {tb.Rationals(0x001F, {25, 10})}, XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='16' drone-dji:RtkStdLat='0.002' drone-dji:RtkStdLon='0.002' drone-dji:RtkStdHgt='0.004' Camera:GPSXYAccuracy='9.0' Camera:GPSZAccuracy='3.5'/>")), info, "gps herr kept") == PARSE_SUCCESS, "gps herr kept");
	CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 2.5) && Near(info.GeoLocation.AccuracyZ, 3.5), "gps herr kept vals");
	// Invalid GPSHPositioningError rejected: 0/1, 1/0, negative SRATIONAL (-5/10), wrong type SHORT
	const TIFFBuilder::Tag badHerr[] = {
		tb.Rationals(0x001F, {0, 1}),
		tb.Rationals(0x001F, {1, 0}),
		{0x001F, 10, 1, Bytes({0xfb, 0xff, 0xff, 0xff, 0x0a, 0x00, 0x00, 0x00})},
		tb.Integer(0x001F, 3, 5),
	};
	for (size_t i=0; i<sizeof(badHerr)/sizeof(badHerr[0]); ++i) {
		CHECK(Parse(MakeEXIFWithGPS("TestCam", {badHerr[i]}), info, "bad herr " + std::to_string(i)) == PARSE_SUCCESS, "bad herr");
		CHECK(!info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && info.GeoLocation.AccuracyXY == 0.0, "bad herr rejected " + std::to_string(i));
	}

	// 7. Invalid / non-finite / negative / zero XMP accuracy values rejected cleanly
	const char* const badVals[] = {"0", "-0.0", "-0.01", "nan", "inf", "-inf", "1/0", "abc", "1e999"};
	for (size_t i=0; i<sizeof(badVals)/sizeof(badVals[0]); ++i) {
		const std::string v(badVals[i]);
		const std::string xmpRtk(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='50' drone-dji:RtkStdLat='" + v + "' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='" + v + "'/>"));
		CHECK(Parse(MakeEXIFWithGPS("DJI", {}, xmpRtk), info, "bad rtk val " + v) == PARSE_SUCCESS, "bad rtk val " + v);
		CHECK(!info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "bad rtk rejected " + v);
		const std::string xmpCam(XMP("<rdf:Description rdf:about='' Camera:GPSXYAccuracy='" + v + "' Camera:GPSZAccuracy='" + v + "'/>"));
		CHECK(Parse(MakeEXIFWithGPS("TestCam", {}, xmpCam), info, "bad cam val " + v) == PARSE_SUCCESS, "bad cam val " + v);
		CHECK(!info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && !info.HasField(FIELD_ID_GeoLocation_AccuracyZ), "bad cam rejected " + v);
	}
	// Overflow in hypot(1.5e308, 1.5e308) rejected; large finite hypot(1e200, 1e200) accepted
	const std::string rtkOverflow(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='50' drone-dji:RtkStdLat='1.5e308' drone-dji:RtkStdLon='1.5e308' drone-dji:RtkStdHgt='0.05'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, rtkOverflow), info, "rtk overflow") == PARSE_SUCCESS, "rtk overflow");
	CHECK(!info.HasField(FIELD_ID_GeoLocation_AccuracyXY) && info.HasField(FIELD_ID_GeoLocation_AccuracyZ) && Near(info.GeoLocation.AccuracyZ, 0.05), "rtk overflow partial");
	const std::string rtkHugeFinite(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='50' drone-dji:RtkStdLat='1e200' drone-dji:RtkStdLon='1e200' drone-dji:RtkStdHgt='1e200'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, rtkHugeFinite), info, "rtk huge finite") == PARSE_SUCCESS, "rtk huge finite");
	CHECK(info.GeoLocation.hasAccuracy() && std::isfinite(info.GeoLocation.AccuracyXY), "rtk huge finite accepted");

	// 8. Autel JPEG with XMP segment BEFORE EXIF segment (Make is still empty during XMP parse)
	const std::string autelXMP(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' xmlns:drone='http://www.dji.com/drone-dji/1.0/' "
		"drone:AbsoluteAltitude='+250.5' drone:RelativeAltitude='+45.25' "
		"drone:GimbalRollDegree='1.25' drone:GimbalPitchDegree='-75.5' drone:GimbalYawDegree='-120.0' "
		"drone:FlightXSpeed='-1.5' drone:FlightYSpeed='2.5' drone:FlightZSpeed='0.5' "
		"drone:ShutterType='Electronic' "
		"drone:RtkFlag='50' drone:RtkStdLat='0.03' drone:RtkStdLon='0.04' drone:RtkStdHgt='0.06'/>"));
	const Bytes xmpSeg(MakeSegment(0xe1, Text(std::string("http://ns.adobe.com/xap/1.0/\0", 29) + autelXMP)));
	const Bytes autelExifSeg(EXIFSegment(MakeEXIFWithGPS("Autel Robotics", {tb.Rationals(0x001F, {25, 10})})));
	CHECK(Parse(MakeJPEG(std::vector<Bytes>({xmpSeg, autelExifSeg})), info, "autel xmp before exif") == PARSE_SUCCESS, "autel xmp before exif");
	CHECK(Near(info.GeoLocation.YawDegree, -120.0) && Near(info.GeoLocation.RelativeAltitude, 45.25), "autel xmp before exif pose");
	CHECK(Near(info.GeoLocation.SpeedX, -1.5) && info.ShutterType == "Electronic", "autel xmp before exif extra");
	CHECK(info.GeoLocation.hasRtkFlag() && info.GeoLocation.RtkFlag == 50, "autel xmp before exif rtkflag");
	CHECK(info.GeoLocation.hasAccuracy() && Near(info.GeoLocation.AccuracyXY, 0.05) && Near(info.GeoLocation.AccuracyZ, 0.06), "autel xmp before exif rtk wins");

	// 8b. Autel JPEG XMP-before-EXIF carrying ONLY drone:ShutterType
	const std::string autelShutterOnlyXMP(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' xmlns:drone='http://www.dji.com/drone-dji/1.0/' "
		"drone:ShutterType='Mechanical'/>"));
	const Bytes autelShutterOnlySeg(MakeSegment(0xe1, Text(std::string("http://ns.adobe.com/xap/1.0/\0", 29) + autelShutterOnlyXMP)));
	CHECK(Parse(MakeJPEG(std::vector<Bytes>({autelShutterOnlySeg, autelExifSeg})), info, "autel shutter-only xmp before exif") == PARSE_SUCCESS, "autel shutter-only xmp before exif");
	CHECK(info.HasField(FIELD_ID_ShutterType) && info.ShutterType == "Mechanical", "autel shutter-only val");

	// 9. JPEG XMP-before-EXIF precedence: first-parsed wins between Camera:GPSXYAccuracy and GPSHPositioningError
	const Bytes camAccSeg(MakeSegment(0xe1, Text(std::string("http://ns.adobe.com/xap/1.0/\0", 29) + camAcc)));
	const Bytes herrExifSeg(EXIFSegment(MakeEXIFWithGPS("TestCam", {tb.Rationals(0x001F, {25, 10})})));
	CHECK(Parse(MakeJPEG(std::vector<Bytes>({camAccSeg, herrExifSeg})), info, "camAcc before herr") == PARSE_SUCCESS, "camAcc before herr");
	CHECK(Near(info.GeoLocation.AccuracyXY, 0.12) && Near(info.GeoLocation.AccuracyZ, 0.24), "camAcc before herr vals");
	CHECK(Parse(MakeJPEG(std::vector<Bytes>({herrExifSeg, camAccSeg})), info, "herr before camAcc") == PARSE_SUCCESS, "herr before camAcc");
	CHECK(Near(info.GeoLocation.AccuracyXY, 2.5) && Near(info.GeoLocation.AccuracyZ, 0.24), "herr before camAcc vals");
}

static void TestPhotogrammetryTags() {
	EXIFInfo info;
	TIFFBuilder tb(true, false);

	// FieldName alignment sanity for 1.4.0 fields
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSImgDirection)) == "GeoLocation.GPSImgDirection", "field name imgdir");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSImgDirectionRef)) == "GeoLocation.GPSImgDirectionRef", "field name imgdir ref");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSSpeed)) == "GeoLocation.GPSSpeed", "field name speed");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSSpeedRef)) == "GeoLocation.GPSSpeedRef", "field name speed ref");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSTrack)) == "GeoLocation.GPSTrack", "field name track");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_GPSTrackRef)) == "GeoLocation.GPSTrackRef", "field name track ref");
	CHECK(std::string(FieldName(FIELD_ID_GeoLocation_RtkFlag)) == "GeoLocation.RtkFlag", "field name rtkflag");
	CHECK(std::string(FieldName(FIELD_ID_ShutterType)) == "ShutterType", "field name shuttertype");

	// GPSImgDirection + Ref, GPSTrack + Ref, GPSSpeed + Ref (K, M, N, default, unknown, ref-after-speed)
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		tb.Ascii(0x000C, "K"),
		tb.Rationals(0x000D, {36, 1}),
		tb.Ascii(0x000E, "T"),
		tb.Rationals(0x000F, {12345, 100}),
		tb.Ascii(0x0010, "M"),
		tb.Rationals(0x0011, {2705, 10}),
	}), info, "gps extra K") == PARSE_SUCCESS, "gps extra K");
	CHECK(info.GeoLocation.hasGPSSpeed() && info.GeoLocation.GPSSpeedRef == 'K' && Near(info.GeoLocation.GPSSpeed, 10.0), "gps speed K->m/s");
	CHECK(info.GeoLocation.hasTrack() && info.GeoLocation.GPSTrackRef == 'T' && Near(info.GeoLocation.GPSTrack, 123.45), "gps track");
	CHECK(info.GeoLocation.hasImgDirection() && info.GeoLocation.GPSImgDirectionRef == 'M' && Near(info.GeoLocation.GPSImgDirection, 270.5), "gps imgdir");

	// Miles per hour (M) and Knots (N), including GPSSpeed BEFORE GPSSpeedRef
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		tb.Rationals(0x000D, {10, 1}),
		tb.Ascii(0x000C, "M"),
	}), info, "gps speed M after") == PARSE_SUCCESS, "gps speed M after");
	CHECK(info.GeoLocation.hasGPSSpeed() && Near(info.GeoLocation.GPSSpeed, 4.4704), "gps speed M->m/s");

	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		tb.Rationals(0x000D, {3600, 1852}),
		tb.Ascii(0x000C, "N"),
	}), info, "gps speed N") == PARSE_SUCCESS, "gps speed N");
	CHECK(info.GeoLocation.hasGPSSpeed() && Near(info.GeoLocation.GPSSpeed, 1.0), "gps speed N->m/s");

	// Missing GPSSpeedRef defaults to 'K'; zero speed is valid
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {tb.Rationals(0x000D, {0, 1})}), info, "gps speed 0") == PARSE_SUCCESS, "gps speed 0");
	CHECK(info.GeoLocation.hasGPSSpeed() && info.GeoLocation.GPSSpeed == 0.0, "gps speed 0 present");
	CHECK(!info.HasField(FIELD_ID_GeoLocation_GPSSpeedRef), "gps speed ref absent");

	// Unknown GPSSpeedRef leaves GPSSpeed absent; out-of-range angles & negative speed rejected
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		tb.Ascii(0x000C, "X"),
		tb.Rationals(0x000D, {10, 1}),
		tb.Rationals(0x000F, {361, 1}),
		tb.Rationals(0x0011, {400, 1}),
	}), info, "gps extra invalid") == PARSE_SUCCESS, "gps extra invalid");
	CHECK(!info.GeoLocation.hasGPSSpeed() && !info.GeoLocation.hasTrack() && !info.GeoLocation.hasImgDirection(), "gps extra invalid rejected");

	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		{0x000D, 10, 1, Bytes({0xfb, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00})},
		{0x0011, 10, 1, Bytes({0xfb, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00})},
	}), info, "gps extra negative") == PARSE_SUCCESS, "gps extra negative");
	CHECK(!info.GeoLocation.hasGPSSpeed() && !info.GeoLocation.hasImgDirection(), "gps extra negative rejected");

	// Zero-denominator rationals (10/0, 0/0) rejected for GPSSpeed, GPSTrack, GPSImgDirection
	const uint32_t zeroDenPairs[][2] = {{10, 0}, {0, 0}};
	for (size_t i=0; i<2; ++i) {
		CHECK(Parse(MakeEXIFWithGPS("TestCam", {
			tb.Ascii(0x000C, "K"),
			tb.Rationals(0x000D, {zeroDenPairs[i][0], zeroDenPairs[i][1]}),
			tb.Rationals(0x000F, {zeroDenPairs[i][0], zeroDenPairs[i][1]}),
			tb.Rationals(0x0011, {zeroDenPairs[i][0], zeroDenPairs[i][1]}),
		}), info, "gps zero denom " + std::to_string(i)) == PARSE_SUCCESS, "gps zero denom");
		CHECK(!info.GeoLocation.hasGPSSpeed() && !info.HasField(FIELD_ID_GeoLocation_GPSSpeed), "gps speed zero denom rejected");
		CHECK(!info.GeoLocation.hasTrack() && !info.HasField(FIELD_ID_GeoLocation_GPSTrack), "gps track zero denom rejected");
		CHECK(!info.GeoLocation.hasImgDirection() && !info.HasField(FIELD_ID_GeoLocation_GPSImgDirection), "gps imgdir zero denom rejected");
	}

	// Lowercase GPSSpeedRef ('k', 'm', 'n') accepted
	const struct { const char* ref; double raw; double expected; } lowerRefs[] = {
		{"k", 36.0, 10.0},
		{"m", 10.0, 4.4704},
		{"n", 3600.0 / 1852.0, 1.0},
	};
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {tb.Ascii(0x000C, lowerRefs[0].ref), tb.Rationals(0x000D, {36, 1})}), info, "gps speed ref k") == PARSE_SUCCESS, "gps speed ref k");
	CHECK(info.GeoLocation.hasGPSSpeed() && Near(info.GeoLocation.GPSSpeed, lowerRefs[0].expected), "gps speed ref k val");
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {tb.Ascii(0x000C, lowerRefs[1].ref), tb.Rationals(0x000D, {10, 1})}), info, "gps speed ref m") == PARSE_SUCCESS, "gps speed ref m");
	CHECK(info.GeoLocation.hasGPSSpeed() && Near(info.GeoLocation.GPSSpeed, lowerRefs[1].expected), "gps speed ref m val");
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {tb.Ascii(0x000C, lowerRefs[2].ref), tb.Rationals(0x000D, {3600, 1852})}), info, "gps speed ref n") == PARSE_SUCCESS, "gps speed ref n");
	CHECK(info.GeoLocation.hasGPSSpeed() && Near(info.GeoLocation.GPSSpeed, lowerRefs[2].expected), "gps speed ref n val");

	// Malformed first tag 0x000C (SHORT) followed by duplicate valid 'M': first-occurrence-wins
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {
		tb.Integer(0x000C, 3, 1),
		tb.Ascii(0x000C, "M"),
		tb.Rationals(0x000D, {10, 1}),
	}), info, "gps speed dup malformed ref") == PARSE_SUCCESS, "gps speed dup malformed ref");
	CHECK(!info.HasField(FIELD_ID_GeoLocation_GPSSpeedRef) && !info.GeoLocation.hasGPSSpeed(), "gps speed dup malformed ref rejected");

	// RtkFlag overflow saturation -> UINT32_MAX (hasRtkFlag()==false, accuracy stays absent)
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='999999999999999999999' drone-dji:RtkStdLat='0.03' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='0.05'/>")), info, "rtkflag overflow") == PARSE_SUCCESS, "rtkflag overflow");
	CHECK(info.HasField(FIELD_ID_GeoLocation_RtkFlag) && !info.GeoLocation.hasRtkFlag() && info.GeoLocation.RtkFlag == UINT32_MAX, "rtkflag overflow sentinel");
	CHECK(!info.GeoLocation.hasAccuracy() && !info.HasField(FIELD_ID_GeoLocation_AccuracyXY), "rtkflag overflow no acc");

	// RtkFlag exposed for non-fixed values too (0, 16, 34, 50) while accuracy stays gated to 50
	const uint32_t flags[] = {0, 16, 34, 50};
	for (size_t i=0; i<sizeof(flags)/sizeof(flags[0]); ++i) {
		const std::string xmp(XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:RtkFlag='" + std::to_string(flags[i]) +
			"' drone-dji:RtkStdLat='0.03' drone-dji:RtkStdLon='0.04' drone-dji:RtkStdHgt='0.05'/>"));
		CHECK(Parse(MakeEXIFWithGPS("DJI", {}, xmp), info, "rtkflag " + std::to_string(flags[i])) == PARSE_SUCCESS, "rtkflag");
		CHECK(info.GeoLocation.hasRtkFlag() && info.GeoLocation.RtkFlag == flags[i], "rtkflag value");
		CHECK(info.GeoLocation.hasAccuracy() == (flags[i] == 50), "rtkflag gates accuracy");
	}

	// ShutterType (DJI)
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:ShutterType='Mechanical'/>")), info, "shuttertype dji") == PARSE_SUCCESS, "shuttertype dji");
	CHECK(info.HasField(FIELD_ID_ShutterType) && info.ShutterType == "Mechanical", "shuttertype dji val");
	// Empty ShutterType ignored
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, XMP("<rdf:Description rdf:about='DJI Meta Data' drone-dji:ShutterType=''/>")), info, "shuttertype empty") == PARSE_SUCCESS, "shuttertype empty");
	CHECK(!info.HasField(FIELD_ID_ShutterType) && info.ShutterType.empty(), "shuttertype empty absent");

	// Pix4D Camera:PerspectiveDistortion ("r1,r2,r3,t1,t2" -> K1,K2,K3,P1,P2)
	const std::string p4d(XMP(
		"<rdf:Description rdf:about='' xmlns:Camera='http://pix4d.com/camera/1.0' Camera:PerspectiveDistortion='bad,list'/>"
		"<rdf:Description rdf:about='' Camera:PerspectiveDistortion='0.1,-0.2,0.3,0.01,-0.02'/>"));
	CHECK(Parse(MakeEXIFWithGPS("TestCam", {}, p4d), info, "pix4d distortion") == PARSE_SUCCESS, "pix4d distortion");
	CHECK(info.Distortion.hasDistortion() && Near(info.Distortion.K1, 0.1) && Near(info.Distortion.K2, -0.2) &&
		Near(info.Distortion.K3, 0.3) && Near(info.Distortion.P1, 0.01) && Near(info.Distortion.P2, -0.02), "pix4d distortion order");
	// Leading, doubled, and trailing commas / wrong count / non-finite rejected
	const char* const badP4d[] = {",0.1,-0.2,0.3,0.01,-0.02", "0.1,,-0.2,0.3,0.01", "0.1,-0.2,0.3,0.01,-0.02,", "0.1,-0.2,0.3,0.01", "0.1,-0.2,0.3,0.01,-0.02,0.0", "0.1,nan,0.3,0.01,-0.02"};
	for (size_t i=0; i<sizeof(badP4d)/sizeof(badP4d[0]); ++i) {
		const std::string bad(XMP(std::string("<rdf:Description rdf:about='' Camera:PerspectiveDistortion='") + badP4d[i] + "'/>"));
		CHECK(Parse(MakeEXIFWithGPS("TestCam", {}, bad), info, std::string("bad pix4d ") + badP4d[i]) == PARSE_SUCCESS, "bad pix4d");
		CHECK(!info.Distortion.hasDistortion(), std::string("bad pix4d rejected ") + badP4d[i]);
	}
	// DJI DewarpData takes precedence over Camera:PerspectiveDistortion
	const std::string bothDist(XMP(
		"<rdf:Description rdf:about='DJI Meta Data' drone-dji:DewarpData='2025-01-01;3000,3000,0,0,-0.1,0.02,0.001,-0.002,0.003' "
		"Camera:PerspectiveDistortion='0.9,0.9,0.9,0.9,0.9'/>"));
	CHECK(Parse(MakeEXIFWithGPS("DJI", {}, bothDist), info, "dewarp over pix4d") == PARSE_SUCCESS, "dewarp over pix4d");
	CHECK(Near(info.Distortion.K1, -0.1) && Near(info.Distortion.K3, 0.003) && Near(info.Distortion.P1, 0.001), "dewarp over pix4d vals");
}
#endif // TINYEXIF_NO_XMP_SUPPORT

// Every truncation of every file; every byte, 4 and 8 bytes of it overwritten with the extreme
// values an offset, a count or a size can have; and every byte with every small number, which
// takes each IFD entry through all the formats, valid or not. Which of them parse depends on
// the position; that they return, agree and read a bounded amount does not.
static void TestCorruptions(const std::vector<File>& files) {
	const uint8_t fills[] = {0x00, 0x01, 0x7f, 0x80, 0xff, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19};
	const size_t numExtremes(5), sizes[] = {1, 4, 8};
	for (size_t i=0; i<files.size(); ++i) {
		const File& file(files[i]);
		EXIFInfo info;
		for (size_t length=0; length<file.data.size(); ++length) {
			// a copy of the exact size, for the sanitizers to see any read past it
			const Bytes cut(file.data.begin(), file.data.begin() + (std::ptrdiff_t)length);
			Parse(cut, info, file.name + " cut");
		}
		for (size_t position=0; position<file.data.size(); ++position)
			for (size_t s=0; s<3; ++s)
				for (size_t f=0; f<(s==0 ? sizeof(fills) : numExtremes); ++f) {
					Bytes corrupt(file.data);
					for (size_t j=position; j<std::min(position+sizes[s], corrupt.size()); ++j)
						corrupt[j] = fills[f];
					TestSource source(corrupt);
					info.parseFrom(source, Unstore, NULL);
					CHECK(!source.outOfRange && source.bytes <= 4*corrupt.size(), file.name + " corrupt");
				}
	}
}

// Positions that look like an IFD entry, in either byte order: a known format, then a count
// that is not huge. Some are not, which does no harm.
static std::vector<size_t> FindEntries(const Bytes& data) {
	std::vector<size_t> entries;
	for (size_t i=0; i+12<=data.size() && i<1024*1024; ++i) {
		const uint8_t* const entry(&data[i]);
		if ((entry[2] == 0 && entry[3] >= 1 && entry[3] <= 18 && entry[4] == 0 && entry[5] == 0) ||
			(entry[3] == 0 && entry[2] >= 1 && entry[2] <= 18 && entry[6] == 0 && entry[7] == 0))
			entries.push_back(i);
	}
	return entries;
}

// A generator of its own (SplitMix64), and at most one call in an expression, as the order of
// evaluation inside one is not specified: a mutant only depends on its index and its file
class Random {
public:
	explicit Random(uint64_t seed) : state(seed) {}
	uint32_t operator () () {
		uint64_t z(state += 0x9e3779b97f4a7c15ull);
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
		return (uint32_t)((z ^ (z >> 31)) >> 32);
	}
private:
	uint64_t state;
};

// The mutant being parsed, told when it brings the program down: a sanitizer exits after its
// report without returning here
static unsigned long g_mutant(0);
static const char* g_mutantFile(NULL);
static void ReportMutant() {
	if (g_mutantFile == NULL)
		return;
	std::fprintf(stderr, "\nFAILED mutant %lu, of '%s'; to repeat it, with the same files: --mutate 1 --start %lu\n", g_mutant, g_mutantFile, g_mutant);
	std::fflush(stderr);
}
static void OnSignal(int signal) {
	ReportMutant();
	std::signal(signal, SIG_DFL);
	std::raise(signal);
}
#ifdef TESTS_ADDRESS_SANITIZER
extern "C" void __sanitizer_set_death_callback(void (*callback)(void));
#endif

static int Mutate(unsigned long start, unsigned long count, std::vector<File>& files) {
#ifdef TESTS_ADDRESS_SANITIZER
	__sanitizer_set_death_callback(ReportMutant);
#else
	std::signal(SIGSEGV, OnSignal);
#endif
	std::signal(SIGABRT, OnSignal);
	std::signal(SIGFPE, OnSignal);
	unsigned long parsed(0);
	std::vector<std::vector<size_t> > entries;
	for (size_t i=0; i<files.size(); ++i)
		entries.push_back(FindEntries(files[i].data));
	for (unsigned long i=0; i<count; ++i) {
		g_mutant = start + i;
		Random random(g_mutant);
		const size_t index(g_mutant % files.size());
		g_mutantFile = files[index].name.c_str();
		Bytes& data(files[index].data);
		std::vector<std::pair<size_t, uint8_t> > changes;
		for (unsigned j=1+random()%8; j-- > 0; ) {
			// half of the changes in the format, count and value of an IFD entry, a quarter near
			// the start, where the headers are, and a quarter where a real file, which is mostly
			// image, has its metadata
			const unsigned where(random() % 4);
			size_t position(random());
			if (where < 2 && !entries[index].empty()) {
				position = entries[index][position % entries[index].size()];
				// the format as often as all the rest
				const unsigned field(random() % 20);
				position += field < 10 ? 2 + field%2 : 2 + field%10;
			} else {
				position %= std::min<size_t>(data.size(), where == 2 ? 256 : 64*1024);
			}
			changes.push_back(std::make_pair(position, data[position]));
			// a small number, as formats and most counts are, an extreme one, or any
			const unsigned kind(random() % 3);
			const uint8_t value((uint8_t)random());
			data[position] = kind == 0 ? value % 20 : kind == 1 ? 0xff : value;
		}
		const bool isCut(random() % 4 == 0);
		const size_t length(isCut ? random() % data.size() : data.size());
		EXIFInfo info;
		int ret;
		if (length < 1024*1024) {
			// a copy of the exact size, for the sanitizers to see any read past it
			const Bytes exact(data.begin(), data.begin() + (std::ptrdiff_t)length);
			ret = info.parseFrom(exact.data(), (unsigned)length, Unstore, NULL);
		} else {
			ret = info.parseFrom(data.data(), (unsigned)length, Unstore, NULL);
		}
		if (ret == PARSE_SUCCESS)
			++parsed;
		for (; !changes.empty(); changes.pop_back())
			data[changes.back().first] = changes.back().second;
	}
	g_mutantFile = NULL;
	std::printf("%lu corruptions of %u files, %lu still parsed\n", count, (unsigned)files.size(), parsed);
	return 0;
}

int main(int argc, const char** argv) {
	g_program = argv[0];
	if (argc >= 2 && std::string(argv[1]) == "--write") {
		Bytes data(MakeLongJPEG());
		return argc >= 3 && !ReadFile(argv[2], data) ? 1 : WriteOutput(data);
	}
	if (argc >= 3 && std::string(argv[1]) == "--pipe")
		return ComparePiped(argc-2, argv+2);
	std::vector<File> files(MakeFiles());
	if (argc >= 3 && std::string(argv[1]) == "--mutate") {
		int i(3);
		unsigned long start(0);
		if (argc >= 5 && std::string(argv[3]) == "--start") {
			start = std::strtoul(argv[4], NULL, 10);
			i = 5;
		}
		for (; i<argc; ++i) {
			File file = {argv[i], Bytes()};
			if (!ReadFile(argv[i], file.data)) {
				std::printf("error: can not read '%s'\n", argv[i]);
				return 1;
			}
			files.push_back(file);
		}
		return Mutate(start, std::strtoul(argv[2], NULL, 10), files);
	}
	g_verbose = argc == 2 && std::string(argv[1]) == "--verbose";
	TestFormats(files);
	TestTIFF();
	TestTIFFPointers();
	TestBigTIFFHeader();
	TestShortValues();
	TestExtraValues();
	TestTIFFLimits();
	TestBlocks();
	TestCompressed();
	TestJXLBoxes();
	TestPNG();
	TestWebP();
	TestStreams();
#ifndef TINYEXIF_NO_XMP_SUPPORT
	TestXMPDescriptions();
	TestXMPMalformed();
	TestXMPFormats();
	TestXMPLimits();
	TestGPSAccuracy();
	TestPhotogrammetryTags();
#endif // TINYEXIF_NO_XMP_SUPPORT
	TestCorruptions(files);
	std::printf("%u checks, %u failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
