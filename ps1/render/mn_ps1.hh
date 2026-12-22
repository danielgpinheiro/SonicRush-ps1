/* P14: PS1 Front-End Menus (MENUS.OVL) bridge & vtable interface. */
#pragma once

#include <stdint.h>

extern "C" {
#include "engine/input.h"
#include "menus/menus.h"
}

namespace sr {

struct MenusStats {
    uint32_t heapUsed;
    uint32_t heapPeak;
    uint32_t heapAllocs;
    uint32_t heapFails;
    uint32_t vramTexUsed;
    uint32_t vramClut256;
    uint32_t vramClut16;
    const char *sceneName;
    int language;
};

struct MenusPs1Ops {
    bool (*start)(uint8_t *heapBase, uint32_t heapBytes, uint32_t mndataLba, const uint8_t *toc, uint32_t tocCount,
                  bool resumeFromStage, MenuExit exitHow, uint32_t score, int lives, int emeralds, uint32_t time);
    MenuRequest (*runFrame)(const InputState *in);
    void (*draw)();
    void (*shutdown)();
    void (*getStats)(MenusStats *out);
    void (*setLanguage)(int lang);
    int (*getLanguage)();
    void (*setSavePreset)(uint32_t flags, uint16_t sonicProg, uint16_t blazeProg, uint8_t emeralds);
    const char *(*sceneName)();
    int (*textMask)(const char *s, uint8_t *out, int w, int h);
    int (*storyStageNew)(); /* StoryProgress_IsStageNew (CsStory.stage_new of the story cutscenes) */
    /* P15 D15-2: a zone-map talk runs as a full-screen cutscene. runFrame returns MENU_REQ_UNAVAILABLE "TalkMap"
     * (character, demo = the map step); talkResume copies where the zone map goes on; resumeZoneMap re-enters it
     * there after the talk (call after start) */
    void (*talkResume)(MenuZoneMapResume *out);
    void (*resumeZoneMap)(const MenuZoneMapResume *r);
    /* the staff roll ended with CS_NEXT_UNLOCK_NOTICES (call after start) */
    void (*postStaffRoll)();
    /* P17 Battle Play: player 2's pad for the next runFrame; back from a race (call after start: the menus' state of
     * before the race went with the overlay, so the request sets it again) -> the results screen */
    void (*setPad2)(const InputState *in2);
    void (*vsExit)(const MenuRequest *race, const VsRaceResult *res);
    bool (*select)(); /* SELECT pressed: true = the card screens or Options used it (P16) */
};

/* Resident storage filled by menus_ovl_register() right after MENUS.OVL is loaded. */
extern const MenusPs1Ops *g_ps1MenusOps;
void ps1MenusRegister(const MenusPs1Ops *ops);

}  // namespace sr

extern "C" void menus_ovl_register(void);
