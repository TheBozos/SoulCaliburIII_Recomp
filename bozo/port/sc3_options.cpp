// The options the player sets: the PS2's anti-flicker filter on the display copy and the stage materials' mip levels, both
// on as the console draws them, the European disc's PAL50 / PAL60 question at boot, off (PAL60), and the THX film at
// start-up, off, the game's 16:9 setting before a save is loaded, on, and the start-up loading screen, off. Read on the
// game's thread, set from the settings window's.
#include "sc3_port.h"

#include <atomic>
#include <cstdlib>

namespace sc3::options
{
    namespace
    {
        std::atomic<bool> g_deflicker = []
        {
            const char *setting = std::getenv("SC3_NO_DEFLICKER");
            return !(setting && *setting != '\0' && *setting != '0');
        }();
        std::atomic<bool> g_mipmaps = []
        {
            const char *setting = std::getenv("SC3_MIPMAPS");
            return !(setting && *setting == '0');
        }();
        std::atomic<bool> g_palDialog = []
        {
            const char *setting = std::getenv("SC3_PAL_DIALOG");
            return setting && *setting != '\0' && *setting != '0';
        }();
        std::atomic<bool> g_thxFilm = []
        {
            const char *setting = std::getenv("SC3_THX_FILM");
            return setting && *setting != '\0' && *setting != '0';
        }();
        std::atomic<bool> g_wideStart = []
        {
            const char *setting = std::getenv("SC3_WIDE_START");
            return !(setting && *setting == '0');
        }();
        std::atomic<bool> g_modernStart = []
        {
            const char *setting = std::getenv("SC3_MODERN_START");
            return setting && *setting != '\0' && *setting != '0';
        }();
        // Quick saves (R-AE builds): off by default, the memory card's messages as the game has them.
        std::atomic<bool> g_quickSaves = []
        {
            const char *setting = std::getenv("SC3_QUICK_SAVES");
            return setting && *setting != '\0' && *setting != '0';
        }();
    }

    bool deflicker() { return g_deflicker.load(std::memory_order_relaxed); }
    void setDeflicker(bool on) { g_deflicker.store(on, std::memory_order_relaxed); }
    bool mipmaps() { return g_mipmaps.load(std::memory_order_relaxed); }
    void setMipmaps(bool on) { g_mipmaps.store(on, std::memory_order_relaxed); }
    bool palDialog() { return g_palDialog.load(std::memory_order_relaxed); }
    void setPalDialog(bool on) { g_palDialog.store(on, std::memory_order_relaxed); }
    bool thxFilm() { return g_thxFilm.load(std::memory_order_relaxed); }
    void setThxFilm(bool on) { g_thxFilm.store(on, std::memory_order_relaxed); }
    bool wideStart() { return g_wideStart.load(std::memory_order_relaxed); }
    void setWideStart(bool on) { g_wideStart.store(on, std::memory_order_relaxed); }
    bool modernStart() { return g_modernStart.load(std::memory_order_relaxed); }
    void setModernStart(bool on) { g_modernStart.store(on, std::memory_order_relaxed); }
    bool quickSaves() { return g_quickSaves.load(std::memory_order_relaxed); }
    void setQuickSaves(bool on) { g_quickSaves.store(on, std::memory_order_relaxed); }
}
