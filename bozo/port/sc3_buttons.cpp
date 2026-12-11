// The controller's buttons in HD, as the player's controller has them: the game's button page (128 x 64: Start, Select,
// square, triangle, cross, circle; R1, R2, L1, L2, R3, L3; the sticks, the d-pad) drawn from a page four times larger
// with the same cells (and the d-pads the game writes with its font: dpads()), made from Kenney's Input Prompts (www.kenney.nl, CC0; scripts/sc3_buttons.py, bozo/buttons/),
// built into the program (sc3_buttons_art.cpp, written by scripts/sc3_buttons_embed.py). Each button at the same place on the controller as the
// PlayStation's: Xbox's A where the cross is, the Switch's B.
//
// Chosen in the settings window's Game tab (F2, kept in sc3.ini) or by SC3_BUTTONS: auto (the default: the first
// controller's kind, looked at again every second; PlayStation's when it is none of the three or there is none),
// playstation, xbox, switch, or game (the game's own page, the texture pack's copy with it).
#include "sc3_port.h"

#include "bozo/render/png_read.h"
#include "bozo/render/texture.h"

#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

extern const unsigned char sc3_buttons_playstation[], sc3_buttons_xbox[], sc3_buttons_switch[];
extern const unsigned long sc3_buttons_playstation_size, sc3_buttons_xbox_size, sc3_buttons_switch_size;
extern const unsigned char sc3_buttons_playstation_filled[], sc3_buttons_xbox_filled[];
extern const unsigned long sc3_buttons_playstation_filled_size, sc3_buttons_xbox_filled_size;
extern const unsigned char sc3_buttons_playstation_dpad[], sc3_buttons_xbox_dpad[], sc3_buttons_switch_dpad[];
extern const unsigned long sc3_buttons_playstation_dpad_size, sc3_buttons_xbox_dpad_size, sc3_buttons_switch_dpad_size;

namespace sc3::buttons
{
    namespace
    {
        using TexturePtr = std::shared_ptr<const bozo::render::Texture>;

        std::atomic<Kind (*)()> g_detect{nullptr};
        std::mutex g_mutex;
        TexturePtr g_pages[3], g_filledPages[2], g_dpads[3];
        bool g_tried[3] = {}, g_filledTried[2] = {}, g_dpadsTried[3] = {};
        std::atomic<bool> g_filled{false};

        Choice fromEnvironment()
        {
            std::string text;
            if (const char *env = std::getenv("SC3_BUTTONS"))
                for (const char *c = env; *c; ++c)
                    text += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
            if (text.empty() || text == "auto")
                return Choice::Auto;
            if (text == "game" || text == "off" || text == "0")
                return Choice::Game;
            if (text == "xbox")
                return Choice::Xbox;
            if (text == "switch" || text == "nintendo")
                return Choice::Switch;
            if (text != "playstation" && text != "ps")
                std::fprintf(stderr, "[sc3:buttons] SC3_BUTTONS=%s not known (auto, playstation, xbox, switch, game): PlayStation's\n", text.c_str());
            return Choice::PlayStation;
        }
        std::atomic<Choice> g_choice{fromEnvironment()};

        // A picture's texels as the port holds them (alpha 0x80 opaque), under a key of its own.
        TexturePtr decode(const unsigned char *data, unsigned long size, uint64_t key)
        {
            auto page = std::make_shared<bozo::render::Texture>();
            std::string error;
            if (!bozo::render::decodePng(data, size, page->width, page->height, page->rgba, &error))
            {
                std::fprintf(stderr, "[sc3:buttons] a button page could not be read: %s\n", error.c_str());
                return nullptr;
            }
            for (uint32_t &c : page->rgba)
                c = (c & 0x00FFFFFFu) | ((((c >> 24) * 128u + 127u) / 255u) << 24);
            page->key = key;
            page->version = 1;
            return page;
        }

        // The kind to draw now (Choice::Game: none). Under g_mutex.
        bool kindNow(Kind &kind)
        {
            const Choice how = g_choice.load(std::memory_order_relaxed);
            if (how == Choice::Game)
                return false;
            kind = how == Choice::Xbox ? Kind::Xbox : how == Choice::Switch ? Kind::Switch : Kind::PlayStation;
            if (how == Choice::Auto)
            {
                using Clock = std::chrono::steady_clock;
                static Kind seen = Kind::PlayStation;
                static bool looked = false;
                static Clock::time_point lastLook;
                const Clock::time_point now = Clock::now();
                if (Kind (*detect)() = g_detect.load(); detect && (!looked || now - lastLook >= std::chrono::seconds(1)))
                {
                    const Kind found = detect();
                    if (found != seen || !looked)
                        std::fprintf(stderr, "[sc3:buttons] %s buttons\n", found == Kind::Xbox ? "Xbox" : found == Kind::Switch ? "Switch" : "PlayStation");
                    seen = found;
                    looked = true;
                    lastLook = now;
                }
                kind = seen;
            }
            return true;
        }
    }

    void setDetector(Kind (*detect)()) { g_detect.store(detect); }

    Choice choice() { return g_choice.load(std::memory_order_relaxed); }
    bool filled() { return g_filled.load(std::memory_order_relaxed); }
    void setFilled(bool on) { g_filled.store(on, std::memory_order_relaxed); }
    void setChoice(Choice choice) { g_choice.store(choice, std::memory_order_relaxed); }

    std::shared_ptr<const bozo::render::Texture> page()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Kind kind = Kind::PlayStation;
        if (!kindNow(kind))
            return nullptr;
        const size_t at = static_cast<size_t>(kind);
        // Filled (PlayStation's and Xbox's): their face buttons in colour, the symbol cut out of them.
        if (g_filled.load(std::memory_order_relaxed) && kind != Kind::Switch)
        {
            if (!g_filledTried[at])
            {
                g_filledPages[at] = kind == Kind::Xbox ? decode(sc3_buttons_xbox_filled, sc3_buttons_xbox_filled_size, 0x5C3B077000000021ull)
                                                       : decode(sc3_buttons_playstation_filled, sc3_buttons_playstation_filled_size, 0x5C3B077000000020ull);
                g_filledTried[at] = true;
            }
            return g_filledPages[at];
        }
        if (!g_tried[at])
        {
            g_pages[at] = kind == Kind::Xbox     ? decode(sc3_buttons_xbox, sc3_buttons_xbox_size, 0x5C3B077000000001ull)
                          : kind == Kind::Switch ? decode(sc3_buttons_switch, sc3_buttons_switch_size, 0x5C3B077000000002ull)
                                                 : decode(sc3_buttons_playstation, sc3_buttons_playstation_size, 0x5C3B077000000000ull);
            g_tried[at] = true;
        }
        return g_pages[at];
    }

    std::shared_ptr<const bozo::render::Texture> dpads()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Kind kind = Kind::PlayStation;
        if (!kindNow(kind))
            return nullptr;
        const size_t at = static_cast<size_t>(kind);
        if (!g_dpadsTried[at])
        {
            g_dpads[at] = kind == Kind::Xbox     ? decode(sc3_buttons_xbox_dpad, sc3_buttons_xbox_dpad_size, 0x5C3B077000000011ull)
                          : kind == Kind::Switch ? decode(sc3_buttons_switch_dpad, sc3_buttons_switch_dpad_size, 0x5C3B077000000012ull)
                                                 : decode(sc3_buttons_playstation_dpad, sc3_buttons_playstation_dpad_size, 0x5C3B077000000010ull);
            g_dpadsTried[at] = true;
        }
        return g_dpads[at];
    }
}
