#include "insn.h"

namespace p18::arm64 {

#define FAMILY(name)
#define LAYOUT(name)
#define OP(name)
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2) #name,
static const char *const form_names[] = {
#include "forms.inc"
};
#undef FORM
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2) text,
static const char *const mnemonics[] = {
#include "forms.inc"
};
#undef FORM
#undef FAMILY
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2)
#define FAMILY(name) #name,
static const char *const family_names[] = {
#include "forms.inc"
};

const char *form_name(u32 form) { return form < forms ? form_names[form] : "none"; }
const char *form_mnemonic(u32 form) { return form < forms ? mnemonics[form] : "none"; }
const char *family_name(u32 family) { return family < families ? family_names[family] : "none"; }

}  // namespace p18::arm64
