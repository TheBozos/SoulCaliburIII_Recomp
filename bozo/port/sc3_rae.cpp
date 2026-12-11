// R-AE (Resurrected Arcade Edition v0.2): two routines the mod put in .rodata, where the recompiler makes no code (it
// takes the executable sections only). The game jumps to them from two patched spots, which had no code to go to
// (FAULT: jump to 0x5B2000, at the end of a Tales of Souls fight among others). They are made here as overrides.
//
// Both turn the mod's added fighters' numbers into a slot (0x30 -> 9, 0x44 -> 10, 0x51 -> 16, any other kept) and
// store it at +0x1C8 of the fighter's structure, then go back where the original code went:
//   0x19108C j 0x5B2000 (was jal 0x1A5F98): v1, s0; then jal 0x1A5F98 and back to 0x191094.
//   0x2E33D8 j 0x5B2080: v0, s1; then back to 0x2E35B0.
//
// And the quick saves (options::quickSaves, off by default): the memory card's messages that only tell held a frame,
// hidden (sc3_material.cpp) under a "Please wait" box (sc3_loading.cpp), their sounds not played.
#include "sc3_draw.h"
#include "sc3_port.h"

#include <algorithm>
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

        uint32_t load32(const uint8_t *rdram, uint32_t address)
        {
            uint32_t word = 0;
            std::memcpy(&word, rdram + (address & kRamMask), 4);
            return word;
        }

        void store32(uint8_t *rdram, uint32_t address, uint32_t value) { std::memcpy(rdram + (address & kRamMask), &value, 4); }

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

        RecompiledFunction originalOf(uint32_t address)
        {
            for (size_t i = 0; i < sc3_function_count; ++i)
                if (sc3_function_table[i].address == address)
                    return sc3_function_table[i].function;
            return nullptr;
        }

        // Quick saves (options::quickSaves), at the PAL code's addresses R-AE runs.
        // A memory card message that only tells (the texts' block 0) held as briefly as the game allows. Its state machine
        // (0x209C20, its object in s1) sets the object's timer (+0x64) as it puts a message up: 60 frames for checking,
        // loading, saving, formatting (the table at 0x50AF08), 120 for their ends (0x20A89C, 0x20AB24); the card itself
        // answers at once. The timer cut to a frame when the message's text is asked for from there (the text wrapper
        // 0x204B68 called from inside the state machine: its return address on the stack).
        void cardWait(uint8_t *rdram, R5900Context *ctx, uint32_t id)
        {
            constexpr uint32_t kTelling[] = {0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x1Au, 0x1Bu, 0x1Cu, 0x1Du, 0x45u, 0x46u};
            if (!options::quickSaves() || std::find(std::begin(kTelling), std::end(kTelling), id) == std::end(kTelling))
                return;
            const uint32_t sp = getRegU32(ctx, 29) & kRamMask;
            if (sp + 4u > 0x02000000u)
                return;
            const uint32_t caller = load32(rdram, sp);
            if (caller < 0x00209C20u || caller >= 0x0020AD00u)
                return;
            const uint32_t object = getRegU32(ctx, 17);
            if (object < 0x00100000u || object + 0x68u > 0x02000000u)
                return;
            const int32_t timer = static_cast<int32_t>(load32(rdram, object + 0x64u));
            if (timer > 1 && timer <= 120)
                store32(rdram, object + 0x64u, 1u);
        }

        // The texts by id (0x18CD48, an id: the block in its top byte, the line + 1 in its low ones): a memory card message
        // (block 0) told to the 2D (draw::cardMessage: one that only tells hidden) and held briefly (cardWait).
        // The screen position page (written at its opening, 0x36E6EC, and again as it changes, 0x36F0B4; its three kinds by
        // their title: 0x3000017 the screen position's, the interfaces' others) asks for its lines one after the other;
        // its last, START: DEFAULT (0x300001B), is given the help line instead (line 62, saying the setting is off on a
        // PC: sc3_frame.cpp's screenPosition holds its values at 0).
        constexpr uint32_t kTextById = 0x0018CD48u;
        constexpr uint32_t kPageTitleReturn[] = {0x0036E6F4u, 0x0036F0BCu}, kPageStartReturn[] = {0x0036E75Cu, 0x0036F120u};
        uint32_t g_pageTitle = 0;
        void textById(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            const uint32_t id = getRegU32(ctx, 4), returnTo = getRegU32(ctx, 31);
            if ((id >> 16) == 0u)
            {
                draw::cardMessage(id, returnTo);
                cardWait(rdram, ctx, id);
            }
            if (returnTo == kPageTitleReturn[0] || returnTo == kPageTitleReturn[1])
                g_pageTitle = id;
            else if ((returnTo == kPageStartReturn[0] || returnTo == kPageStartReturn[1]) && g_pageTitle == 0x03000017u && id == 0x0300001Bu)
                setRegU32(ctx, 4, 0x0300003Fu);
            static const RecompiledFunction original = originalOf(kTextById);
            original(rdram, ctx, runtime);
        }

        // The menus' sounds (0x2AF128, its id in a0): the memory card's access sound (0xE, from its state machine, 0x209C20
        // to 0x20AD00) and its closing click as a telling message ends (0xF, asked from these, after the card's 0x275800;
        // not the 0xF a question's answer plays, from 0x207EF0 and the like) not played: the message hidden, a click over
        // nothing.
        constexpr uint32_t kMenuSound = 0x002AF128u;
        void menuSound(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            const uint32_t returnTo = getRegU32(ctx, 31);
            constexpr uint32_t kCardClose[] = {0x00208190u, 0x00208650u, 0x002087E4u, 0x00208C90u, 0x002094B8u, 0x00209678u, 0x0020983Cu};
            const uint32_t sound = getRegU32(ctx, 4);
            const bool access = sound == 0xEu && returnTo >= 0x00209C20u && returnTo < 0x0020AD00u;
            const bool close = sound == 0xFu && std::find(std::begin(kCardClose), std::end(kCardClose), returnTo) != std::end(kCardClose);
            if (options::quickSaves() && (access || close))
            {
                setReturnS32(ctx, -1);
                ctx->pc = returnTo;
                return;
            }
            static const RecompiledFunction original = originalOf(kMenuSound);
            original(rdram, ctx, runtime);
        }
    }

    void install(Registry &runtime)
    {
#ifdef SC3_RAE
        runtime.registerFunction(0x5B2000u, &fighterSlotA);
        runtime.registerFunction(0x5B2080u, &fighterSlotB);
        runtime.registerFunction(0x18CD48u, &textById);
        runtime.registerFunction(0x2AF128u, &menuSound);
#else
        (void)runtime;
#endif
    }
}
