/* Host Battle Play simulation (route tool, CPU tests): one stage, two players, the real player,
 * object, camera and race code; the frame order of main.c run_vs_stage. */
#ifndef SRDC_VS_SIM_H
#define SRDC_VS_SIM_H
#include "../vs.h"
#include "../../objects/objects.h"

typedef struct VsSim {
    DcPlayer p[2];
    s32 start_x, start_y, goal_x, goal_y;
    u32 frame;               /* frames simulated */
    int deaths[2], dead[2];
    rlvl_map_t map;
    const rlvl_header_t *hdr;
} VsSim;
extern VsSim g_sim;

/* dirs: stages, player, objdata, sprites (build/dreamcast/...); stage "z11"; characters of P1 / P2 */
int vs_sim_init(const char *stages, const char *player, const char *objdata, const char *sprites, const char *stage,
                int chara1, int chara2);
/* one frame with the two pads (DS bits, held only: pressed / released from the previous frame) */
void vs_sim_frame(u16 held1, u16 held2);
/* as the PlayStation port runs the race (ps1/game/vs_ps1.cpp): six object views, one scanned a tick, and `pre` ticks
 * under the title card before GO. Before the first frame; g_sim_ps1 = 1 before vs_sim_init. */
extern int g_sim_ps1;
void vs_sim_ps1(u32 pre);
int vs_sim_finished(int i);
/* the camera that follows player i after the last frame (its saved viewport context) */
void vs_sim_view(int i, s32 *x, s32 *y, u32 *flags);
#endif
