// fuzz_exif.cpp -- libFuzzer harness for TinyEXIF::EXIFInfo.
//
// This exercises the exact entry point that the third memory-safety report
// against this parser went through: attacker-controlled bytes handed straight
// to parseFrom(), with no assumptions about well-formedness. Their signature
// selects the format: JPEG, TIFF, BigTIFF, JPEG XL, PNG or WebP. The same bytes
// then go through the entries for a lone EXIF block.
// See fuzz/README.md for how to build, seed, and run it.
//
// This file is only compiled when BUILD_FUZZER is turned on (see
// CMakeLists.txt); it is not part of the library and is not built by
// default.
#include "TinyEXIF.h"
#include <cstddef>
#include <cstdint>
#include <limits>

// Stands for the Brotli decoder of the caller: the compressed boxes of the fuzzed
// JPEG XL files are taken as they are, so that the fuzzer reaches what is in them.
static bool Copy(const uint8_t* data, size_t length, std::vector<uint8_t>& output, size_t maxLength, void*)
{
	if (length > maxLength)
		return false;
	output.assign(data, data + length);
	return true;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	// EXIFInfo::parseFrom() takes an 'unsigned' length; guard the narrowing
	// conversion from libFuzzer's size_t instead of assuming it never fires.
	if (size > (std::numeric_limits<unsigned>::max)())
		return 0;

	TinyEXIF::EXIFInfo info;
	info.parseFrom(data, static_cast<unsigned>(size), Copy, NULL);
	info.clear();
	info.parseFromTIFFBlock(data, static_cast<unsigned>(size));
	info.clear();
	info.parseFromEXIFBox(data, static_cast<unsigned>(size));
	return 0;
}
