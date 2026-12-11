#include "hardware.h"
#include "physical/physical.h"
#define KSH_MODEL KS_MODEL_ID
#include "physical/record.inc"
#include <zephyr/sys/util.h>
bool ks_display_present(void) {
#if KS_IS_DONGLE
    return false;
#else
    return ksh_flags() & (KS_IS_LEFT_HALF ? KSH_LEFT_DISPLAY : KSH_RIGHT_DISPLAY);
#endif
}
