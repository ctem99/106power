// The family `system`: instructions a program may not use. The decoder gives them with their exception, and the frame
// raises it; none comes here.
#include "lift.h"

namespace p18 {

outcome lift_system(frame &, const insn &) { return outcome::not_translated; }

}  // namespace p18
