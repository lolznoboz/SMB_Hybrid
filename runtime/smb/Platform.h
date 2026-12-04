// Platform abstraction. Game code talks only to these interfaces; each
// target (PS3 via PSL1GHT, headless PC for testing) implements them.
//
// The Xbox 360 build talks to XAM/XInput/D3D9 directly (see the import list
// at the top of default.xex.c); everything that touched those goes here.
#pragma once

#include "Types.h"
#include <string>

namespace smb {

// Buttons use Xbox names so 360 game logic carries over unchanged.
// PS3 mapping: A=Cross, B=Circle, X=Square, Y=Triangle, Back=Select.
enum PadButton
{
    PAD_UP     = 1 << 0,
    PAD_DOWN   = 1 << 1,
    PAD_LEFT   = 1 << 2,
    PAD_RIGHT  = 1 << 3,
    PAD_START  = 1 << 4,
    PAD_BACK   = 1 << 5,
    PAD_LTHUMB = 1 << 6,
    PAD_RTHUMB = 1 << 7,
    PAD_LB     = 1 << 8,
    PAD_RB     = 1 << 9,
    PAD_A      = 1 << 12,
    PAD_B      = 1 << 13,
    PAD_X      = 1 << 14,
    PAD_Y      = 1 << 15,
    PAD_LT     = 1 << 16,   // digital L2
    PAD_RT     = 1 << 17    // digital R2
};

struct PadState
{
    bool connected;
    u32  buttons;      // PadButton bits
    f32  lx, ly;       // -1..1, +y = up (XInput convention)
    f32  rx, ry;
    PadState() : connected(false), buttons(0), lx(0), ly(0), rx(0), ry(0) {}
    bool down(u32 b) const { return (buttons & b) != 0; }
};

typedef u32 TextureHandle;   // 0 = none

// One corner of a screen-space quad: pixels (y down, origin top-left) + UV.
struct QuadVertex
{
    f32 x, y;
    f32 u, v;
};

class IRenderer
{
public:
    virtual ~IRenderer() {}
    virtual u32  width() const = 0;
    virtual u32  height() const = 0;
    virtual void beginFrame(f32 r, f32 g, f32 b) = 0;
    virtual void endFrame() = 0;            // flush, present / flip
    // Seconds the last beginFrame + endFrame spent waiting for the GPU or
    // vsync (for the perf log; 0 where not measured).
    virtual f64 frameWaitSeconds() const { return 0.0; }
    // Decodes a PNG (as stored in .tp packages) into a texture.
    virtual TextureHandle createTextureFromPng(const u8* png, size_t size) = 0;
    // Texture from raw pixels, 4 bytes each in R, G, B, A order, rows top first.
    virtual TextureHandle createTextureRgba(const u8* rgba, u32 w, u32 h) = 0;
    virtual void destroyTexture(TextureHandle h) = 0;
    // Textured quad, corners in order TL, TR, BR, BL. Colour transform as
    // in Flash: out = texel * mul + add (rgba, add in 0..1 units).
    // Alpha-blended, drawn in call order.
    virtual void drawQuad(TextureHandle tex, const QuadVertex v[4],
                          const f32 mul[4], const f32 add[4]) = 0;
    // hybrid: the same with a colour multiplier per corner (vertex colours)
    virtual void drawQuadColors(TextureHandle tex, const QuadVertex v[4],
                                const f32 mul[4][4], const f32 add[4]) { drawQuad(tex, v, mul[0], add); }
    // hybrid: `count` triangles, 3 corners each in v, one colour transform
    // (or, with vmul, a multiplier per corner)
    virtual void drawTriangles(TextureHandle tex, const QuadVertex* v, u32 count, const f32 mul[4],
                               const f32 add[4], const f32 (*vmul)[4] = 0)
    {
        for (u32 i = 0; i < count; ++i) {
            const QuadVertex q[4] = { v[3 * i], v[3 * i + 1], v[3 * i + 2], v[3 * i + 2] };
            if (vmul) {
                const f32 m[4][4] = { { vmul[3*i][0], vmul[3*i][1], vmul[3*i][2], vmul[3*i][3] },
                                      { vmul[3*i+1][0], vmul[3*i+1][1], vmul[3*i+1][2], vmul[3*i+1][3] },
                                      { vmul[3*i+2][0], vmul[3*i+2][1], vmul[3*i+2][2], vmul[3*i+2][3] },
                                      { vmul[3*i+2][0], vmul[3*i+2][1], vmul[3*i+2][2], vmul[3*i+2][3] } };
                drawQuadColors(tex, q, m, add);
            } else drawQuad(tex, q, mul, add);
        }
    }
    // Full-screen bloom applied when the frame ends (takes effect from the
    // next beginFrame): glow = blur(max(scene - threshold, 0)),
    // screen = scene + glow * intensity.
    virtual void setBloom(bool enabled, f32 threshold, f32 intensity) = 0;
    // Point lights with hard shadows (the levels' light list). For each
    // light: beginLight(), then drawShadow() for every shadow quad (these
    // only mark pixels, nothing is drawn), then drawLight(), which ADDS
    // texel * rgb to everything inside the quad that no shadow of this light
    // covers. Back ends use the stencil buffer (PS3) or a mask (preview).
    virtual void beginLight() = 0;
    virtual void drawShadow(const QuadVertex v[4]) = 0;
    virtual void drawLight(TextureHandle tex, const QuadVertex v[4], const f32 rgb[3]) = 0;
    // hybrid: after beginLight() + drawShadow()s, draw the light yourself
    // between lightDrawBegin() (additive, outside the shadows) and
    // lightDrawEnd() (back to normal drawing; safe to call any time)
    virtual void lightDrawBegin() {}
    virtual void lightDrawEnd() {}
    // hybrid: additive blending (ONE, ONE) instead of alpha blending
    virtual void setAdditive(bool on) { (void)on; }
};

class IAudio
{
public:
    virtual ~IAudio() {}
    // Stubs until the converted (non-XMA) audio set exists.
    virtual void playMusic(const std::string& name, bool loop) = 0;
    virtual void stopMusic() = 0;
    virtual void playSound(const std::string& name) = 0;
};

class IPlatform
{
public:
    virtual ~IPlatform() {}
    virtual bool init() = 0;
    virtual void shutdown() = 0;
    // Pumps system events. Returns false when the app should quit
    // (XMB "Quit Game", window closed, frame limit in headless mode).
    virtual bool pump() = 0;
    virtual void readPad(int index, PadState& out) = 0;
    virtual f64  timeSeconds() = 0;
    // Folder that contains gamedata/ and resources/.
    virtual std::string dataRoot() const = 0;
    virtual const char* name() const = 0;

    virtual IRenderer* renderer() = 0;
    virtual IAudio*    audio() = 0;

    // On-screen keyboard (the PS3 system OSK). startTextInput() opens it;
    // textInputState() reports TEXT_PENDING while it is up, then TEXT_DONE
    // (with the typed text, ASCII) or TEXT_CANCELED once, then TEXT_IDLE.
    enum TextInputState { TEXT_IDLE, TEXT_PENDING, TEXT_DONE, TEXT_CANCELED };
    virtual bool startTextInput(const char* title, const char* initial, u32 maxLen) = 0;
    virtual TextInputState textInputState(std::string* text) = 0;
};

// Implemented by exactly one platform source file per build.
IPlatform* createPlatform(int argc, char** argv);

} // namespace smb
