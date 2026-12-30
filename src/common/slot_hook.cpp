#include "xdk/hle.h"

// true = slot 255 ("no slot"), so skip the table lookup
bool SkipNoSlot(X86Context& ctx, uint8_t* base) {
    return ctx.eax == 0xFF;
}