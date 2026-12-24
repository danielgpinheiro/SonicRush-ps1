/*
 * REG-094: the screen for a disc that cannot be read. Text straight into both framebuffers with the CPU: it needs no
 * file, no texture memory and no free memory. The loaders below it never see a failed read: the read is tried again.
 */
#pragma once

#include <stdint.h>

extern "C" {
extern volatile uint32_t g_srDiscErrors;     /* screens shown */
extern volatile uint32_t g_srDiscErrorShown; /* one is on the screen now */
}

namespace sr {

/* three attempts failed: returns when the player presses START; never if the drive no longer answers at all */
void discReadError(bool canRetry);
/* a file the game cannot do without is not on a full disc: stops there, with its name */
[[noreturn]] void discFileMissing(const char *file);

}  // namespace sr
