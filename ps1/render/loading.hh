/*
 * P16b: the loading picture, bottom right of the screen (the user's sonic-rush-loading.gif, 12 frames of 64 x 48).
 *
 * It appears once a frame has waited on blocking CD reads for kLoadingSceneAt vertical blanks when a scene is being
 * loaded (loadingScene), for kLoadingShowAt in a running scene: a conversation's next portrait never flashes it. The frames live in SPU RAM (PS1_SPU_ICON_BASE): no main RAM, no VRAM of
 * their own. While a load blocks the main loop nothing is drawn, so the hidden framebuffer is free: it holds the
 * frames, a clean copy of the corner and the composed picture.
 */
#pragma once

#include <stdint.h>

namespace sr {

constexpr unsigned kLoadingSceneAt = 15; /* 250 ms */
constexpr unsigned kLoadingShowAt = 60;  /* 1 s */

/* the frames are in SPU RAM (boot) */
void loadingEnable(bool on);
/* a stage, the menus or a cutscene starts loading in this frame */
void loadingScene();
/* the picture of this frame is a fade almost at its end, to `bgr`: a load that starts in this frame or the next one, before
 * the fade's last pictures are on the screen, fills the screen with it. For one frame. */
void loadingCover(uint32_t bgr);
/* from the CD wait loop, as often as it likes */
void loadingTick();
/* the load is over: puts the corner back and gives the hidden buffer a valid picture. Once a frame, before its list. */
void loadingEnd();
/* something else was drawn over both framebuffers during the load (disc_error.cpp): start again */
void loadingForget();

}  // namespace sr
