/* P03 WP5: the synthetic 60 fps test scene (demo.cpp): a GTE-projected spinning emerald, a SPRT_16 checkerboard, the
 * boot-test cells, the HUD; the fiber ticks once per frame. */
#pragma once

#include <stdint.h>

#include <psyqo/font.hh>
#include <psyqo/scene.hh>
#include <psyqo/trigonometry.hh>

#include "platform/pad.hh"
#include "srush.hh"

namespace sr {

class DemoScene final : public psyqo::Scene {
    void start(StartReason reason) override;
    void frame() override;
    void uploadTexture();

  public:
    psyqo::Font<8> *m_font = nullptr;
    PS1Pad *m_pad = nullptr;

  private:
    psyqo::Trig<> m_trig;
    psyqo::Angle m_rot = 0;
    uint32_t m_lastFrame = 0;
    bool m_started = false;
};

int demoFiberMain(int argc, char **argv); /* the cooperative fiber's entry (ps1/fiber.cpp) */

}  // namespace sr
