// The names of operations and families, apart from the decoder, which holds no strings.
#include "insn.h"

namespace p18 {

static const char *const operation_names[] = {
#define OP(name, text) text,
#include "ops.inc"
#undef OP
};

static const char *const family_names[] = {
#define FAMILY(name) #name,
#include "families.inc"
#undef FAMILY
};

const char *operation_name(u32 op) { return op < operations ? operation_names[op] : "?"; }
const char *family_name(u32 family) { return family < families ? family_names[family] : "?"; }

}  // namespace p18
