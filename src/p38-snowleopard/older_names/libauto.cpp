/* Two functions that CoreFoundation and Foundation of Mac OS X 10.5 take from libauto and that 10.6's has no more. In 10.5.8 the first sets the
 * layout of a block and the second does nothing. */
#include "AutoZone.h"

extern "C" void
auto_zone_set_layout_type(auto_zone_t *zone, void *block, auto_memory_type_t type)
{
	((Auto::Zone *)zone)->block_set_layout(block, type);
}

extern "C" void
auto_zone_write_barrier_range(auto_zone_t *, void *, size_t)
{
}
