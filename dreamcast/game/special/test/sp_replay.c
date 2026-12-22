/* sp_replay DIR STAGE QUOTA [FRAMES]: a Special Stage played by sp_debug.h, its state's checksum every 64 frames, as
 * the console prints it with SRDEBUG special=STAGE,QUOTA,1 (built with -DSRUSH_PS1 -DPS1SIM=1: the console's code) */
#include <stdio.h>
#include <stdlib.h>
#include "../sp_debug.h"

int g_input_deadzone = 24;   /* ps1/render/sp_ps1.cpp */

int main(int argc, char **argv) {
    int r = 0, f, n = argc > 4 ? atoi(argv[4]) : 40000;
    SpecialResult res;
    if (argc < 4)
        return 2;
    special_set_path(argv[1]);
    special_debug_force_quota(atoi(argv[3]));
    if (special_init(atoi(argv[2]), 0) != 0)
        return 1;
    s_dbg_frame = s_dbg_gap = 0;
    for (f = 0; f < n && !r; f++) {
        InputState in;
        sp_debug_input(&in);
        r = special_run_frame(&in);
        if (++s_dbg_frame % 64 == 0 || r)
            printf("sp crc %d %08x rings %d state %d\n", s_dbg_frame, (unsigned)sp_debug_crc(),
                   (int)gSpecialStageWork->unk18->unk148, (int)gSpecialStageWork->unk18->unk228);
    }
    special_result(&res);
    printf("sp end %d result %d rings %d springs %d/%d attacks %d hurt %d\n", s_dbg_frame, r, res.rings, (int)g_sp_trace.tricks_ok,
           (int)g_sp_trace.tricks_fail, (int)g_sp_trace.attacks, (int)g_sp_trace.hurt);
    special_shutdown();
    return 0;
}
