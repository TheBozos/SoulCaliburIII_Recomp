#include "sc3_settings.h"

#include "sc3_port.h"

#include "bozo/app/app.h"
#include "bozo/app/settings_tabs.h"

#include <imgui.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace sc3::settings
{
    namespace
    {
        struct Saved
        {
            bool deflicker = true;
            bool mipmaps = true;
            bool palDialog = false;
            bool wide2d = false;
            bool wideZoom = false;
            bool thxFilm = false;
            bool wideStart = true;
            bool modernStart = false;
            int buttons = 0; // buttons::Choice
            bool buttonsFilled = false;
        };
        Saved g_saved;
        std::string g_status;

        constexpr const char *kNoDeflicker = "SC3_NO_DEFLICKER";
        constexpr const char *kMipmaps = "SC3_MIPMAPS";
        constexpr const char *kPalDialog = "SC3_PAL_DIALOG";
        constexpr const char *kThxFilm = "SC3_THX_FILM";
        constexpr bool kEuropeanDisc = std::string_view(region::kBootElf) == "SCES_533.12";
        constexpr const char *kWide2d = "SC3_WIDE_2D";
        constexpr const char *kWideZoom = "SC3_WIDE_ZOOM";
        constexpr const char *kWideStart = "SC3_WIDE_START";
        constexpr const char *kModernStart = "SC3_MODERN_START";
        constexpr const char *kButtons = "SC3_BUTTONS";
        constexpr const char *kButtonNames[] = {"auto", "playstation", "xbox", "switch", "game"};

        std::filesystem::path configPath()
        {
            const std::filesystem::path folder = bozo::app::userDirectory();
            return folder.empty() ? std::filesystem::path() : folder / "sc3.ini";
        }

        const char *environment(const char *name)
        {
            const char *value = std::getenv(name);
            return value && *value ? value : nullptr;
        }

        std::string trim(const std::string &text)
        {
            const size_t first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
                return {};
            return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        }

        bool parseOnOff(const std::string &value, bool &on)
        {
            if (value == "on" || value == "1" || value == "true")
                on = true;
            else if (value == "off" || value == "0" || value == "false")
                on = false;
            else
                return false;
            return true;
        }

        void load()
        {
            const std::filesystem::path path = configPath();
            if (path.empty())
                return;
            std::ifstream file(path);
            std::string line;
            while (std::getline(file, line))
            {
                line = trim(line.substr(0, line.find('#')));
                const size_t equal = line.find('=');
                if (line.empty() || line.front() == '[' || equal == std::string::npos)
                    continue;
                const std::string name = trim(line.substr(0, equal)), value = trim(line.substr(equal + 1));
                if (name == "deflicker")
                    parseOnOff(value, g_saved.deflicker);
                else if (name == "mipmaps")
                    parseOnOff(value, g_saved.mipmaps);
                else if (name == "pal_dialog")
                    parseOnOff(value, g_saved.palDialog);
                else if (name == "wide_2d")
                    parseOnOff(value, g_saved.wide2d);
                else if (name == "wide_zoom")
                    parseOnOff(value, g_saved.wideZoom);
                else if (name == "thx_film")
                    parseOnOff(value, g_saved.thxFilm);
                else if (name == "wide_start")
                    parseOnOff(value, g_saved.wideStart);
                else if (name == "modern_start")
                    parseOnOff(value, g_saved.modernStart);
                else if (name == "buttons_filled")
                    parseOnOff(value, g_saved.buttonsFilled);
                else if (name == "buttons")
                {
                    for (int i = 0; i < 5; ++i)
                        if (value == kButtonNames[i])
                            g_saved.buttons = i;
                }
            }
        }

        bool save()
        {
            const std::filesystem::path path = configPath();
            if (path.empty())
                return false;
            std::ofstream file(path, std::ios::trunc);
            if (!file)
                return false;
            file << "# Soulcalibur III's own settings (the Game tab of the settings window, F2, writes this file; SC3_NO_DEFLICKER,\n"
                    "# SC3_MIPMAPS, SC3_PAL_DIALOG, SC3_THX_FILM, SC3_WIDE_START, SC3_WIDE_2D, SC3_WIDE_ZOOM and SC3_MODERN_START\n"
                    "# override it). deflicker: on (the PS2's anti-flicker filter, each line blurred over three as for a TV) or off (a\n"
                    "# sharper picture). mipmaps: on (stage textures sampled with the game's own mip levels) or off (level 0 only).\n"
                    "# pal_dialog, the European disc only: on (its PAL50 / PAL60 question at boot) or off (PAL60 without asking).\n"
                    "# thx_film: on (the THX film after the logos at start-up) or off (left out). wide_start: on (the game's 16:9\n"
                    "# setting until a save is loaded) or off (its 4:3). wide_2d: on (the 2D at its own proportions in 16:9) or off\n"
                    "# (stretched). wide_zoom: on (the fights' 3D zoomed 1.1 in 16:9) or off.\n"
                    "# modern_start: on (with a save, the memory card's screens hidden under a loading screen) or off (the game's own).\n"
                    "# buttons (SC3_BUTTONS overrides it): auto (the first controller's kind), playstation, xbox, switch or game (the\n"
                    "# game's own). buttons_filled: on (PlayStation's and Xbox's face buttons in colour, the symbol cut out) or off\n"
                    "# (dark, the symbol in colour).\n"
                    "\n[sc3]\n"
                 << "deflicker = " << (g_saved.deflicker ? "on" : "off") << "\n"
                 << "mipmaps = " << (g_saved.mipmaps ? "on" : "off") << "\n"
                 << "pal_dialog = " << (g_saved.palDialog ? "on" : "off") << "\n"
                 << "thx_film = " << (g_saved.thxFilm ? "on" : "off") << "\n"
                 << "wide_start = " << (g_saved.wideStart ? "on" : "off") << "\n"
                 << "wide_2d = " << (g_saved.wide2d ? "on" : "off") << "\n"
                 << "wide_zoom = " << (g_saved.wideZoom ? "on" : "off") << "\n"
                 << "modern_start = " << (g_saved.modernStart ? "on" : "off") << "\n"
                 << "buttons = " << kButtonNames[g_saved.buttons] << "\n"
                 << "buttons_filled = " << (g_saved.buttonsFilled ? "on" : "off") << "\n";
            return static_cast<bool>(file);
        }

        void saved()
        {
            const std::string path = configPath().string();
            g_status = save() ? "saved to " + path : "could not write " + path;
        }

        void launchValue(const char *variable)
        {
            if (const char *value = environment(variable))
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(%s=%s at launch)", variable, value);
            }
        }

        void help(const char *text)
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", text);
            ImGui::PopTextWrapPos();
        }

        void option(const char *label, const char *variable, bool (*get)(), void (*set)(bool), bool Saved::*field, const char *text)
        {
            bool on = get();
            if (ImGui::Checkbox(label, &on))
            {
                set(on);
                g_saved.*field = on;
                saved();
            }
            launchValue(variable);
            help(text);
        }

        void draw()
        {
            ImGui::SeparatorText("Picture");
            option("Anti-flicker filter", kNoDeflicker, &options::deflicker, &options::setDeflicker, &Saved::deflicker,
                   "The PS2's blur of each line over three, made for a TV (applies at once). Off: a sharper picture.");
            option("Mip levels", kMipmaps, &options::mipmaps, &options::setMipmaps, &Saved::mipmaps,
                   "Stage textures sampled with the game's own smaller copies in the distance (applies at once). Off: level 0 only.");
            ImGui::SeparatorText("16:9");
            option("Start in 16:9", kWideStart, &options::wideStart, &options::setWideStart, &Saved::wideStart,
                   "The game's 16:9 setting from boot until a save is loaded, a save's own setting winning (applies at the next "
                   "boot). Off: the game starts in 4:3, as on a 4:3 console.");
            {
                bool on = twoD::wide2d() > 0.0f;
                if (ImGui::Checkbox("2D at its own proportions", &on))
                {
                    twoD::setWide2d(on ? 1.0f : 0.0f);
                    g_saved.wide2d = on;
                    saved();
                }
                launchValue(kWide2d);
                help("With the game's 16:9 setting, the menus, the HUD and the buttons drawn at their own shape instead of stretched "
                     "(applies at once).");
                bool zoom = twoD::wideZoom() > 1.0f;
                if (ImGui::Checkbox("Fight zoom", &zoom))
                {
                    twoD::setWideZoomOn(zoom);
                    g_saved.wideZoom = zoom;
                    saved();
                }
                launchValue(kWideZoom);
                help("With the game's 16:9 setting, the fights' 3D zoomed in a little (1.1), the fighters brought back towards "
                     "the sides (applies at once).");
            }
            ImGui::SeparatorText("Controller");
            {
                const char *names[] = {"Auto (the controller plugged in)", "PlayStation", "Xbox", "Nintendo Switch", "The game's own"};
                int choice = static_cast<int>(buttons::choice());
                if (ImGui::Combo("Buttons on screen", &choice, names, 5))
                {
                    buttons::setChoice(static_cast<buttons::Choice>(choice));
                    g_saved.buttons = choice;
                    saved();
                }
                launchValue(kButtons);
                help("The buttons the game shows, in HD (applies at once). Auto: the first controller's kind, PlayStation's "
                     "when it is none of the three.");
                bool filledButtons = buttons::filled();
                if (ImGui::Checkbox("Coloured buttons", &filledButtons))
                {
                    buttons::setFilled(filledButtons);
                    g_saved.buttonsFilled = filledButtons;
                    saved();
                }
                help("PlayStation's and Xbox's face buttons filled with their colour, the symbol cut out of them. Off: dark "
                     "buttons, the symbol in colour, as on the controllers.");
            }
            ImGui::SeparatorText("Boot");
            if (kEuropeanDisc)
                option("PAL50 / PAL60 question", kPalDialog, &options::palDialog, &options::setPalDialog, &Saved::palDialog,
                       "The disc's question at boot, 50 or 60 Hz, made for a TV that could not show 60 (applies at the next "
                       "boot). Off: the game starts in PAL60 without asking.");
            option("THX film", kThxFilm, &options::thxFilm, &options::setThxFilm, &Saved::thxFilm,
                   "The THX Certified Game film after the logos at start-up (applies the next time it would play). Off: "
                   "the game goes on without it.");
            option("Modern start-up", kModernStart, &options::modernStart, &options::setModernStart, &Saved::modernStart,
                   "With a save on the card, its checks hidden under a loading screen, the logos skipped at a press (applies at "
                   "the next launch). Off: the game's own start-up.");
            if (!g_status.empty())
                ImGui::TextDisabled("%s", g_status.c_str());
        }
    }

    void install()
    {
        load();
        if (!environment(kNoDeflicker))
            options::setDeflicker(g_saved.deflicker);
        if (!environment(kMipmaps))
            options::setMipmaps(g_saved.mipmaps);
        if (!environment(kPalDialog))
            options::setPalDialog(g_saved.palDialog);
        if (!environment(kWide2d))
            twoD::setWide2d(g_saved.wide2d ? 1.0f : 0.0f);
        if (!environment(kWideZoom))
            twoD::setWideZoomOn(g_saved.wideZoom);
        if (!environment(kThxFilm))
            options::setThxFilm(g_saved.thxFilm);
        if (!environment(kWideStart))
            options::setWideStart(g_saved.wideStart);
        if (!environment(kModernStart))
            options::setModernStart(g_saved.modernStart);
        if (!environment(kButtons))
            buttons::setChoice(static_cast<buttons::Choice>(g_saved.buttons));
        buttons::setFilled(g_saved.buttonsFilled);
        bozo::app::ui::registerTab("Game", &draw);
    }
}
