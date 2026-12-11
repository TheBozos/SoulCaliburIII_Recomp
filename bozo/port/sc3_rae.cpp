// R-AE (Resurrected Arcade Edition v0.2): two routines the mod put in .rodata, where the recompiler makes no code (it
// takes the executable sections only). The game jumps to them from two patched spots, which had no code to go to
// (FAULT: jump to 0x5B2000, at the end of a Tales of Souls fight among others). They are made here as overrides.
//
// Both turn the mod's added fighters' numbers into a slot (0x30 -> 9, 0x44 -> 10, 0x51 -> 16, any other kept) and
// store it at +0x1C8 of the fighter's structure, then go back where the original code went:
//   0x19108C j 0x5B2000 (was jal 0x1A5F98): v1, s0; then jal 0x1A5F98 and back to 0x191094.
//   0x2E33D8 j 0x5B2080: v0, s1; then back to 0x2E35B0.
//
// And a guard over the PAL code R-AE runs: Astaroth's 8th costume (an R-AE addition) brought the game down at the
// character select (setMotion below).
#include "sc3_port.h"

#include <cstdio>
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

        // Astaroth's 8th costume brings the game down at the character select (seen twice: 0x1B4460 writing at
        // 0xFFFD3EC4). 0x1B4460 (a0: a fighter, a1: a motion slot, read signed from the fighter, a2: the motion, its bank
        // in the top 4 bits) sets the slot at a0 + a1 * 0xB0 + 0x1740 from the bank's table at a0 + bank * 4 + 0x403C:
        // with that costume a1 or a0 is out of the fighter, the slot out of the memory. Such a call is left out (the slot
        // set nowhere: on the PS2 the write goes to no memory either), told a few times; any other goes to the PAL's own
        // code, untouched.
        constexpr uint32_t kSetMotion = 0x001B4460u;

        RecompiledFunction setMotionOriginal()
        {
            static const RecompiledFunction original = []() -> RecompiledFunction
            {
                for (size_t i = 0; i < sc3_function_count; ++i)
                    if (sc3_function_table[i].address == kSetMotion)
                        return sc3_function_table[i].function;
                return nullptr;
            }();
            return original;
        }

        void setMotion(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            const uint32_t fighter = getRegU32(ctx, 4), motion = getRegU32(ctx, 6);
            const int32_t slot = static_cast<int32_t>(getRegU32(ctx, 5));
            const uint32_t at = fighter + static_cast<uint32_t>(slot) * 0xB0u + 0x1740u;
            const uint32_t table = fighter + ((motion & 0xF000u) >> 10) + 0x403Cu;
            constexpr uint32_t kRam = 0x02000000u;
            if ((at & 0x1FFFFFFFu) >= kRam || (table & 0x1FFFFFFFu) >= kRam || slot < 0)
            {
                static int told = 0;
                if (told < 8)
                {
                    ++told;
                    std::fprintf(stderr, "[sc3:rae] 0x1B4460 left out (would write at %#x): fighter %#x slot %d motion %#x, from %#x\n",
                                 at, fighter, slot, motion, getRegU32(ctx, 31));
                }
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            setMotionOriginal()(rdram, ctx, runtime);
        }
    }

    void install(Registry &runtime)
    {
#ifdef SC3_RAE
        runtime.registerFunction(0x5B2000u, &fighterSlotA);
        runtime.registerFunction(0x5B2080u, &fighterSlotB);
        runtime.registerFunction(0x1B4460u, &setMotion);
#else
        (void)runtime;
#endif
    }
}
