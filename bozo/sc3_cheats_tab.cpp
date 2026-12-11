#include "sc3_settings.h"

#include "sc3_port.h"

#include "bozo/app/settings_tabs.h"

#include <imgui.h>

#include <cstdio>
#include <cstdlib>

namespace sc3::settings
{
    namespace
    {
        void launchValue(const char *variable)
        {
            const char *value = std::getenv(variable);
            if (value && *value)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(%s=%s at launch)", variable, value);
            }
        }

        void bySide(const char *label, const char *variable, uint32_t (*get)(), void (*set)(uint32_t))
        {
            ImGui::PushID(label);
            uint32_t sides = get();
            ImGui::TextUnformatted(label);
            for (uint32_t side = 0; side < cheats::kSides; ++side)
            {
                ImGui::SameLine(side == 0 ? 160.0f : 0.0f);
                bool on = sides >> side & 1u;
                char name[8];
                std::snprintf(name, sizeof(name), "%uP", side + 1);
                if (ImGui::Checkbox(name, &on))
                    sides = on ? sides | 1u << side : sides & ~(1u << side);
            }
            set(sides);
            launchValue(variable);
            ImGui::PopID();
        }

        void draw()
        {
            const bool fight = cheats::health(0) >= 0.0f;
            ImGui::TextDisabled(fight ? "In a fight scene (the attract mode's too): changes apply at once." : "They act in a fight scene. Not saved: off at each launch "
                                                                               "unless an SC3_ variable turns one on.");
            bool noAi = cheats::noAi();
            if (ImGui::Checkbox("The computer's fighters do nothing", &noAi))
                cheats::setNoAi(noAi);
            launchValue("SC3_NO_AI");
            ImGui::TextDisabled("Its pad held released: it stands, never attacks or guards.");
            ImGui::SeparatorText("By side");
            bySide("Infinite health", "SC3_INFINITE_HEALTH", &cheats::infiniteHealth, &cheats::setInfiniteHealth);
            bySide("One-hit KO", "SC3_ONE_HIT_KO", &cheats::oneHitKo, &cheats::setOneHitKo);
            bySide("Send back", "SC3_SEND_BACK", &cheats::sendBack, &cheats::setSendBack);
            ImGui::TextDisabled("Infinite health: the bar filled again after each hit (a blow that empties it at once still "
                                "ends the round). One-hit KO: the bar held at 1 of 240, the first hit ends the round. Send back: "
                                "that side cannot lose a round, a ring out of its own is counted as the opponent's and a hit it "
                                "takes knocks the opponent out.");
            if (fight)
                for (uint32_t side = 0; side < cheats::kSides; ++side)
                    ImGui::Text("%uP (%s): health %.0f of 240", side + 1, cheats::computerSide(side) ? "computer" : "pad",
                                cheats::health(side));
        }
    }

    void installCheats() { bozo::app::ui::registerTab("Cheats", &draw); }
}
