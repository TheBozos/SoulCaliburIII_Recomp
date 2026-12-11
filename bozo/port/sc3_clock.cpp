// The game's two time sources on the EE clock, no timer behind them: the lines (a free count of horizontal blanks, what
// the frame budget and the vblank handler read) and the frame clock (a count of 512 cycles the main loop restarts each
// frame). recomp/sc3_patches.txt turns the main loop's register accesses into calls of these.
#include "sc3_port.h"

#include "bozo/app/precise_sleep.h"
#include "bozo/ee/kernel.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace sc3::clock
{
    uint32_t lines(PS2Runtime *runtime, R5900Context *ctx);

    namespace
    {
        constexpr uint32_t kCountMask = 0xFFFFu;
        constexpr uint64_t kFrameClockTick = 512u;

        uint32_t g_lastLines = ~0u;
        uint32_t g_lastCount = ~0u;
        uint32_t g_clockStart = 0u;
        uint64_t g_clockBase = 0u;

        using Steady = std::chrono::steady_clock;
        uint64_t g_anchorCycle = 0;
        Steady::time_point g_anchorTime{};
        bool g_anchored = false;

        // A poll that finds the count where it was charges the EE the time the count needs to move (a line, a tick):
        // a loop waiting on it then gets out. Charged alone, in real time, such a loop ran through its wait at once: the
        // ending of a Tales of Souls (a scene at 30 pictures a second, waiting two fields for each) had the EE clock
        // running twice as fast as the host's for the whole scene, so the scene played twice too fast and the host
        // skipped about 0.9 s of its sound every second to keep up (FreeHost::frameSound). In real time the poll also
        // waits until the host's clock has caught up with the EE's since the frame began (anchor), as the console's loop
        // spent that time: a frame's own wait for its field is waited here rather than in the pacer (no frame takes
        // longer), and a wait of two fields takes two.
        void charge(PS2Runtime *runtime, R5900Context *ctx, uint64_t cycles)
        {
            bozo::port::accountCycles(runtime, ctx, cycles);
            // Not under the start-up loading screen: the screens it hides (the memory card's check) go as fast as the PC
            // goes, the Namco logo sooner (with the pacer off for them, this wait still held them to their real time, 6 s).
            if (!g_anchored || !bozo::port::realTime(runtime) || loading::active())
                return;
            const uint64_t ahead = std::min<uint64_t>(bozo::port::now(runtime) - g_anchorCycle, bozo::port::kEeClockHz);
            const auto due = g_anchorTime + std::chrono::nanoseconds(ahead * 1000000000ull / bozo::port::kEeClockHz);
            // A wait past a few fields is no poll's (a load charged on the clock): left to the host's own pacing.
            const auto limit = Steady::now() + std::chrono::milliseconds(100);
            bozo::app::sleepUntil(std::min(due, limit));
        }

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            uint32_t v;
            std::memcpy(&v, rdram + address, 4);
            return v;
        }

        uint32_t since(const uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t mark)
        {
            uint16_t from;
            std::memcpy(&from, rdram + word(rdram, addr::LineMarks) + mark, 2);
            const uint32_t count = lines(runtime, ctx);
            return count < from ? count + 0x10000u - from : count - from;
        }

        void linesCall(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            setReturnU32(ctx, lines(runtime, ctx));
            ctx->pc = getRegU32(ctx, 31);
        }

        void frameClock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t count = (g_clockStart + static_cast<uint32_t>((bozo::port::now(runtime) - g_clockBase) / kFrameClockTick)) & kCountMask;
            if (count == g_lastCount)
                charge(runtime, ctx, kFrameClockTick);
            g_lastCount = count;
            setReturnU32(ctx, word(rdram, addr::FrameClockHigh) | count);
            ctx->pc = getRegU32(ctx, 31);
        }

        void restart(PS2Runtime *runtime, uint32_t count)
        {
            g_clockStart = count & kCountMask;
            g_clockBase = bozo::port::now(runtime);
        }

        void frameClockRestart(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            restart(runtime, 0u);
            ctx->pc = getRegU32(ctx, 31);
        }

        void frameClockSet(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            restart(runtime, getRegU32(ctx, 5));
            ctx->pc = getRegU32(ctx, 31);
        }

        void linesSinceMark(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            setReturnU32(ctx, since(rdram, ctx, runtime, 0x104u));
            ctx->pc = getRegU32(ctx, 31);
        }
    }

    uint32_t lines(PS2Runtime *runtime, R5900Context *ctx)
    {
        const uint64_t line = bozo::port::kernel(runtime).hblank();
        const uint32_t count = static_cast<uint32_t>(bozo::port::now(runtime) / line) & kCountMask;
        if (count == g_lastLines)
            charge(runtime, ctx, line);
        g_lastLines = count;
        return count;
    }

    void anchor(PS2Runtime *runtime)
    {
        // On the EE clock's schedule: a frame that ended within a field of when its EE time was due (its field's wait, then
        // the rest of its work) is anchored at that due time, not at now. Anchored at now, the work after each frame's
        // wait (0.1 to 0.3 ms) was added to every frame: 16.8 to 17 ms a frame in a fight, 59 frames a second where the
        // field asks 59.94, a picture shown twice one to four times a second. Late by more (a load), or early: from now.
        const auto now = Steady::now();
        const uint64_t cycles = bozo::port::now(runtime);
        Steady::time_point at = now;
        if (g_anchored && cycles >= g_anchorCycle && cycles - g_anchorCycle < bozo::port::kEeClockHz)
        {
            const auto due = g_anchorTime + std::chrono::nanoseconds((cycles - g_anchorCycle) * 1000000000ull / bozo::port::kEeClockHz);
            // Late by up to a field: still on the schedule (the next frames' waits shorter, the time made up). Reset at
            // 2 ms instead, the frames a little late (1 in 100 at 19 to 20 ms) each lost what they were late by: 59.45
            // frames a second in a fight, the sound's queue drained (underruns).
            const auto field = std::chrono::nanoseconds(static_cast<int64_t>(fieldSeconds(runtime) * 1e9));
            if (now >= due && now - due < field)
                at = due;
        }
        g_anchorCycle = cycles;
        g_anchorTime = at;
        g_anchored = true;
    }

    void stateLoaded() { g_anchored = false; }

    uint64_t fieldCycles(PS2Runtime *runtime)
    {
        return bozo::port::kernel(runtime).field();
    }

    double fieldSeconds(PS2Runtime *runtime)
    {
        const uint64_t field = fieldCycles(runtime);
        // NTSC's field stays the exact 1001/60000 s the movie clocks counted: an NTSC run's movies and sound are unchanged.
        return field == kNtscFieldCycles ? 1001.0 / 60000.0 : static_cast<double>(field) / static_cast<double>(bozo::port::kEeClockHz);
    }

    uint32_t linesSinceVblank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        return since(rdram, ctx, runtime, 0x100u);
    }

    void state(bozo::state::Archive &a) { bozo::state::fields(a, g_lastLines, g_lastCount, g_clockStart, g_clockBase); }

    void install(Registry &runtime)
    {
        runtime.registerFunction(addr::Lines, &linesCall);
        runtime.registerFunction(addr::FrameClock, &frameClock);
        runtime.registerFunction(addr::FrameClockRestart, &frameClockRestart);
        runtime.registerFunction(addr::FrameClockSet, &frameClockSet);
        runtime.registerFunction(addr::LinesSinceMark, &linesSinceMark);
    }
}
