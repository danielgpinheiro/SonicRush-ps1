/* P16: what survives a MENUS.OVL reload of the memory card code (ps1/save/card_ovl.cpp). Plan: P16 brief D16-1..12. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { SR_CARD_UNPROBED = 0, SR_CARD_OFF, SR_CARD_ON };

typedef struct SrCard {
    uint8_t mode;      /* SR_CARD_*: OFF = the game runs without saving */
    uint8_t port;      /* 0 / 1 */
    uint8_t block;     /* 1..15 */
    uint8_t side;      /* the newest verified generation: 0 A, 1 B */
    uint8_t pending;   /* a commit (or a changed setting) has not reached the card yet */
    uint8_t savedLang, savedRumble; /* the settings on the card */
    uint8_t ramValid;  /* g_save_image holds a written backup (it stays in RAM between overlays) */
    uint32_t counter, crc; /* the newest generation's number and CRC */
    int (*fetch)(uint8_t *img); /* set by MENUS.OVL around menus_init: fills the DS backup image from the card */
} SrCard;
extern SrCard g_srCard;

/* debug / test builds: the card is gone from the Nth sector write on, for five transfers (0 = off); the card in the slot
 * is another one at the next save */
extern int32_t g_srCardFail, g_srCardSwap;

/* P16c: the build stamp from VERSION.TXT, drawn on the title screen (bottom left); empty without the file */
extern char g_srVersion[20];

#ifdef __cplusplus
}
namespace sr {
/* called by the menus overlay (mn_ps1.cpp) */
void cardBoot();            /* before menus_init: looks for the card once a boot, and arms g_srCard.fetch */
void cardAfterInit();       /* after menus_init */
bool cardModal();           /* a card screen is up: the menus do not run this frame */
void cardFrame(uint32_t pressed); /* InputState buttons pressed; one sector at most */
bool cardSelect();          /* SELECT: true = used here (language on a card screen, vibration on Options) */
void cardDraw();
void cardShutdown();        /* finishes a running save, frees the text */
}  // namespace sr
#endif
