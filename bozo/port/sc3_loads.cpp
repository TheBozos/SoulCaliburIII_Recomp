// What the game loads, told to the subsystems that find their data by where it was read from (ROOT.OLK's leaves): its first
// index request (0x150418: ROOT.OLK's sector), each sceCdRead, each memcpy of a model.
#include "sc3_draw.h"
#include "sc3_meshes.h"
#include "sc3_textures.h"

#include "bozo/ee/kernel.h"
#include "bozo/libs/cd.h"
#include "bozo/libs/libraries.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace sc3::loads
{
    namespace
    {
        void fileRequest(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            textures::noteRequest(ctx);
            meshes::noteRequest(ctx);
            twoD::noteRequest(rdram, ctx, runtime);
            fn::FileRequest(rdram, ctx, runtime);
        }

        // sceCdRead(lbn, sectors, buffer, mode) as BozoEngine's makes it (cd.cpp: the sectors copied, the callback queued),
        // with no drive time: 1, 0 when the disc cannot be read. The library charges a read its drive's time on the EE
        // clock at once (kSectorCycles a sector). Playing in real time, that leap is time the PC never spent: the frame's
        // sound of it is skipped (FreeHost::frameSound), and the music the game times on that clock jumps ahead. At
        // character select every fighter the cursor passes is a read of about 1 MB (200 ms of drive time): the music
        // ran about 2.5 times too fast while the cursor moved, and loads in menus and fights crackled the same way.
        // The read stays synchronous: unlike CdState::timedCompletion it is never left unfinished when the game moves on
        // (the cursor passing a fighter whose read was still running then lost that fighter's model).
        void readInstant(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            bozo::libs::Libraries &l = bozo::port::libraries(runtime);
            bozo::libs::CdState &cd = l.cd;
            const uint32_t lbn = getRegU32(ctx, 4), n = getRegU32(ctx, 5), to = getRegU32(ctx, 6) & 0x01FFFFFFu;
            bool ok = true;
            if (!cd.disc.isOpen())
            {
                std::string error;
                ok = !cd.imagePath.empty() && cd.disc.open(cd.imagePath, error);
            }
            const size_t bytes = static_cast<size_t>(n) * bozo::libs::kSectorBytes;
            std::vector<uint8_t> data(bytes);
            ok = ok && to + bytes <= 0x02000000u && cd.disc.read(lbn, n, data.data());
            if (ok)
                std::memcpy(rdram + to, data.data(), bytes);
            cd.error = ok ? 0 : -1;
            cd.readBytes = ok ? static_cast<uint32_t>(bytes) : 0u;
            cd.readEnd = bozo::port::now(runtime);
            if (ok && cd.callback && l.dispatcher())
            {
                bozo::ee::QueuedHandler h;
                h.kind = bozo::ee::kInvokeLibraryCall;
                h.pc = cd.callback;
                h.gp = cd.callbackGp;
                h.sp = cd.callbackStack;
                h.a[0] = 1; // SCECdFuncRead
                l.queueHandler(h, bozo::libs::Resume{});
            }
            setReturnS32(ctx, ok ? 1 : 0);
            ctx->pc = getRegU32(ctx, 31);
        }

        void cdRead(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            static const bool trace = std::getenv("SC3_TRACE_CD") != nullptr;
            if (trace)
                std::fprintf(stderr, "[sc3:cd] f%u %x %x %x\n", *reinterpret_cast<const uint32_t *>(rdram + addr::FrameNumber), getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6));
            const R5900Context arguments = *ctx;
            textures::noteReadBefore(rdram, ctx);
            meshes::noteReadBefore(rdram, ctx);
            twoD::noteReadBefore(rdram, ctx, runtime);
            loading::noteDiscRead();
            // In real time only: a headless or pinned run keeps the library's drive time (its checks against the reference).
            if (bozo::port::realTime(runtime))
                readInstant(rdram, ctx, runtime);
            else
                bozo::port::callLibrary(runtime, ctx, addr::CdRead);
            meshes::noteReadAfter(rdram, const_cast<R5900Context *>(&arguments));
            twoD::noteReadAfter(rdram, const_cast<R5900Context *>(&arguments), runtime);
        }

        void copy(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            textures::noteCopy(rdram, ctx);
            meshes::noteCopy(rdram, ctx);
            fn::Copy(rdram, ctx, runtime);
        }
    }

    void install(Registry &runtime)
    {
        runtime.registerFunction(addr::FileRequest, &fileRequest);
        runtime.registerFunction(addr::CdRead, &cdRead);
        runtime.registerFunction(addr::Copy, &copy);
    }
}
