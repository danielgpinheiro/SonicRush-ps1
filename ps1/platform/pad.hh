// PS1Pad: psyqo's AdvancedPad reduced to what the game reads (from the RSDK ports, PS1/docs/perf/43-rsdk-v3-v4-performance-limits.md C11). The engine reads only pad 1 (Pad1a: port 1,
// or pad A of a multitap there), but AdvancedPad's Fast mode polled both ports every frame, and an empty port 2 never
// sends /ACK: each frame waited out its whole timeout (~105 us) after one byte, about half of the ~5 hblanks readPad
// cost (nocash psx-spx "Controller and Memory Card I/O Ports"; "PSX expects No-connection if not returned Acknowledge
// less than 100 usec", "Controller and Memory Card Signals"). PS1Pad polls port 1 only, every frame, with
// AdvancedPad's own byte sequence, timings and multitap handling (copied from nugget/psyqo/src/advancedpad.cpp, MIT,
// PCSX-Redux authors; nugget itself stays upstream). Same API for the calls the port makes.
#pragma once
#include <stdint.h>
#include <psyqo/advancedpad.hh>

/* P16: DualShock vibration. The pulses are counted by the vertical-blank poll itself, so one ends on time even while a
 * load blocks the main loop. A new pulse replaces a weaker or a shorter one. */
extern uint8_t g_srRumbleOn;                       /* the player's setting (Options, saved on the card) */
extern volatile uint32_t g_srRumblePad;            /* 0 no answer yet, 1 one-motor method, 2 DualShock */
extern volatile uint32_t g_srRumbleMotors, g_srRumblePulses; /* small << 8 | large now; pulses begun (tests) */
void rumbleLarge(uint8_t strength, uint8_t frames); /* strength: about 60h is the least that turns the motor */
void rumbleSmall(uint8_t frames);
void rumbleStop();

class PS1Pad {
  public:
    using Pad    = psyqo::AdvancedPad::Pad;
    using Button = psyqo::AdvancedPad::Button;
    void initialize();
    void setPollPort2(bool always) { m_pollPort2 = always; }
    bool isPadConnected(Pad pad) const { return (unsigned)pad < 8 && m_padData[(unsigned)pad].connected == 0; }
    bool isButtonPressed(Pad pad, Button button) const {
        return (unsigned)pad < 8 && (m_padData[(unsigned)pad].buttons & (1 << (unsigned)button)) == 0;
    }

    /* the left stick as the d-pad (analog mode, pad 1): AdvancedPad button bits */
    uint32_t stickButtons() const {
        const PadData &d = m_padData[0];
        if (d.connected != 0 || (d.padType != 0x73 && d.padType != 0x53)) return 0;
        const uint8_t x = d.adc[2], y = d.adc[3];
        return (x < 0x40 ? 1u << 7 : x > 0xc0 ? 1u << 5 : 0u) | (y < 0x40 ? 1u << 4 : y > 0xc0 ? 1u << 6 : 0u);
    }
    /* its x, -128..127 (0 inside the dead zone or without a stick): the Special Stage steers with it */
    int stickX() const {
        const PadData &d = m_padData[0];
        if (d.connected != 0 || (d.padType != 0x73 && d.padType != 0x53)) return 0;
        const int x = (int)d.adc[2] - 128;
        return x > -24 && x < 24 ? 0 : x;
    }

  private:
    void readPad();
    void readPort(uint8_t port, uint8_t small = 0, uint8_t large = 0);
    void configStep();
    union PadData {
        struct {
            uint8_t connected;
            uint8_t padType;
            uint16_t buttons;
            uint8_t adc[8];
        };
        uint16_t packed[6];
    };
    PadData m_padData[8]; // port 1: Pad1a-Pad1d [0..3]; port 2: Pad2a-Pad2d [4..7]
    uint8_t m_p2Probe = 0;
    bool m_pollPort2 = false;
    uint8_t m_config = 0; // 0..2: next configuration packet (enter, map the motors, leave); 3 settled
};
