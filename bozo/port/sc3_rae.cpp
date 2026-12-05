// R-AE (Resurrected Arcade Edition v0.2): two routines the mod put in .rodata, where the recompiler makes no code (it
// takes the executable sections only). The game jumps to them from two patched spots, which had no code to go to
// (FAULT: jump to 0x5B2000, at the end of a Tales of Souls fight among others). They are made here as overrides.
//
// Both turn the mod's added fighters' numbers into a slot (0x30 -> 9, 0x44 -> 10, 0x51 -> 16, any other kept) and
// store it at +0x1C8 of the fighter's structure, then go back where the original code went:
//   0x19108C j 0x5B2000 (was jal 0x1A5F98): v1, s0; then jal 0x1A5F98 and back to 0x191094.
//   0x2E33D8 j 0x5B2080: v0, s1; then back to 0x2E35B0.
#include "sc3_port.h"

#include <cstring>

namespace sc3::rae
{
    namespace
    {
        constexpr uint32_t kRamMask = 0x01FFFFFFu;

        // The mod's mapping, with `at` left as its last compare leaves it.
        uint32_t slot(R5900Context *ctx, uint32_t number)
        {
            if (number == 0x30u)
            {
                setRegU32(ctx, 1, 0x30u);
                return 9u;
            }
            if (number == 0x44u)
            {
                setRegU32(ctx, 1, 0x44u);
                return 10u;
            }
            setRegU32(ctx, 1, 0x51u);
            return number == 0x51u ? 16u : number;
        }

        void store16(uint8_t *rdram, uint32_t address, uint32_t value)
        {
            const uint16_t half = static_cast<uint16_t>(value);
            std::memcpy(rdram + (address & kRamMask), &half, 2);
        }

        // 0x5B2000: the slot from v1 at s0+0x1C8, then the call the patch replaced (0x1A5F98), returning to 0x191094.
        void fighterSlotA(uint8_t *rdram, R5900Context *ctx, Runtime *)
        {
            const uint32_t v1 = slot(ctx, getRegU32(ctx, 3));
            setRegU32(ctx, 3, v1);
            store16(rdram, getRegU32(ctx, 16) + 0x1C8u, v1);
            setRegU32(ctx, 31, 0x191094u);
            ctx->pc = 0x1A5F98u;
        }

        // 0x5B2080: the slot from v0 at s1+0x1C8, back to 0x2E35B0.
        void fighterSlotB(uint8_t *rdram, R5900Context *ctx, Runtime *)
        {
            const uint32_t v0 = slot(ctx, getRegU32(ctx, 2));
            setRegU32(ctx, 2, v0);
            store16(rdram, getRegU32(ctx, 17) + 0x1C8u, v0);
            ctx->pc = 0x2E35B0u;
        }
    }

    void install(Registry &runtime)
    {
#ifdef SC3_RAE
        runtime.registerFunction(0x5B2000u, &fighterSlotA);
        runtime.registerFunction(0x5B2080u, &fighterSlotB);
#else
        (void)runtime;
#endif
    }
}
