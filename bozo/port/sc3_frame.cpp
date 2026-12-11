// A frame on BozoEngine with no GS: the kick 0x10F098 in C++ (the draws go to the renderer, the state the GS handler
// 0x10E658 leaves behind is written at once), the game's DMA driver answered at its own functions so no chain is ever
// linked or sent, and the frame ends in the main loop's Timer 3 wait.
#include "sc3_port.h"
#include "sc3_draw.h"

#include "bozo/app/frame_pacer.h"
#include "bozo/libs/libraries.h"
#include "bozo/ee/dispatcher.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace sc3::frame
{
    namespace
    {
        // Where recomp/sc3_patches.txt points the game's CSR FIELD reads: the kernel's unused pages, below the image.
        constexpr uint32_t kFieldWord = 0x000FFFF0u;
        // And the handler's read of the lines.
        constexpr uint32_t kVblankLinesWord = 0x000FFFF8u;
        // And the camera's zoom in 16:9 (recomp/sc3_patches.txt, carried to every release, scales the screen distance by it): 1 none.
        constexpr uint32_t kCameraZoomWord = 0x000FFFE8u;
        // Where recomp/pal/sc3_patches_extra.txt has the European disc's PAL50 / PAL60 question read the event it starts
        // on (one load from $zero reaches it): its first page, or its PAL60 choice.
        constexpr uint32_t kPalDialogEventWord = 0x00007FFCu;
        constexpr uint32_t kPalDialogAsk = 0u, kPalDialogPal60 = 5u;

        bool g_frameOpen = false;
        bozo::app::FramePacer g_pacer;
        uint64_t g_lastFrameEnd = 0;

        template <typename T>
        T get(const uint8_t *rdram, uint32_t address)
        {
            T v;
            std::memcpy(&v, rdram + address, sizeof(T));
            return v;
        }

        template <typename T>
        void put(uint8_t *rdram, uint32_t address, T v) { std::memcpy(rdram + address, &v, sizeof(T)); }

        void answered(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = getRegU32(ctx, 31); }

        void (*g_notice)(const std::string &) = nullptr;

        // The start-up logos cut short by any button. Namco's logo (scene 0x2, which also loads the game's data) and the
        // square logos after it (0x1D) are scenes whose task counts its frames at +0x40 and changes scene once the count
        // reaches its end (0x78 for 0x2, once its loads are done; 0xB5 for 0x1D). A press sets the count to its end, in the
        // scene and in the logos after it: the game fades out as it would, to the intro film (the THX film between them is
        // left out by default, sc3_movies.cpp).
        struct LogoScene
        {
            uint32_t scene, last;
        };
        // And the two screens between them and the intro film: 0x32 (a wait, its end read from the game's settings) and 0x31
        // (a screen of text, 0xF0 frames).
        constexpr LogoScene kLogoScenes[] = {{0x2u, 0x78u}, {0x1Du, 0xB5u}, {0x32u, 0x10000u}, {0x31u, 0xF0u}};

        struct SceneCalls
        {
            uint32_t init, update, end;
        };
        constexpr uint32_t kSceneTableSize = 42u * 16u;

        bool sceneCalls(const uint8_t *rdram, uint32_t scene, SceneCalls &calls)
        {
            for (uint32_t at = addr::SceneTable; at < addr::SceneTable + kSceneTableSize; at += 16u)
                if (get<uint32_t>(rdram, at) == scene)
                {
                    calls = {get<uint32_t>(rdram, at + 4u), get<uint32_t>(rdram, at + 8u), get<uint32_t>(rdram, at + 12u)};
                    return true;
                }
            return false;
        }

        // The scene's task: in the scratchpad or main memory, the one whose functions are the scene's (+0x10..+0x18). Not
        // the game's table of scenes, whose entry has the same three in a row: the count written there instead went into
        // the table.
        uint8_t *findTask(uint8_t *memory, uint32_t base, uint32_t size, const SceneCalls &calls)
        {
            for (uint32_t at = 0; at + 0x60u <= size; at += 4u)
                if (get<uint32_t>(memory, at + 0x14u) == calls.update && get<uint32_t>(memory, at + 0x10u) == calls.init &&
                    get<uint32_t>(memory, at + 0x18u) == calls.end &&
                    !(base + at + 0x60u > addr::SceneTable && base + at < addr::SceneTable + kSceneTableSize))
                    return memory + at;
            return nullptr;
        }

        // The Namco logo's loads (scene 0x2): its update steps its task's +0x5C through them, 0 to 8; at 8 they are done
        // and the logo can end (at its count's 0x78, or at a press). ~0: not in that scene, or its task not found (the
        // loading screen then goes by the disc's reads).
        uint32_t namcoStep(uint8_t *rdram, PS2Runtime *runtime)
        {
            static uint8_t *task = nullptr;
            static uint32_t lastSearch = 0;
            SceneCalls calls{};
            if (get<uint32_t>(rdram, addr::Scene) != 0x2u || !sceneCalls(rdram, 0x2u, calls))
            {
                task = nullptr;
                return ~0u;
            }
            if (task == nullptr || get<uint32_t>(task, 0x14u) != calls.update)
            {
                const uint32_t frame = get<uint32_t>(rdram, addr::FrameNumber);
                if (task == nullptr && frame - lastSearch < 8u)
                    return ~0u;
                lastSearch = frame;
                task = findTask(bozo::port::scratchpad(runtime), 0x70000000u, 0x4000u, calls);
                if (task == nullptr)
                    task = findTask(rdram, 0u, 0x2000000u, calls);
                if (task == nullptr)
                    return ~0u;
            }
            return get<uint32_t>(task, 0x5Cu);
        }

        // A skip's fades: the scene changer's fade (by SceneFadeStep each frame while SceneFade is set, -1 / frames out and
        // 1 / frames in: 60 frames from a logo) finished in one frame, so that a press goes on at once.
        void fadeAtOnce(uint8_t *rdram)
        {
            if (get<uint32_t>(rdram, addr::SceneFade) == 0u)
                return;
            const float step = get<float>(rdram, addr::SceneFadeStep);
            if (step < 0.0f && step > -1.0f)
                put<float>(rdram, addr::SceneFadeStep, -1.0f);
            else if (step > 0.0f && step < 1.0f)
                put<float>(rdram, addr::SceneFadeStep, 1.0f);
        }

        void skipLogos(uint8_t *rdram, PS2Runtime *runtime)
        {
            static bool before = true, skipping = false; // a button already down when the logos come does not count
            const uint32_t scene = get<uint32_t>(rdram, addr::Scene);
            const LogoScene *logo = nullptr;
            for (const LogoScene &l : kLogoScenes)
                if (l.scene == scene)
                    logo = &l;
            if (logo == nullptr)
            {
                before = true;
                if (scene != 0x1Eu) // the THX film between the logos and the screens after
                    skipping = false;
                else if (skipping && loading::enabled())
                    fadeAtOnce(rdram);
                loading::setCurtain(skipping);
                return;
            }
            bozo::libs::Libraries &libraries = bozo::port::libraries(runtime);
            if (libraries.pad.input == nullptr)
                return;
            bozo::libs::PadInputState state;
            libraries.pad.input->read(libraries.framesEnded, 0, state);
            const bool down = state.buttons != 0u;
            if (down && !before && !skipping)
            {
                skipping = true;
                std::fprintf(stderr, "[sc3:logos] button pressed in scene 0x%x: the logos cut short\n", scene);
                // A line over the game, so that the player does not press again: in the console's language (its
                // configuration's bits 16-20: 2 French), else English. The loading screen's spinner says it instead.
                const uint32_t language = (bozo::port::dispatcher(runtime).osdConfig >> 16) & 0x1Fu;
                if (g_notice != nullptr && !loading::enabled())
                    g_notice(language == 2u ? "Chargement en cours..." : "Loading...");
            }
            before = down;
            loading::setCurtain(skipping);
            if (!skipping)
                return;
            SceneCalls calls{};
            if (!sceneCalls(rdram, scene, calls))
                return;
            static uint8_t *task = nullptr;
            static uint32_t taskScene = ~0u;
            if (taskScene != scene || task == nullptr || get<uint32_t>(task, 0x14u) != calls.update)
            {
                task = findTask(bozo::port::scratchpad(runtime), 0x70000000u, 0x4000u, calls);
                if (task == nullptr)
                    task = findTask(rdram, 0u, 0x2000000u, calls);
                if (task != nullptr)
                    std::fprintf(stderr, "[sc3:logos] scene 0x%x: its task at %s+0x%x, count %u\n", scene,
                                 task >= rdram && task < rdram + 0x2000000u ? "ram" : "scratchpad",
                                 static_cast<unsigned>(task >= rdram && task < rdram + 0x2000000u ? task - rdram : task - bozo::port::scratchpad(runtime)),
                                 get<uint32_t>(task, 0x40u));
                taskScene = scene;
                if (task == nullptr)
                {
                    std::fprintf(stderr, "[sc3:logos] scene 0x%x: its task not found\n", scene);
                    return;
                }
            }
            if (get<uint32_t>(task, 0x40u) < logo->last)
                put<uint32_t>(task, 0x40u, logo->last);
            if (loading::enabled())
                fadeAtOnce(rdram);
        }

        // The intermittent fault at 0x117808 (STATUS.md, not reproduced on demand): a file with no entries says who passed it.
        void fileUpload(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t file = getRegU32(ctx, 5);
            if (file >= 0x100000u && file < 0x2000000u && rdram[file + 5u] == 0u && rdram[file + 7u] == 0u)
                std::fprintf(stderr, "[sc3:frame] 0x1177E0 file 0x%x has no entries: index %u, packet 0x%x, ra 0x%x, frame %u, words %08x %08x %08x %08x\n", file,
                             getRegU32(ctx, 6), getRegU32(ctx, 4), getRegU32(ctx, 31), get<uint32_t>(rdram, addr::FrameNumber), get<uint32_t>(rdram, file),
                             get<uint32_t>(rdram, file + 4u), get<uint32_t>(rdram, file + 8u), get<uint32_t>(rdram, file + 12u));
            fn::FileUpload(rdram, ctx, runtime);
        }

        void noteField(uint8_t *rdram, PS2Runtime *runtime)
        {
            put<uint64_t>(rdram, kFieldWord, (bozo::port::vblankCount(runtime) & 1u) << 13);
        }

        void vblankHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            noteField(rdram, runtime);
            put<uint32_t>(rdram, kVblankLinesWord, clock::lines(runtime, ctx));
            put<float>(rdram, kCameraZoomWord, draw::cameraZoom());
            fn::VblankHandler(rdram, ctx, runtime);
        }

        void traceScene(const uint8_t *rdram)
        {
            static const bool on = std::getenv("SC3_TRACE_SCENE") != nullptr;
            static const std::vector<uint32_t> clocks = [] {
                std::vector<uint32_t> list;
                if (const char *text = std::getenv("SC3_TRACE_CLOCKS"))
                    for (const char *p = text; *p;)
                    {
                        char *end = nullptr;
                        list.push_back(static_cast<uint32_t>(std::strtoul(p, &end, 16)) & 0x1FFFFFCu);
                        p = *end ? end + 1 : end;
                    }
                return list;
            }();
            static std::vector<uint32_t> values(clocks.size(), 0u);
            static uint32_t last = 0xFFFFFFFFu;
            if (!on)
                return;
            const uint32_t frame = get<uint32_t>(rdram, addr::FrameNumber);
            if (get<uint32_t>(rdram, addr::Scene) != last)
            {
                last = get<uint32_t>(rdram, addr::Scene);
                std::fprintf(stderr, "[sc3:scene] frame %u scene 0x%x\n", frame, last);
            }
            for (size_t i = 0; i < clocks.size(); ++i)
            {
                const uint32_t v = get<uint32_t>(rdram, clocks[i]);
                if (v != 0u && (values[i] == 0u || v < values[i]))
                    std::fprintf(stderr, "[sc3:scene] frame %u clock 0x%x starts\n", frame, clocks[i]);
                values[i] = v;
            }
        }

        void (*g_frameSound)(const uint8_t *rdram, uint32_t scene) = nullptr;

        // The screen position setting (Options, display settings; PAL and R-AE: SCES-53312's addresses): a CRT's, the PC's
        // picture is never cut at its edges. Its values held at 0: the page's own (floats at 0x50D730, X and Y in half
        // lines, shown halved; the next two pairs are the interfaces' (top, bottom), left alone) and the display's
        // (0x46E8C8, twice). Its line of help in the game's own words saying so, in place of "Set the screen position." (the
        // display settings' texts, block 3 of the table at 0x4B7DC0, its lines 62 and 179; written in their own room, a
        // shorter line when the language's would not fit).
        void screenPosition(uint8_t *rdram)
        {
            if (addr::Scene != 0x004F3808u)
                return;
            for (const uint32_t at : {0x0050D730u, 0x0050D734u})
                if (get<uint32_t>(rdram, at) != 0u)
                    put<uint32_t>(rdram, at, 0u);
            for (const uint32_t at : {0x0046E8C8u, 0x0046E8CCu, 0x0046E9D8u, 0x0046E9DCu})
                if (get<int32_t>(rdram, at) != 0)
                    put<int32_t>(rdram, at, 0);
            const uint32_t block = get<uint32_t>(rdram, 0x004B7DCCu);
            if (block < 0x00100000u || block + 0x2000u > 0x02000000u || get<uint32_t>(rdram, block + 4u) != 252u)
                return;
            // The game's language (SC3_LANGUAGE, the European disc's), English when unset.
            static const std::string code = [] {
                const char *language = std::getenv("SC3_LANGUAGE");
                return std::string(language ? language : "");
            }();
            // Latin-1, as the game's texts.
            const char *full = code == "fr"   ? "D\xe9sactiv\xe9 sur PC (TV \xe0 tube)."
                               : code == "de" ? "Am PC deaktiviert (R\xf6hren-TV)."
                               : code == "es" ? "Desactivado en PC (TV CRT)."
                               : code == "it" ? "Disattivato su PC (TV CRT)."
                                              : "Disabled on PC (CRT TVs).";
            const char *brief = code == "fr" ? "Inactif sur PC." : code == "de" ? "Am PC aus." : code == "es" ? "Inactivo en PC."
                                : code == "it" ? "Inattivo su PC." : "Off on PC.";
            const uint32_t strings = block + 8u + 252u * 4u;
            for (const uint32_t index : {62u, 179u})
            {
                const uint32_t line = strings + get<uint32_t>(rdram, block + 8u + index * 4u);
                const uint32_t next = strings + get<uint32_t>(rdram, block + 8u + (index + 1u) * 4u);
                if (line >= next || next - line > 128u || next + 4u > 0x02000000u)
                    continue;
                const size_t room = next - line - 1u; // its letters, its 0 after
                const char *text = std::strlen(full) <= room ? full : std::strlen(brief) <= room ? brief : nullptr;
                if (text != nullptr && std::memcmp(rdram + line, text, std::strlen(text) + 1u) != 0)
                    std::memcpy(rdram + line, text, std::strlen(text) + 1u);
            }
        }

        void endOfFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            screenPosition(rdram);
            if (g_frameSound != nullptr)
                g_frameSound(rdram, get<uint32_t>(rdram, addr::Scene));
            traceScene(rdram);
            cheats::frame(rdram);
            skipLogos(rdram, runtime);
            loading::frame(get<uint32_t>(rdram, addr::Scene), loading::enabled() ? namcoStep(rdram, runtime) : ~0u, twoD::shownWide());
            movies::tick(runtime);
            const double field = clock::fieldSeconds(runtime);
            g_pacer.setCap(static_cast<uint32_t>(std::lround(1.0 / field)));
            // The screens under the start-up loading screen go as fast as the PC goes (sc3_loading.cpp).
            g_pacer.setPaced(bozo::port::realTime(runtime) && !loading::active());
            g_pacer.frameEnd();
            ot::holdStill();
            // The host fills a frame with no wait of its own (a movie's, in ADXM's sleep) up to an NTSC field; a PAL50 field
            // is longer, and the rest is charged here.
            const uint64_t fieldCycles = clock::fieldCycles(runtime), elapsed = bozo::port::now(runtime) - g_lastFrameEnd;
            if (fieldCycles > clock::kNtscFieldCycles && elapsed < fieldCycles)
                bozo::port::accountCycles(runtime, ctx, fieldCycles - elapsed);
            g_lastFrameEnd = bozo::port::now(runtime);
            bozo::port::frameEnd(runtime, ctx);
            clock::anchor(runtime);
            noteField(rdram, runtime);
        }

        // The rest of _InitSys is the kernel's and the timer library's, native. Its first call makes the two library locks
        // that guest code goes on using (0x5792F8, 0x5792FC: the stdio list at 0x42B358).
        void initSys(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t returnTo = getRegU32(ctx, 31);
            applyLanguage(runtime);
            applyAspect(runtime);
            put<uint32_t>(rdram, kPalDialogEventWord, options::palDialog() ? kPalDialogAsk : kPalDialogPal60);
            fn::InitSysRest(rdram, ctx, runtime);
            setReturnS32(ctx, 0);
            ctx->pc = returnTo;
        }

        void adxmVsyncSleep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t caller = *reinterpret_cast<uint32_t *>(rdram + (getRegU32(ctx, 29) & 0x1FFFFFFu));
            if (getRegU32(ctx, 31) == addr::AdxmVsyncSleepReturn && caller == addr::MovieFrameWaitReturn)
            {
                ot::presentAlone();
                endOfFrame(rdram, ctx, runtime);
                ctx->pc = addr::AdxmVsyncSleepReturn;
                return;
            }
            fn::AdxmVsyncSleep(rdram, ctx, runtime);
        }

        void gsDrainWait(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, 0);
            ctx->pc = getRegU32(ctx, 31);
        }

        void padSetCallback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            auto *current = reinterpret_cast<uint32_t *>(rdram + addr::PadCallback);
            setReturnU32(ctx, *current);
            *current = getRegU32(ctx, 4);
            ctx->pc = getRegU32(ctx, 31);
        }

        void fromScratchpad(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            packet::copyScratchpad(runtime, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6) & 0xFFFFu, false);
            ctx->pc = getRegU32(ctx, 31);
        }

        void toScratchpad(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            packet::copyScratchpad(runtime, getRegU32(ctx, 5), getRegU32(ctx, 4), getRegU32(ctx, 6) & 0xFFFFu, true);
            ctx->pc = getRegU32(ctx, 31);
        }

        void frameKick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const auto overBudget = [&](uint32_t limit, uint32_t used) {
                return get<uint32_t>(rdram, addr::FrameLists + limit) < get<uint32_t>(rdram, addr::Renderer + used);
            };
            const uint32_t counts = addr::Renderer + 0x80u + (get<uint32_t>(rdram, addr::Renderer + 0x38u) ^ 1u);
            const uint8_t signalsA = rdram[counts + 0x16u];
            const uint8_t signalsB = rdram[counts + 0x18u];
            g_frameOpen = true;
            if (overBudget(0x28u, 0x68u) || overBudget(0x2Cu, 0x6Cu) || overBudget(0x34u, 0x74u) || overBudget(0x30u, 0x70u) ||
                get<uint16_t>(rdram, addr::FrameLists + 0x3Eu) != 0u || rdram[addr::OverBudget] != 0u)
            {
                rdram[addr::FrameSkipped] = 1u;
                put<uint16_t>(rdram, addr::FrameLists + 0x3Eu, 0u);
                rdram[addr::Renderer + 0x93u] = signalsB;
                rdram[addr::FinishFlag] = 1u;
                rdram[addr::Renderer + 0x92u] = signalsA;
                put<uint32_t>(rdram, addr::KickedFrameNumber, 0u);
                put<uint16_t>(rdram, addr::Renderer + 0x82u, 1u);
                ot::dropFrame(rdram);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            rdram[addr::FrameSkipped] = 0u;
            put<uint32_t>(rdram, addr::KickedFrameNumber, get<uint32_t>(rdram, addr::FrameNumber));
            put<uint16_t>(rdram, addr::Renderer + 0x90u, 0u);
            ot::kick(rdram, ctx, runtime);
            rdram[addr::Renderer + 0x93u] = signalsB;
            rdram[addr::Renderer + 0x92u] = signalsA;
            rdram[addr::FinishFlag] = 1u;
            put<uint32_t>(rdram, addr::FinishCount, get<uint32_t>(rdram, addr::FinishCount) + 1u);
            put<uint16_t>(rdram, addr::Renderer + 0x82u, 1u);
            put<uint32_t>(rdram, addr::Signals, 0u);
            ctx->pc = getRegU32(ctx, 31);
        }

        void elapsedLines(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_frameOpen && getRegU32(ctx, 31) == addr::FrameEndReturn)
            {
                g_frameOpen = false;
                endOfFrame(rdram, ctx, runtime);
            }
            setReturnU32(ctx, clock::linesSinceVblank(rdram, ctx, runtime));
            ctx->pc = getRegU32(ctx, 31);
        }
    }

    void state(bozo::state::Archive &a) { bozo::state::fields(a, g_frameOpen, g_lastFrameEnd); }

    void install(Registry &runtime)
    {
        runtime.registerFunction(addr::InitSys, &initSys);
        runtime.registerFunction(addr::GsDrainWait, &gsDrainWait);
        runtime.registerFunction(addr::PadSetCallback, &padSetCallback);
        runtime.registerFunction(addr::GsExecStoreImage, &gsDrainWait);
        runtime.registerFunction(addr::FrameKick, &frameKick);
        runtime.registerFunction(addr::OtWalk, &answered);
        runtime.registerFunction(addr::OtWalkByGroup, &answered);
        runtime.registerFunction(addr::DmaInit, &answered);
        for (uint32_t address : addr::ChannelDriver)
            runtime.registerFunction(address, &answered);
        runtime.registerFunction(addr::FromScratchpad, &fromScratchpad);
        runtime.registerFunction(addr::FromScratchpadStop, &answered);
        runtime.registerFunction(addr::ToScratchpadWait, &answered);
        runtime.registerFunction(addr::ToScratchpad, &toScratchpad);
        runtime.registerFunction(addr::ElapsedLines, &elapsedLines);
        runtime.registerFunction(addr::SetDisplay, &answered);
        runtime.registerFunction(addr::SetDisplayFields, &answered);
        runtime.registerFunction(addr::VblankHandler, &vblankHandler);
        runtime.registerFunction(addr::FileUpload, &fileUpload);
        runtime.registerFunction(addr::AdxmVsyncSleep, &adxmVsyncSleep);
    }
}

namespace sc3
{
    void setNotice(void (*notice)(const std::string &text)) { frame::g_notice = notice; }
    void setFrameSound(void (*sound)(const uint8_t *rdram, uint32_t scene)) { frame::g_frameSound = sound; }
}
