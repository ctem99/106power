/* The helpers of blocks under the names that the compiler of the 10A190 developer tools gives them. libclosure-38 has them no more;
 * 10A190's libSystem still has. */
#include <Block_private.h>

void _Block_copy_assign(void *, const void *);
void _Block_destroy(const void *);
void _Block_byref_assign_copy(void *, const void *, int);
void _Block_byref_release(const void *);

void
_Block_copy_assign(void *to, const void *block)
{
	_Block_object_assign(to, block, BLOCK_FIELD_IS_BLOCK);
}

void
_Block_destroy(const void *block)
{
	_Block_object_dispose(block, BLOCK_FIELD_IS_BLOCK);
}

void
_Block_byref_assign_copy(void *to, const void *variable, int flags)
{
	_Block_object_assign(to, variable, BLOCK_FIELD_IS_BYREF | (flags & BLOCK_FIELD_IS_WEAK));
}

void
_Block_byref_release(const void *variable)
{
	_Block_object_dispose(variable, BLOCK_FIELD_IS_BYREF);
}
