// SC3's port on BozoEngine: what every port file includes. The context helpers (bozo/context.h), the generated
// functions by name (sc3_functions.h, made by bozo-recomp from the disc's ELF with SC3's externals), the game's
// addresses for that disc (sc3_region.h: sc3::addr and sc3::fn, from sc3_addresses.txt) and the port API
// (bozo/port.h). Each subsystem registers its overrides from its own install(), called by applySc3 (sc3_port.cpp).
#pragma once

#include "bozo/context.h"
#include "bozo/port.h"
#include "bozo/recomp.h"
#include "sc3_functions.h"
#include "sc3_region.h"

#include <memory>
#include <string>
#include <vector>

using PS2Runtime = Runtime;

namespace bozo::render
{
    struct Texture;
}

namespace sc3
{
    using Registry = bozo::port::Registry;

    constexpr uint32_t kEntry = 0x100008u;

    namespace frame
    {
        void install(Registry &runtime);
        void state(bozo::state::Archive &a);
    }
    namespace clock
    {
        void install(Registry &runtime);
        void state(bozo::state::Archive &a);
        // The horizontal blanks so far, 16 bits; reading the same count again charges a line (a poll takes time).
        uint32_t lines(PS2Runtime *runtime, R5900Context *ctx);
        uint32_t linesSinceVblank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
        // In real time, the frame's start on the EE clock and on the host's (each frame end): the polls of the lines
        // and of the frame clock keep the EE no further ahead of the host than it is here.
        void anchor(PS2Runtime *runtime);
        void stateLoaded();
        // A field in EE cycles and in seconds, at the rate the game set the display to (PAL 50 Hz, NTSC and PAL60
        // 59.94 Hz).
        constexpr uint64_t kNtscFieldCycles = bozo::port::kEeClockHz * 1001u / 60000u;
        uint64_t fieldCycles(PS2Runtime *runtime);
        double fieldSeconds(PS2Runtime *runtime);
    }
    namespace packet
    {
        void install(Registry &runtime);
        void copyScratchpad(PS2Runtime *runtime, uint32_t ram, uint32_t scratchpad, uint32_t quadwords, bool toScratchpad);
        void closeDepth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
        void closeFixed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    }
    namespace ot
    {
        void install(Registry &runtime);
        void kick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
        void dropFrame(uint8_t *rdram);
        void stateLoaded();
        // A frame with no kick (a movie's): presents what the renderer holds.
        void presentAlone();
        void holdStill();
        bool hidden(uint32_t address);
        // The frame being built draws the full-screen movie's picture last, over GS rectangle (x0, y0)-(x1, y1).
        void drawMovie(uint8_t *rdram, float x0, float y0, float x1, float y1);
        void shutdown();
    }
    namespace twoD
    {
        void install(Registry &runtime);
        void shutdown();
        // The game's 16:9 setting (*(ScreenMode) +0x50): the window stretches its picture to 16:9 while it is on.
        bool screenWide();
        // The scene the game is in (*(Scene)): 0xB the character select, 0x8 a fight; ~0 before the game runs.
        uint32_t scene();
        // 16:9 adjustments, read once from the environment. SC3_WIDE_ZOOM: the 3D (meshes and their effects) zoomed about
        // the centre in a fight, 1 none (the 16:9 view shows more at the sides: a little zoom brings the fighters back
        // towards them). SC3_WIDE_2D: the 2D the window stretches to 16:9 brought back towards its own proportions, 0 none,
        // 1 its 4:3 shape (narrower, its height kept), about the screen's centre so that pieces stay together, a draw against a
        // side of the screen held against it (the pillars); full-width pictures (backgrounds, fades) stay stretched.
        float wideZoom();
        float wide2d();
        // SC3_2D_DUMP=1: every 2D draw of one frame, two seconds into each scene, written to stderr (its place, size,
        // texture): what the 16:9 rules for a screen are made from.
        bool dump2d();
    }
    namespace meshes
    {
        void install(Registry &runtime);
        void shutdown();
        // The character select's move out to a side (16:9) for something drawn about this x (GS coordinates): a fighter's
        // models, and the 2D the scene projects with them (the fog a fighter comes out of). 0 elsewhere.
        // ownSide: by its own middle's side (a fighter's smoke: it lay on the other fighter's sword, and went with it).
        float selectShift(float centreX, bool ownSide = false);
        // The screen origin's move the game gave the GS's 2D (ScreenOffset with 0x4000), as the frame's playback is at.
        void gifOffset(float &x, float &y);
        // The weapon select's weapon drawn lately (the screen origin moved to -160 -94 in the last frames).
        bool weaponShown();
    }
    namespace textures { void install(Registry &runtime); void shutdown(); }
    namespace vu0 { void install(Registry &runtime); }
    namespace movies
    {
        void install(Registry &runtime);
        // At every frame end: the movies' clocks, pictures and soundtracks.
        void tick(PS2Runtime *runtime);
        // A smaller movie's current picture by Sofdec handle, for the 2D builders: RGBA rows (alpha 0x80 = 1.0), nothing copied while `known` is
        // its number.
        bool picture(PS2Runtime *runtime, uint32_t handle, uint32_t known, std::vector<uint32_t> &rgba, uint32_t &width, uint32_t &height, uint32_t &number);
        std::shared_ptr<const bozo::render::Texture> fullScreenPicture();
        // The part of the full-screen film shown, u0 v0 u1 v1 of its picture: its black bands left out, kept in proportion
        // and centred (the whole picture when there is none).
        void filmView(float view[4]);
        void shutdown();
        std::string unsaveable();
        void stateLoaded();
    }
    namespace audio { void install(Registry &runtime); }
    namespace options
    {
        // The display copy's 1, 2, 1 blur over three lines, the TV's anti-flicker filter (SC3_NO_DEFLICKER=1: off).
        bool deflicker();
        // Textures sampled with the mip levels TEX1 asks for (SC3_MIPMAPS=0: level 0 only).
        bool mipmaps();
        // Any thread; the next frame draws with it (sc3's settings window, bozo/sc3_settings.h).
        void setDeflicker(bool on);
        void setMipmaps(bool on);
    }
    void statsLine(const char *format, ...) __attribute__((format(printf, 1, 2)));
    // The console language the game reads from the OSD settings: SC3_LANGUAGE (en, fr, de, es, it; the PAL disc has all
    // five), English when unset. Set at _InitSys, before the game reads it.
    void applyLanguage(PS2Runtime *runtime);
    // After the game's last frame, while the renderer still exists: players stopped, every texture and draw the port keeps released.
    void shutdown();
    void state(bozo::state::Archive &a, Runtime *runtime);
    std::string unsaveable();
}
