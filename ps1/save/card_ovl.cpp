/* P16: the memory card (MENUS.OVL). One 8 KiB block, two verified generations of gSaveData, never formats, asks before
 * it creates anything. The sector transfer is psyqo::MemoryCard's polled one (byte sequence, select and acknowledge
 * timings; MIT, PCSX-Redux authors) with every wait bounded and no interrupt handler: an overlay must not leave one
 * behind (docs/ports/sonic-rush/execution/p16-memory-card.md D16-4, D16-5).
 *
 * Block layout (128-byte frames): 0 title, 1 icon, 4..10 generation A, 36..42 generation B; the rest is unused. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <common/syscalls/syscalls.h>
#include <psyqo/hardware/cpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/hardware/sio.hh>
#include <psyqo/sio0-bus.hh>
#include <psyqo/xprintf.h>

#include "gpu_chain.hh"
#include "platform/pad.hh"
#include "platform/perf.hh"
#include "render/ovl2d.hh"
#include "save/card.h"
#include "srbuild.h"
#include "srush.hh"

extern "C" {
#include "engine/input.h"
#include "menus/mn_internal.h"
#include "save/save.h"
extern volatile uint32_t psyqoFrameCounter;
}

namespace {

using namespace psyqo::Hardware;

/* ------------------------------------------------------------------ one sector */
enum Err : uint8_t { kOk, kNoCard, kBad };

constexpr uint32_t kAckShort = 0x4000, kAckLong = 0x40000;

uint32_t s_lastXfer;   /* vertical blank of the last transfer */
bool s_anyXfer;

bool xchg(uint8_t out, uint8_t *in, uint32_t ackTimeout) {
    SIO::Ctrl |= SIO::Control::CTRL_ERRRES;
    CPU::IReg.clear(CPU::IRQ::Controller);
    SIO::Data = out;
    uint32_t n = 0;
    while (!(SIO::Stat & SIO::Status::STAT_RXRDY))
        if (++n > kAckShort) return false;
    *in = SIO::Data;
    if (!ackTimeout) return true; /* the last byte: a card does not acknowledge it */
    n = 0;
    while (!CPU::IReg.isSet(CPU::IRQ::Controller))
        if (++n > ackTimeout) return false;
    n = 0;
    while ((SIO::Stat & SIO::Status::STAT_ACK) && ++n < kAckShort) {}
    return true;
}

Err transferOnce(int port, unsigned sector, uint8_t *buf, bool write) {
    psyqo::SIO0Bus::Lock bus; /* the pad's vertical-blank poll stands down */
    const uint8_t msb = (uint8_t)(sector >> 8), lsb = (uint8_t)sector;
    uint8_t r = 0, sum = (uint8_t)(msb ^ lsb);
    Err e = kBad;
    SIO::Ctrl = ((unsigned)port * SIO::Control::CTRL_PORTSEL) | SIO::Control::CTRL_DTR;
    SIO::Baud = 0x88;
    while (SIO::Stat & SIO::Status::STAT_RXRDY) SIO::Data.throwAway();
    SIO::Ctrl |= (SIO::Control::CTRL_TXEN | SIO::Control::CTRL_ACKIRQEN);
    for (unsigned i = 0; i < 100; i++) asm("");
    do {
        if (!xchg(0x81, &r, kAckShort)) { e = kNoCard; break; }
        if (!xchg(write ? 0x57 : 0x52, &r, kAckLong)) break;
        if (!xchg(0, &r, kAckLong) || r != 0x5a) break;
        if (!xchg(0, &r, kAckLong) || r != 0x5d) break;
        if (!xchg(msb, &r, kAckLong) || !xchg(lsb, &r, kAckLong)) break;
        bool ok = true;
        if (write) {
            for (unsigned i = 0; ok && i < 128; i++) {
                ok = xchg(buf[i], &r, kAckLong);
                sum ^= buf[i];
            }
            if (!ok || !xchg(sum, &r, kAckLong)) break;
            if (!xchg(0, &r, kAckLong) || r != 0x5c) break;
            if (!xchg(0, &r, kAckLong) || r != 0x5d) break;
        } else {
            if (!xchg(0, &r, kAckLong) || r != 0x5c) break;
            if (!xchg(0, &r, kAckLong) || r != 0x5d) break;
            if (!xchg(0, &r, kAckLong) || r != msb) break;
            if (!xchg(0, &r, kAckLong) || r != lsb) break;
            for (unsigned i = 0; ok && i < 128; i++) {
                ok = xchg(0, &buf[i], kAckLong);
                sum ^= buf[i];
            }
            if (!ok || !xchg(0, &r, kAckLong) || r != sum) break;
        }
        if (xchg(0, &r, 0) && r == 0x47) e = kOk;
    } while (false);
    SIO::Ctrl = 0;
    s_lastXfer = psyqoFrameCounter;
    s_anyXfer = true;
    return e;
}

/* D16-6: two vertical blanks between transfers leave a slow card at least a whole field deselected */
bool cardRested() { return !s_anyXfer || psyqoFrameCounter - s_lastXfer >= 2; }

Err transfer(int port, unsigned sector, uint8_t *buf, bool write) {
#if SR_DEBUG_OVERLAY || SR_TEST
    if (g_srCardFail > 1 && write) g_srCardFail--;
    if (g_srCardFail == 1) {
        printf("SRUSH card: test, no card from here (sector %u %s)\n", sector, write ? "write" : "read");
        g_srCardFail = -1;
    }
    if (g_srCardFail < 0) { /* it is back after five answers of nothing: the save's three tries and one look */
        g_srCardFail = g_srCardFail <= -5 ? 0 : g_srCardFail - 1;
        return kNoCard;
    }
#endif
    return transferOnce(port, sector, buf, write);
}

/* scene loads: waits the rest out, up to three tries */
Err transferWait(int port, unsigned sector, uint8_t *buf, bool write) {
    Err e = kBad;
    for (int t = 0; t < 3; t++) {
        while (!cardRested()) {}
        e = transfer(port, sector, buf, write);
        if (e == kOk || (e == kNoCard && t == 1)) break;
    }
    return e;
}

/* ------------------------------------------------------------------ the block */
constexpr char kFileName[] = "BESLES-00000SRUSH";
constexpr unsigned kGenFrame[2] = {4, 36};
constexpr uint16_t kVersion = 1;

struct Gen {
    char magic[4];
    uint16_t version, length;
    uint32_t counter;
    uint8_t lang, rumble, pad[14];
    uint32_t crc; /* over the 28 bytes before it and the data */
    SaveData data;
};
static_assert(sizeof(SaveData) == SAVE_DATA_SIZE && sizeof(Gen) == 32 + SAVE_DATA_SIZE);
constexpr unsigned kGenFrames = (sizeof(Gen) + 127) / 128;
union GenBuf {
    Gen g;
    uint8_t raw[kGenFrames * 128];
};
alignas(4) GenBuf s_out; /* the generation being written (a snapshot) or, while a card is read, the best one so far */
alignas(4) uint8_t s_sec[128];

/* "SONIC RUSH" (full width) + the Japanese title, Shift-JIS */
constexpr uint8_t kTitle[] = {0x82, 0x72, 0x82, 0x6e, 0x82, 0x6d, 0x82, 0x68, 0x82, 0x62, 0x81, 0x40, 0x82, 0x71,
                              0x82, 0x74, 0x82, 0x72, 0x82, 0x67, 0x81, 0x40, 0x83, 0x5c, 0x83, 0x6a, 0x83, 0x62,
                              0x83, 0x4e, 0x81, 0x45, 0x83, 0x89, 0x83, 0x62, 0x83, 0x56, 0x83, 0x85};
uint8_t s_icon[32 + 128]; /* mcicon.bin (tools/ps1/pack_menus.py): CLUT, 16x16 4bpp */

uint32_t crc32(uint32_t crc, const uint8_t *p, unsigned n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
uint32_t genCrc(const Gen &g) {
    return crc32(crc32(0, reinterpret_cast<const uint8_t *>(&g), 28), reinterpret_cast<const uint8_t *>(&g.data),
                 SAVE_DATA_SIZE);
}
uint8_t frameSum(const uint8_t *f) {
    uint8_t c = 0;
    for (unsigned i = 0; i < 127; i++) c ^= f[i];
    return c;
}
bool isOurFile(const uint8_t *f) {
    return f[0] == 0x51 && !memcmp(f + 10, kFileName, sizeof(kFileName)) && frameSum(f) == f[127];
}
bool isFree(const uint8_t *f) { return (f[0] & 0xf0) == 0xa0 && frameSum(f) == f[127]; }

enum Found : uint8_t { kFFile, kFFree, kFFull, kFUnformatted, kFNone };

Found scanPort(int port, uint8_t *block) {
    Err e = transferWait(port, 0, s_sec, false);
    if (e == kNoCard) return kFNone;
    if (e != kOk || s_sec[0] != 'M' || s_sec[1] != 'C' || frameSum(s_sec) != s_sec[127]) return kFUnformatted;
    Found f = kFFull;
    for (unsigned b = 1; b < 16; b++) {
        e = transferWait(port, b, s_sec, false);
        if (e == kNoCard) return kFNone;
        if (e != kOk) continue; /* an unreadable directory frame is neither ours nor free */
        if (isOurFile(s_sec)) {
            *block = (uint8_t)b;
            return kFFile;
        }
        if (f != kFFree && isFree(s_sec)) {
            f = kFFree;
            *block = (uint8_t)b;
        }
    }
    return f;
}

/* D16-7: the file on either card, else the first card (slot 1 before slot 2) that is there */
Found scanCards() {
    uint8_t b[2] = {0, 0};
    Found f[2];
    int pick = 0;
    f[0] = scanPort(0, &b[0]);
    f[1] = f[0] == kFFile ? kFNone : scanPort(1, &b[1]);
    if (f[1] == kFFile || f[0] == kFNone) pick = f[1] == kFNone ? 0 : 1;
    g_srCard.port = (uint8_t)pick;
    g_srCard.block = b[pick];
    printf("SRUSH card: slot1 %d slot2 %d -> slot %d block %d\n", (int)f[0], (int)f[1], pick + 1, (int)b[pick]);
    return f[pick];
}

/* both generations; the newest good one stays in s_out. Returns the good ones as bits; *damaged = one is present but
 * unreadable */
int readGens(bool *damaged) {
    GenBuf *tmp = static_cast<GenBuf *>(ps1_mn_malloc(sizeof(GenBuf)));
    int good = 0;
    uint32_t best = 0;
    *damaged = false;
    if (!tmp) return 0;
    for (int side = 0; side < 2; side++) {
        bool ok = true, blank = false;
        for (unsigned k = 0; ok && k < kGenFrames; k++) {
            ok = transferWait(g_srCard.port, g_srCard.block * 64u + kGenFrame[side] + k, tmp->raw + k * 128, false) == kOk;
            if (k == 0 && ok && tmp->g.magic[0] == 0) {
                blank = true;
                break;
            }
        }
        if (blank) continue;
        const Gen &g = tmp->g;
        if (!ok || memcmp(g.magic, "SRMC", 4) || g.version != kVersion || g.length != SAVE_DATA_SIZE ||
            g.crc != genCrc(g)) {
            *damaged = true;
            printf("SRUSH card: generation %c damaged\n", 'A' + side);
            continue;
        }
        if (!good || (int32_t)(g.counter - best) > 0) {
            memcpy(&s_out, tmp, sizeof(s_out));
            best = g.counter;
            g_srCard.side = (uint8_t)side;
            g_srCard.counter = best;
            g_srCard.crc = g.crc;
        }
        good |= 1 << side;
    }
    ps1_mn_free(tmp);
    return good;
}

/* the DS backup image (save.h) around one SaveData: the pair its counter selects, defaults in the others */
void buildImage(uint8_t *img, const SaveData &d) {
    SaveData def;
    SaveData_SetDefaults(&def);
    memset(img, 0xff, SAVE_IMAGE_SIZE);
    memcpy(img, g_mn_data.save_sig, 12);
    for (unsigned s = 0; s < SAVE_SLOTS; s++)
        memcpy(img + SAVE_SLOT_BASE + s * SAVE_SLOT_STRIDE, s / 2 == d.unk4 % 5 ? &d : &def, SAVE_DATA_SIZE);
}

/* ------------------------------------------------------------------ screens */
enum Screen : uint8_t {
    kScNone, kScAsk, kScNoCard, kScFull, kScUnformatted, kScDamaged, kScRestored, kScFail, kScOther, kScWriting, kScCount
};
enum Buttons : uint8_t { kBtNone, kBtYesNo, kBtContinueRetry, kBtRetryContinue, kBtOk };
constexpr uint8_t kButtons[kScCount] = {kBtNone, kBtYesNo, kBtContinueRetry, kBtContinueRetry, kBtContinueRetry,
                                        kBtYesNo, kBtOk, kBtRetryContinue, kBtYesNo, kBtNone};

/* gGameLanguage order: jpn eng fra deu ita spa. '|' ends a line; at most 30 characters a line, 3 lines. The DS name
 * font has the Latin accents and the kana, no kanji. */
const char *const kText[kScCount][6] = {
    {},
    {"ソニックラッシュのセーブデータが|ありません。あたらしくつくりますか?|(1ブロック)",
     "There is no Sonic Rush data.|Create it on this memory card?|It uses 1 block.",
     "Pas de sauvegarde Sonic Rush.|En créer une sur cette carte|mémoire ? (1 bloc)",
     "Kein Sonic Rush-Spielstand.|Auf dieser Memory Card|anlegen? (1 Block)",
     "Nessun salvataggio Sonic Rush.|Crearlo su questa Memory Card?|(1 blocco)",
     "No hay datos de Sonic Rush.|¿Crearlos en esta tarjeta|de memoria? (1 bloque)"},
    {"メモリーカードがありません。|セーブはされません。",
     "No memory card found.|Your progress will not|be saved.",
     "Aucune carte mémoire.|La progression ne sera pas|sauvegardée.",
     "Keine Memory Card gefunden.|Der Spielstand wird nicht|gespeichert.",
     "Nessuna Memory Card.|I progressi non saranno|salvati.",
     "No hay tarjeta de memoria.|El progreso no se guardará."},
    {"メモリーカードにあきがありません。|セーブには1ブロックひつようです。",
     "The memory card is full.|1 free block is needed|to save the game.",
     "La carte mémoire est pleine.|Il faut 1 bloc libre pour|sauvegarder.",
     "Die Memory Card ist voll.|Zum Speichern wird 1 freier|Block benötigt.",
     "La Memory Card è piena.|Serve 1 blocco libero per|salvare.",
     "La tarjeta de memoria está|llena. Hace falta 1 bloque|libre para guardar."},
    {"メモリーカードがフォーマット|されていません。セーブはされません。",
     "The memory card is not|formatted. Your progress|will not be saved.",
     "La carte mémoire n'est pas|formatée. La progression ne|sera pas sauvegardée.",
     "Die Memory Card ist nicht|formatiert. Der Spielstand|wird nicht gespeichert.",
     "La Memory Card non è|formattata. I progressi non|saranno salvati.",
     "La tarjeta de memoria no tiene|formato. El progreso no se|guardará."},
    {"セーブデータがこわれています。|あたらしくつくりますか?",
     "The save data is damaged.|Start new save data?",
     "Les données sont endommagées.|Commencer une nouvelle|sauvegarde ?",
     "Der Spielstand ist beschädigt.|Neuen Spielstand anlegen?",
     "I dati sono danneggiati.|Creare un nuovo salvataggio?",
     "Los datos están dañados.|¿Crear datos nuevos?"},
    {"さいごのセーブがこわれています。|ひとつまえのセーブをよみこみました。",
     "The last save was damaged.|The save before it has been|restored.",
     "La dernière sauvegarde était|endommagée. La précédente a|été restaurée.",
     "Der letzte Spielstand war|beschädigt. Der vorherige|wurde wiederhergestellt.",
     "L'ultimo salvataggio era|danneggiato. Ripristinato|quello precedente.",
     "La última partida guardada|estaba dañada. Se recuperó|la anterior."},
    {"セーブできませんでした。|メモリーカードをたしかめてください。",
     "The game could not be saved.|Check the memory card.",
     "La sauvegarde a échoué.|Vérifiez la carte mémoire.",
     "Speichern fehlgeschlagen.|Bitte Memory Card prüfen.",
     "Salvataggio non riuscito.|Controlla la Memory Card.",
     "No se ha podido guardar.|Revisa la tarjeta de memoria."},
    {"このカードにはべつのセーブデータが|あります。うわがきしますか?",
     "This card holds another|Sonic Rush save.|Overwrite it?",
     "Cette carte contient une autre|sauvegarde Sonic Rush.|L'écraser ?",
     "Diese Karte enthält einen|anderen Spielstand.|Überschreiben?",
     "Questa Memory Card contiene un|altro salvataggio.|Sovrascriverlo?",
     "Esta tarjeta tiene otra|partida de Sonic Rush.|¿Sobrescribirla?"},
    {"セーブちゅうです。|メモリーカードをぬかないでください。",
     "Saving.|Do not remove the memory card.",
     "Sauvegarde en cours.|Ne retirez pas la carte.",
     "Speichern läuft. Bitte Memory|Card nicht entfernen.",
     "Salvataggio in corso.|Non rimuovere la Memory Card.",
     "Guardando. No retires la|tarjeta de memoria."},
};
const char *const kHead[6] = {"メモリーカード スロット", "MEMORY CARD SLOT ", "CARTE MEMOIRE FENTE ",
                              "MEMORY CARD STECKPLATZ ", "MEMORY CARD SLOT ", "TARJETA MEMORIA RANURA "};
const char *const kButtonText[5][6] = {
    {},
    {"×はい   ○いいえ", "× YES    ○ NO", "× OUI    ○ NON", "× JA    ○ NEIN", "× SÌ    ○ NO", "× SÍ    ○ NO"},
    {"×つづける   ○もういちど", "× CONTINUE    ○ RETRY", "× CONTINUER  ○ RETENTER",
     "× WEITER    ○ WIEDERHOLEN", "× CONTINUA    ○ RIPROVA", "× CONTINUAR  ○ REINTENTAR"},
    {"×もういちど   ○つづける", "× RETRY    ○ CONTINUE", "× RETENTER  ○ CONTINUER",
     "× WIEDERHOLEN    ○ WEITER", "× RIPROVA    ○ CONTINUA", "× REINTENTAR  ○ CONTINUAR"},
    {"×つづける", "× CONTINUE", "× CONTINUER", "× WEITER", "× CONTINUA", "× CONTINUAR"},
};
const char *const kSavingText[6] = {"セーブちゅう…", "SAVING…", "SAUVEGARDE…", "SPEICHERN…", "SALVATAGGIO…",
                                    "GUARDANDO…"};
const char *const kRumbleText[2][6] = {
    {"SELECT: しんどう オフ", "SELECT: VIBRATION OFF", "SELECT : VIBRATION NON", "SELECT: VIBRATION AUS",
     "SELECT: Vibrazione no", "SELECT: Vibración no"},
    {"SELECT: しんどう オン", "SELECT: VIBRATION ON", "SELECT : VIBRATION OUI", "SELECT: VIBRATION AN",
     "SELECT: Vibrazione sì", "SELECT: Vibración sí"},
};

/* Battle Play's character select with no second controller (Sonic R's notice) */
const char *const kPad2Text[6] = {"コントローラが2こ ひつようです", "TWO CONTROLLERS ARE NEEDED", "DEUX MANETTES SONT REQUISES",
                                  "ZWEI CONTROLLER SIND NÖTIG", "SERVONO DUE CONTROLLER", "SE NECESITAN DOS MANDOS"};

/* Text as flat rectangles: no VRAM page, no CLUT, nothing the menus' own textures can evict. */
struct Rect {
    int16_t x;
    uint8_t y, w, h, colour;
};
struct TextBlock {
    Rect *r = nullptr;
    uint16_t n = 0, cap = 0;
};
TextBlock s_box, s_line, s_stamp;
enum Colour : uint8_t { kCoWhite, kCoBlack, kCoBlue };
constexpr uint32_t kRgb[3] = {0xffffffffu, 0xff000000u, 0xff0038a8u};

void textFree(TextBlock &t) {
    ps1_mn_free(t.r);
    t = TextBlock{};
}

unsigned decodeLine(const char *&s, uint16_t *out, unsigned cap) {
    unsigned n = 0;
    while (*s && *s != '|') {
        const uint8_t c = (uint8_t)*s++;
        uint16_t u = c;
        if (c >= 0xe0) {
            u = (uint16_t)((c & 15) << 12 | (s[0] & 63) << 6 | (s[1] & 63));
            s += 2;
        } else if (c >= 0xc0) {
            u = (uint16_t)((c & 31) << 6 | (*s++ & 63));
        }
        if (n < cap) out[n++] = u;
    }
    if (*s == '|') s++;
    return n;
}

/* one line, centred on cx (cx < 0: starts at -cx); each glyph's ink is covered greedily by its longest runs */
void textAdd(TextBlock &t, const char *&s, int cx, int y, Colour colour, int digit = -1) {
    uint16_t code[40];
    uint8_t rows[40 * 8];
    unsigned n = decodeLine(s, code, 39);
    if (digit >= 0) code[n++] = (uint16_t)('0' + digit);
    if (!t.r) {
        if (!t.cap) t.cap = 900;
        t.r = static_cast<Rect *>(ps1_mn_malloc(t.cap * sizeof(Rect)));
        t.n = 0;
    }
    if (!t.r || !menus_glyph_rows(code, (int)n, rows)) return;
    const int x0 = cx < 0 ? -cx : cx - (int)n * 4;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *g = rows + i * 8;
        for (int gy = 0; gy < 8; gy++)
            for (int gx = 0; gx < 8; gx++) {
                if (!(g[gy] & (0x80 >> gx))) continue;
                int w = 1, h = 1;
                while (gx + w < 8 && (g[gy] & (0x80 >> (gx + w)))) w++;
                while (gy + h < 8 && (g[gy + h] & (0x80 >> gx))) h++;
                if (w >= h) h = 1;
                else w = 1;
                for (int k = 0; k < h; k++) g[gy + k] &= (uint8_t) ~(((0xff00 >> w) & 0xff) >> gx);
                if (t.n < t.cap)
                    t.r[t.n++] = {(int16_t)(x0 + (int)i * 8 + gx), (uint8_t)(y + gy), (uint8_t)w, (uint8_t)h, colour};
            }
    }
}
void textDraw(const TextBlock &t, int ot) {
    for (unsigned i = 0; i < t.n; i++) {
        const Rect &r = t.r[i];
        emitFlatRect(ot, r.x, r.y, r.x + r.w, r.y + r.h, kRgb[r.colour]);
    }
}

Screen s_screen = kScNone;
int s_lineY = 229;
int s_boxLang = -1;
int s_lineLang = -1, s_lineKind = -1; /* the drawn line: 0 / 1 vibration, 2 saving, 3 no second controller */

constexpr int kBoxX0 = 24, kBoxX1 = 296, kBoxY0 = 64, kBoxY1 = 176;

void buildBox() {
    const int lang = mn_lang();
    textFree(s_box);
    s_boxLang = lang;
    if (s_screen == kScNone) return;
    const char *p = kHead[lang];
    textAdd(s_box, p, 160, kBoxY0 + 8, kCoWhite, g_srCard.port + 1);
    p = kText[s_screen][lang];
    int y = kBoxY0 + 32;
    while (*p) {
        textAdd(s_box, p, 160, y, kCoBlack);
        y += 13;
    }
    p = kButtonText[kButtons[s_screen]][lang];
    if (p) textAdd(s_box, p, 160, kBoxY1 - 22, kCoBlue);
}
void setScreen(Screen sc) {
    if (sc != kScNone) printf("SRUSH card: screen %d\n", (int)sc);
    s_screen = sc;
    buildBox();
}

/* the frame of the game's own caution box (the menus' caution pictures): dark outline with cut corners, a
 * blue or red border whose top holds the title, striped yellow inside */
void drawBox() {
    const bool red = s_screen == kScFail || s_screen == kScDamaged || s_screen == kScRestored;
    const uint32_t edge = red ? 0xffff0000u : 0xff0098ffu;
    textDraw(s_box, 1);
    for (int y = kBoxY0 + 24; y < kBoxY1 - 6; y += 4)
        emitFlatRect(2, kBoxX0 + 7, y + 2, kBoxX1 - 7, y + 4, 0xffffe700u);
    emitFlatRect(3, kBoxX0 + 7, kBoxY0 + 24, kBoxX1 - 7, kBoxY1 - 6, 0xffffff00u);
    static const int8_t cut[4] = {4, 3, 2, 1};
    for (int k = 0; k < 4; k++) { /* 45-degree corners: black k rows, then the border inside them */
        const int c = cut[k];
        emitFlatRect(3, kBoxX0 + 1 + c, kBoxY0 + 1 + k, kBoxX1 - 1 - c, kBoxY0 + 2 + k, edge);
        emitFlatRect(3, kBoxX0 + 1 + c, kBoxY1 - 2 - k, kBoxX1 - 1 - c, kBoxY1 - 1 - k, edge);
        emitFlatRect(4, kBoxX0 + c, kBoxY0 + k, kBoxX1 - c, kBoxY0 + 1 + k, 0xff000000u);
        emitFlatRect(4, kBoxX0 + c, kBoxY1 - 1 - k, kBoxX1 - c, kBoxY1 - k, 0xff000000u);
    }
    emitFlatRect(4, kBoxX0 + 1, kBoxY0 + 5, kBoxX1 - 1, kBoxY1 - 5, edge);
    emitFlatRect(5, kBoxX0, kBoxY0 + 4, kBoxX1, kBoxY1 - 4, 0xff000000u);
}

/* ------------------------------------------------------------------ jobs: a write a sector at a time */
enum Job : uint8_t { kJobNone, kJobSave, kJobCreate, kJobRenew };
/* Save: check the directory frame, write the other generation, read it back.
 * Create: check the block is still free, title, icon, blank both headers, generation A + read back, directory + read
 *         back (the file exists only once everything else is on the card).
 * Renew (both generations damaged): as Save into A, after blanking B's header. */
Job s_job = kJobNone;
uint8_t s_step, s_tries, s_side;
uint32_t s_tryCrc; /* the last generation a job tried to write */
bool s_jobModal;   /* the "saving" box is up (creation, retry) */
uint32_t s_quiet;  /* frames since a setting changed */

void jobStart(Job j, bool modal) {
    s_job = j;
    s_step = s_tries = 0;
    s_side = j == kJobSave ? (uint8_t)(g_srCard.side ^ 1) : 0;
    s_jobModal = modal;
    memset(&s_out, 0, sizeof(s_out));
    Gen &g = s_out.g;
    memcpy(g.magic, "SRMC", 4);
    g.version = kVersion;
    g.length = SAVE_DATA_SIZE;
    g.counter = j == kJobSave ? g_srCard.counter + 1 : 1;
    g.lang = gGameLanguage;
    g.rumble = g_srRumbleOn;
    memcpy(&g.data, &gSaveData, SAVE_DATA_SIZE);
    g.data.unk0 = SaveData_CalcChecksum(&g.data);
    g.crc = s_tryCrc = genCrc(g);
    g_srCard.pending = 0;
    if (modal) setScreen(kScWriting);
}

void dirFrame(uint8_t *f) {
    memset(f, 0, 128);
    f[0] = 0x51;
    f[5] = 0x20; /* 8,192 bytes */
    f[8] = f[9] = 0xff;
    memcpy(f + 10, kFileName, sizeof(kFileName));
    f[127] = frameSum(f);
}

/* one sector of the job; true while it goes on */
bool jobStep() {
    const unsigned base = g_srCard.block * 64u;
    unsigned st = s_step;
    Err e = kOk;
    bool match = true, last = false;
#if SR_DEBUG_OVERLAY || SR_TEST
    if (g_srCardSwap && s_job == kJobSave) { /* test: as if the player had put in another card with a save */
        g_srCardSwap = 0;
        g_srCard.crc ^= 1;
    }
#endif
    if (st == 0) {
        /* the card in the slot is still the one the game knows */
        e = transfer(g_srCard.port, g_srCard.block, s_sec, false);
        match = s_job == kJobCreate ? isFree(s_sec) : isOurFile(s_sec);
        if (e == kOk && !match) s_tries = 2; /* another card: no use in asking again */
    } else {
        st--;
        const unsigned pre = s_job == kJobCreate ? 4 : 1;
        if (st < pre && s_job == kJobSave) {
            /* and its newest generation is the one loaded or saved last: another card's file is never written over */
            const Gen *h = reinterpret_cast<const Gen *>(s_sec);
            e = transfer(g_srCard.port, base + kGenFrame[g_srCard.side], s_sec, false);
            match = !memcmp(h->magic, "SRMC", 4) && h->counter == g_srCard.counter && h->crc == g_srCard.crc;
            if (e == kOk && !match) s_tries = 2;
        } else if (st < pre) {
            unsigned frame = kGenFrame[1];
            memset(s_sec, 0, sizeof(s_sec));
            if (s_job == kJobCreate && st == 0) {
                frame = 0;
                s_sec[0] = 'S';
                s_sec[1] = 'C';
                s_sec[2] = 0x11; /* one icon frame */
                s_sec[3] = 1;    /* one block */
                memcpy(s_sec + 4, kTitle, sizeof(kTitle));
                memcpy(s_sec + 0x60, s_icon, 32);
            } else if (s_job == kJobCreate && st == 1) {
                frame = 1;
                memcpy(s_sec, s_icon + 32, 128);
            } else if (s_job == kJobCreate && st == 2) {
                frame = kGenFrame[0];
            }
            e = transfer(g_srCard.port, base + frame, s_sec, true);
        } else if ((st -= pre) < kGenFrames) {
            e = transfer(g_srCard.port, base + kGenFrame[s_side] + st, s_out.raw + st * 128, true);
        } else if ((st -= kGenFrames) < kGenFrames) {
            e = transfer(g_srCard.port, base + kGenFrame[s_side] + st, s_sec, false);
            match = !memcmp(s_sec, s_out.raw + st * 128, 128);
            last = st == kGenFrames - 1 && s_job != kJobCreate;
        } else if (st == kGenFrames) {
            dirFrame(s_sec);
            e = transfer(g_srCard.port, g_srCard.block, s_sec, true);
        } else {
            e = transfer(g_srCard.port, g_srCard.block, s_sec, false);
            match = isOurFile(s_sec);
            last = true;
        }
    }
    if (e != kOk || !match) {
        if (++s_tries < 3) return true;
        printf("SRUSH card: job %d failed at step %d (error %d match %d)\n", (int)s_job, (int)s_step, (int)e, (int)match);
        s_job = kJobNone;
        g_srCard.mode = SR_CARD_OFF;
        g_srCard.pending = 1;
        setScreen(kScFail);
        return false;
    }
    s_tries = 0;
    s_step++;
    if (!last) return true;
    s_job = kJobNone;
    g_srCard.mode = SR_CARD_ON;
    g_srCard.side = s_side;
    g_srCard.counter = s_out.g.counter;
    g_srCard.crc = s_out.g.crc;
    g_srCard.savedLang = s_out.g.lang;
    g_srCard.savedRumble = s_out.g.rumble;
    printf("SRUSH card: saved generation %u side %c slot %d block %d crc %08x\n", (unsigned)g_srCard.counter,
           'A' + s_side, g_srCard.port + 1, (int)g_srCard.block, (unsigned)s_out.g.data.unk0);
    if (s_jobModal) setScreen(kScNone);
    return false;
}

/* ------------------------------------------------------------------ what the player is asked */
bool s_atBoot; /* no save has been loaded or made yet: a card found by RETRY is read, not written over */

int fetchFromCard(uint8_t *img) {
    bool damaged = false;
    int good = 0;
    const Found f = scanCards();
    if (f == kFFile) good = readGens(&damaged);
    if (good) {
        const Gen &g = s_out.g;
        g_srCard.mode = SR_CARD_ON;
        g_srCard.savedLang = g.lang;
        g_srCard.savedRumble = g.rumble;
        if (g.lang < 6) menus_set_language(g.lang);
        g_srRumbleOn = g.rumble != 0;
        buildImage(img, g.data);
        printf("SRUSH card: loaded generation %u side %c crc %08x lang %d vibration %d\n", (unsigned)g.counter,
               'A' + g_srCard.side, (unsigned)g.data.unk0, (int)g.lang, (int)g.rumble);
        s_atBoot = false;
        if (damaged) g_srCard.pending = 1; /* the next save repairs the damaged side */
        s_screen = damaged ? kScRestored : kScNone;
        return 0;
    }
    g_srCard.mode = SR_CARD_OFF;
    s_screen = f == kFFile ? kScDamaged : f == kFFree ? kScAsk : f == kFFull ? kScFull
             : f == kFUnformatted ? kScUnformatted : kScNoCard;
    return 1;
}

void retry() {
    if (s_atBoot) {
        g_srCard.fetch = fetchFromCard;
        g_srCard.ramValid = 0;
        save_load();
        g_srCard.fetch = nullptr;
        setScreen(s_screen);
        return;
    }
    bool damaged = false;
    const uint32_t known = g_srCard.crc;
    const Found f = scanCards();
    if (f == kFFile) {
        const int good = readGens(&damaged);
        if (!good) setScreen(kScDamaged);
        else if (known && (g_srCard.crc == known || g_srCard.crc == s_tryCrc))
            jobStart(kJobSave, true); /* the same card again */
        else setScreen(kScOther);
        return;
    }
    setScreen(f == kFFree ? kScAsk : f == kFFull ? kScFull : f == kFUnformatted ? kScUnformatted : kScNoCard);
}

void giveUp() {
    g_srCard.mode = SR_CARD_OFF;
    g_srCard.pending = 0;
    s_atBoot = false;
    setScreen(kScNone);
}

void updateLine() {
    const int lang = mn_lang();
    const int kind = s_job != kJobNone && !s_jobModal                    ? 2
                     : g_mn_scene && !strcmp(g_mn_scene, "Options") ? (g_srRumbleOn ? 1 : 0)
                     : g_mn_scene && !strcmp(g_mn_scene, "PlayerSelectVs") && !mn_vs_cpu() && !(g_srPad2 >> 31) ? 3
                                                                                                               : -1;
    if (kind == s_lineKind && lang == s_lineLang) return;
    textFree(s_line);
    s_lineKind = kind;
    s_lineLang = lang;
    if (kind < 0) return;
    const char *p = kind == 3 ? kPad2Text[lang] : kind == 2 ? kSavingText[lang] : kRumbleText[kind][lang];
    s_lineY = kind == 3 ? 117 : 229; /* under the "please select" banners, clear of the names */
    textAdd(s_line, p, 160, s_lineY, kCoWhite);
}

}  // namespace

namespace sr {

void cardBoot() {
    s_job = kJobNone;
    s_screen = kScNone;
    s_boxLang = s_lineLang = s_lineKind = -1;
    s_box = s_line = s_stamp = TextBlock{};
    s_anyXfer = false;
    s_quiet = 0;
    s_atBoot = false;
    uint8_t *f = nullptr;
    uint32_t n = 0;
    memset(s_icon, 0, sizeof(s_icon));
    if (ps1_mn_load_file("/cd/menus/mcicon.bin", &f, &n) == 0 && n == sizeof(s_icon)) memcpy(s_icon, f, n);
    ps1_mn_free(f);
    menus_glyphs_open(); /* kept until the menus close: a load in the middle of a frame would cut the music */
    if (g_srCard.mode == SR_CARD_UNPROBED) {
        s_atBoot = true;
        g_srCard.fetch = fetchFromCard;
    }
}

void cardAfterInit() {
    if (g_srCard.mode == SR_CARD_UNPROBED) g_srCard.mode = SR_CARD_OFF; /* the menus data is missing: nothing to ask */
    g_srCard.fetch = nullptr;
    if (s_screen != kScNone) setScreen(s_screen);
}

bool cardModal() { return s_screen != kScNone; }

void cardFrame(uint32_t pressed) {
    if (s_job != kJobNone) {
        if (cardRested()) jobStep();
    } else if (s_screen != kScNone) {
        const bool yes = (pressed & (IN_JUMP | IN_START)) != 0, no = (pressed & IN_TRICK) != 0;
        switch (s_screen) {
        case kScAsk:
            if (yes) s_atBoot = false, jobStart(kJobCreate, true);
            else if (no) giveUp();
            break;
        case kScDamaged:
            if (yes) s_atBoot = false, jobStart(kJobRenew, true);
            else if (no) giveUp();
            break;
        case kScOther:
            if (yes) jobStart(kJobSave, true);
            else if (no) giveUp();
            break;
        case kScNoCard:
        case kScFull:
        case kScUnformatted:
            if (yes) giveUp();
            else if (no) retry();
            break;
        case kScFail:
            if (yes) retry();
            else if (no) giveUp();
            break;
        case kScRestored:
            if (yes || no) setScreen(kScNone);
            break;
        default: break;
        }
    } else if (g_srCard.mode == SR_CARD_ON) {
        /* a changed setting is saved once the player leaves it alone for a second and a half */
        const bool changed = g_srCard.savedLang != gGameLanguage || g_srCard.savedRumble != g_srRumbleOn;
        s_quiet = changed ? s_quiet + 1 : 0;
        if (g_srCard.pending || s_quiet >= 90) {
            s_quiet = 0;
            jobStart(kJobSave, false);
        }
    } else {
        g_srCard.pending = 0;
    }
    updateLine();
}

bool cardSelect() {
    if (s_screen != kScNone) {
        if (s_job == kJobNone) {
            menus_set_language((mn_lang() + 1) % 6);
            buildBox();
        }
        return true;
    }
    if (g_mn_scene && !strcmp(g_mn_scene, "Options")) {
        g_srRumbleOn = !g_srRumbleOn;
        s_quiet = 0;
        if (g_srRumbleOn) {
            rumbleLarge(0xc0, 14);
            rumbleSmall(14);
        } else {
            rumbleStop();
        }
        updateLine();
        return true;
    }
    return false;
}

/* P16c: the build stamp, only on the title screen, under its fades (OT 4) */
static void stampDraw() {
    if (!g_srVersion[0] || !g_mn_scene || strcmp(g_mn_scene, "TitleScreen")) {
        if (s_stamp.r) textFree(s_stamp);
        return;
    }
    if (!s_stamp.r) {
        const char *s = g_srVersion;
        s_stamp.cap = 200;
        textAdd(s_stamp, s, -8, 226, kCoWhite);
    }
    textDraw(s_stamp, 6);
}

void cardDraw() {
    stampDraw();
    if (s_line.n) {
        const int x0 = s_line.r[0].x - 6;
        int x1 = x0;
        for (unsigned i = 0; i < s_line.n; i++)
            if (s_line.r[i].x + s_line.r[i].w > x1) x1 = s_line.r[i].x + s_line.r[i].w;
        textDraw(s_line, 1);
        emitFlatRect(2, x0, s_lineY - 2, x1 + 6, s_lineY + 10, 0xff000000u);
    }
    if (s_screen != kScNone) drawBox();
}

/* the stage or cutscene that follows replaces this overlay: a running or waiting save is finished first */
void cardShutdown() {
    if (s_job == kJobNone && s_screen == kScNone && g_srCard.mode == SR_CARD_ON && g_srCard.pending)
        jobStart(kJobSave, false);
    while (s_job != kJobNone) {
        while (!cardRested()) {}
        jobStep();
    }
    if (g_srCard.mode == SR_CARD_OFF && s_screen == kScFail) {
        /* nobody was asked yet: the next time the menus open they try again and say so */
        g_srCard.mode = SR_CARD_ON;
        g_srCard.pending = 1;
    }
    s_screen = kScNone;
    textFree(s_box);
    textFree(s_line);
    textFree(s_stamp);
    menus_glyphs_close();
}

}  // namespace sr
