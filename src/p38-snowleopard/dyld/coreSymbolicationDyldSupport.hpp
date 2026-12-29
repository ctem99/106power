/* Stands in for a header of Apple's that is not published: how dyld tells CoreSymbolication, of the performance tools, what it loads and
 * unloads. The form of that shared page is not known, so no version of it counts as valid and nothing is told. */
#ifndef CORE_SYMBOLICATION_DYLD_SUPPORT_HPP
#define CORE_SYMBOLICATION_DYLD_SUPPORT_HPP

#include <stdint.h>

class ImageLoader;

struct CSCppDyldSharedMemoryPage {
	bool is_valid_version() const { return false; }
};

static inline void coresymbolication_load_image(CSCppDyldSharedMemoryPage*, const ImageLoader*, uint64_t) {}
static inline void coresymbolication_unload_image(CSCppDyldSharedMemoryPage*, const ImageLoader*) {}

#endif
