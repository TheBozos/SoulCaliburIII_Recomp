#include "sc3_draw.h"
#include "sc3_port.h"

#include "bozo/ee/dispatcher.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace sc3::rae
{
    void install(Registry &runtime); // sc3_rae.cpp
}

namespace
{
    void applySc3(sc3::Registry &runtime)
    {
        sc3::frame::install(runtime);
        sc3::clock::install(runtime);
        sc3::packet::install(runtime);
        sc3::ot::install(runtime);
        sc3::twoD::install(runtime);
        sc3::meshes::install(runtime);
        sc3::textures::install(runtime);
        sc3::vu0::install(runtime);
        sc3::movies::install(runtime);
        sc3::audio::install(runtime);
        sc3::cheats::install(runtime);
        sc3::tutorial::install(runtime);
        sc3::rae::install(runtime);
    }
}

void sc3::applyLanguage(PS2Runtime *runtime)
{
    static const struct
    {
        const char *code;
        uint32_t osd;
    } kLanguages[] = {{"en", 1u}, {"fr", 2u}, {"es", 3u}, {"de", 4u}, {"it", 5u}};
    const std::string chosen = options::language();
    const char *wanted = chosen.c_str();
    if (*wanted == '\0')
        return;
    for (const auto &language : kLanguages)
        if (std::strcmp(wanted, language.code) == 0)
        {
            uint32_t &osd = bozo::port::dispatcher(runtime).osdConfig;
            osd = (osd & ~(0x1Fu << 16)) | (language.osd << 16);
            return;
        }
    std::fprintf(stderr, "[sc3] language %s: not en, fr, de, es or it; the console's language stays\n", wanted);
}

// The console's screen type, bits 1-2 of its configuration (sceScfGetAspect: 0 4:3, 2 16:9). The game takes its 16:9 setting
// from it at boot, until a save is loaded.
void sc3::applyAspect(PS2Runtime *runtime)
{
    uint32_t &osd = bozo::port::dispatcher(runtime).osdConfig;
    osd = (osd & ~(3u << 1)) | ((options::wideStart() ? 2u : 0u) << 1);
}

void sc3::statsLine(const char *format, ...)
{
    static const bool enabled = [] { const char *v = std::getenv("SC3_STATS"); return v != nullptr && *v != '\0' && *v != '0'; }();
    if (!enabled)
        return;
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
}

void sc3::shutdown()
{
    movies::shutdown();
    ot::shutdown();
    draw::releaseKeyed();
    twoD::shutdown();
    meshes::shutdown();
    textures::shutdown();
}

BOZO_PORT(sc3::region::kTitle, sc3::region::kBootElf, sc3::kEntry, &applySc3)
