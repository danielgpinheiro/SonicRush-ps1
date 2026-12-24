/*
 * P10 WP1: Bare-metal 24-voice PS1 SPU driver.
 * Strictly 16-bit halfword MMIO writes via nugget common/hardware/spu.h.
 * Silent ADPCM loop block parked at 0x7FFE0; 8 exact 224-sample (7x32) DS PSG
 * duty-cycle ADPCM loops parked at 0x7F800..0x7FBFF.
 */
#include "audio/spu.hh"

#include <common/hardware/counters.h>
#include <common/hardware/dma.h>
#include <common/hardware/hwregs.h>
#include <common/hardware/spu.h>

#define CTRL_ENABLE    0x8000u
#define CTRL_DAC       0x4000u
#define CTRL_NOISE_MSK 0x3F00u
#define CTRL_XFER_MASK 0x0030u
#define CTRL_XFER_DMAW 0x0020u
#define CTRL_XFER_DMAR 0x0030u
#define CTRL_CD_AUDIO  0x0001u

#define DMA_CHUNK_WORDS 16u

volatile uint32_t g_ps1SpuDmaBytes = 0;

namespace {

alignas(4) const uint8_t s_dummyBlock[16] = {0, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

void delayUs(unsigned us) {
    for (volatile unsigned i = 0; i < us * 10u; ++i) {
    }
}

/* every SPU wait is bounded (nugget's spuupload.h polls 65,536 times): a stuck channel must not hang the console */
void waitDmaDone() {
    for (uint32_t i = 0; (DMA_CTRL[DMA_SPU].CHCR & (1u << 24)) && i < 0x100000u; i++) {
    }
    delayUs(2u * DMA_CHUNK_WORDS);
}

void setTransferMode(uint16_t mode) {
    uint16_t ctrl = SPU_CTRL & (uint16_t)~CTRL_XFER_MASK;
    SPU_CTRL = ctrl;
    for (uint32_t i = 0; (SPU_STATUS & CTRL_XFER_MASK) && i < 65536u; i++) {
    }
    SPU_CTRL = (uint16_t)(ctrl | mode);
    for (uint32_t i = 0; ((SPU_STATUS & CTRL_XFER_MASK) != mode) && i < 65536u; i++) {
    }
}

void startDma(uint32_t addr, const void *data, uint32_t len, bool write) {
    waitDmaDone();
    uint32_t words = (len + 3u) / 4u;
    uint32_t chunk = words < DMA_CHUNK_WORDS ? words : DMA_CHUNK_WORDS;
    uint32_t count = words < DMA_CHUNK_WORDS ? 1u : words / DMA_CHUNK_WORDS;
    setTransferMode(0);
    SPU_RAM_DTA = (uint16_t)(addr / 8u);
    setTransferMode(write ? CTRL_XFER_DMAW : CTRL_XFER_DMAR);
    SBUS_DEV4_CTRL = (SBUS_DEV4_CTRL & ~(0xfu << 24)) | ((write ? 0u : 2u) << 24);
    DPCR = (DPCR & ~(7u << 16)) | (4u << 16) | (1u << 19);
    DMA_CTRL[DMA_SPU].MADR = (uintptr_t)data;
    DMA_CTRL[DMA_SPU].BCR = chunk | (count << 16);
    DMA_CTRL[DMA_SPU].CHCR = (write ? 1u : 0u) | (1u << 9) | (1u << 24);
}

/* Upload 8 exact 224-sample (7 x 32) DS PSG square waves using SPU ADPCM filter 0
 * (zero predictor feedback -> zero ringing, each of the 8 steps of a period PS1_SPU_PSG_OVER samples long). */
void uploadPsgLoops() {
    alignas(4) uint8_t buf[8 * 128];
    for (int d = 0; d < 8; ++d) {
        uint8_t *dst = buf + d * 128;
        const int highStart = 7 - d; /* duty 0: 1/8 high .. duty 6: 7/8 high, duty 7: silent */
        for (int blk = 0; blk < 8; ++blk) {
            uint8_t *b = dst + blk * 16;
            b[0] = 0x00;              /* filter 0, shift 0 -> nibble +/-7 = +/-28672 (full DS PSG level) */
            b[1] = blk == 0 ? 0x04 : blk == 7 ? 0x03 : 0x02; /* loop start; inside the loop; loop end + repeat */
            for (int p = 0; p < 14; ++p) {
                const int s0 = blk * 28 + p * 2;
                const int s1 = s0 + 1;
                uint8_t n0 = 0, n1 = 0;
                if (d < 7) {
                    n0 = ((s0 / 4 & 7) >= highStart) ? 0x7u : 0x9u;
                    n1 = ((s1 / 4 & 7) >= highStart) ? 0x7u : 0x9u;
                }
                b[2 + p] = (uint8_t)((n1 << 4) | n0);
            }
        }
    }
    PS1SpuWrite(PS1_SPU_PSG_BASE, buf, sizeof(buf));
}

uint32_t s_keyed = 0;        /* voices started a moment ago */
uint16_t s_keyOnLine[24];

/* The scanline counter; a single read can return a wrong value (nugget, psyqo/src/spu.cpp). */
uint16_t currentLine() {
    uint16_t line = COUNTERS[1].value;
    for (unsigned i = 0; i < 4; i++) {
        const uint16_t again = COUNTERS[1].value;
        if (again == line) break;
        line = again;
    }
    return line;
}

/* REG-140: the SPU looks at the key-on registers once every two samples (1,536 CPU cycles) and a second write before
 * that replaces the first: of two notes started in a row the first was lost. So the voices keyed on less than two
 * scanlines (2,150 cycles each) ago are written again; a note that had begun starts over, 0.1 ms in at the most. */
void keyOn(int voice) {
    const uint16_t now = currentLine();
    for (int v = 0; v < 24; v++)
        if ((uint16_t)(now - s_keyOnLine[v]) >= 2) s_keyed &= ~(1u << v);
    s_keyed |= 1u << voice;
    s_keyOnLine[voice] = now;
    if (voice < 16)
        SPU_KEY_ON_LOW = (uint16_t)s_keyed;
    else
        SPU_KEY_ON_HIGH = (uint16_t)(s_keyed >> 16);
}

}  // namespace

void PS1SpuWrite(uint32_t addr, const void *data, uint32_t len) {
    /* Transfer in 64-byte multiples first, then any remaining 16/32/48-byte tail. */
    const uint8_t *src = static_cast<const uint8_t *>(data);
    const uint32_t bulk = len & ~63u;
    if (bulk) {
        startDma(addr, src, bulk, true);
        waitDmaDone();
        addr += bulk;
        src += bulk;
    }
    const uint32_t rem = len & 63u;
    if (rem) {
        startDma(addr, src, rem, true);
        waitDmaDone();
    }
    g_ps1SpuDmaBytes = g_ps1SpuDmaBytes + len;
}

void PS1SpuRead(uint32_t addr, void *data, uint32_t len) {
    uint8_t *dst = static_cast<uint8_t *>(data);
    const uint32_t bulk = len & ~63u;
    if (bulk) {
        startDma(addr, dst, bulk, false);
        waitDmaDone();
        addr += bulk;
        dst += bulk;
    }
    const uint32_t rem = len & 63u;
    if (rem) {
        startDma(addr, dst, rem, false);
        waitDmaDone();
    }
}

void PS1SpuInit() {
    SPU_CTRL = CTRL_ENABLE;
    for (uint32_t i = 0; (SPU_STATUS & CTRL_XFER_MASK) && i < 65536u; i++) {
    }
    SPU_VOL_MAIN_LEFT = 0x3fff;
    SPU_VOL_MAIN_RIGHT = 0x3fff;
    SPU_REVERB_LEFT = 0;
    SPU_REVERB_RIGHT = 0;
    SPU_REVERB_ADDR = (uint16_t)(PS1_SPU_REVERB_ADDR / 8u);
    SPU_VOL_CD_LEFT = 0;
    SPU_VOL_CD_RIGHT = 0;
    SPU_VOL_EXT_LEFT = 0;
    SPU_VOL_EXT_RIGHT = 0;

    PS1SpuWrite(PS1_SPU_DUMMY_ADDR, s_dummyBlock, sizeof(s_dummyBlock));
    uploadPsgLoops();

    for (int v = 0; v < 24; ++v) {
        SPU_VOICES[v].volumeLeft = 0;
        SPU_VOICES[v].volumeRight = 0;
        SPU_VOICES[v].sampleRate = PS1_SPU_PITCH_UNIT;
        SPU_VOICES[v].sampleStartAddr = (uint16_t)(PS1_SPU_DUMMY_ADDR / 8u);
        SPU_VOICES[v].adsrLo = 0x00ff;
        SPU_VOICES[v].adsrHi = 0x0000;
    }
    SPU_PITCH_MOD_LOW = 0;
    SPU_PITCH_MOD_HIGH = 0;
    SPU_NOISE_EN_LOW = 0;
    SPU_NOISE_EN_HIGH = 0;
    SPU_REVERB_EN_LOW = 0;
    SPU_REVERB_EN_HIGH = 0;
    SPU_KEY_ON_LOW = 0xffff;
    SPU_KEY_ON_HIGH = 0x00ff;

    SPU_CTRL = CTRL_ENABLE | CTRL_DAC | CTRL_CD_AUDIO;
}

void PS1SpuVoicePlay(int voice, uint32_t addr, uint32_t pitch, uint16_t volL, uint16_t volR) {
    if (voice < 0 || voice >= 24) return;
    volatile SPUVoice &v = SPU_VOICES[voice];
    v.volumeLeft = volL & 0x3fffu;
    v.volumeRight = volR & 0x3fffu;
    v.sampleRate = (uint16_t)(pitch > 0x3fffu ? 0x3fffu : pitch);
    v.sampleStartAddr = (uint16_t)(addr / 8u);
    /* Instant attack (0), sustain level 15, decay/sustain/release rates 0:
     * DS envelope is computed per 192 Hz tick in snd_drv.c and written to volL/volR. */
    v.adsrLo = 0x00ff;
    v.adsrHi = 0x0000;
    v.currentVolume = 0x7fff;
    keyOn(voice);
}

void PS1SpuVoiceVolume(int voice, uint16_t volL, uint16_t volR) {
    if (voice < 0 || voice >= 24) return;
    volatile SPUVoice &v = SPU_VOICES[voice];
    v.volumeLeft = volL & 0x3fffu;
    v.volumeRight = volR & 0x3fffu;
}

void PS1SpuVoicePitch(int voice, uint32_t pitch) {
    if (voice < 0 || voice >= 24) return;
    SPU_VOICES[voice].sampleRate = (uint16_t)(pitch > 0x3fffu ? 0x3fffu : pitch);
}

void PS1SpuVoiceStop(uint32_t voiceMask) {
    s_keyed &= ~voiceMask;
    SPU_KEY_OFF_LOW = (uint16_t)(voiceMask & 0xffffu);
    SPU_KEY_OFF_HIGH = (uint16_t)((voiceMask >> 16) & 0x00ffu);
}

void PS1SpuVoiceSetNoise(int voice, bool enable) {
    if (voice < 0 || voice >= 24) return;
    if (voice < 16) {
        uint16_t m = SPU_NOISE_EN_LOW;
        SPU_NOISE_EN_LOW = enable ? (uint16_t)(m | (1u << voice)) : (uint16_t)(m & ~(1u << voice));
    } else {
        uint16_t m = SPU_NOISE_EN_HIGH;
        SPU_NOISE_EN_HIGH = enable ? (uint16_t)(m | (1u << (voice - 16))) : (uint16_t)(m & ~(1u << (voice - 16)));
    }
}

void PS1SpuSetNoiseClock(uint8_t stepShift) {
    uint16_t ctrl = SPU_CTRL & (uint16_t)~CTRL_NOISE_MSK;
    SPU_CTRL = (uint16_t)(ctrl | (((uint16_t)(stepShift & 0x3fu)) << 8));
}

uint16_t PS1SpuVoiceEnvelope(int voice) {
    if (voice < 0 || voice >= 24) return 0;
    return SPU_VOICES[voice].currentVolume;
}

void PS1SpuSetCdVolume(uint16_t left, uint16_t right) {
    SPU_VOL_CD_LEFT = left & 0x7fffu;
    SPU_VOL_CD_RIGHT = right & 0x7fffu;
}
