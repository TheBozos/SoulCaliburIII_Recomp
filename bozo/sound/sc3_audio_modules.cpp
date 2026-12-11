#include "sc3_audio.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>
#include <vector>

namespace sc3::audio
{
    namespace
    {
        constexpr uint32_t kHeapStart = 0x00028000u;
        constexpr uint32_t kNuSoundDelay = 0x00021510u;

        std::unique_ptr<bozo::native::irx::CompiledLibraries> g_host;
        int32_t g_otherModules = 0;

        // The announcer's clips (Round 1, Fight, Perfect...: PS2 ADPCM the game keeps in the top of its memory from boot
        // and sends to the IOP each time one is said). In the port the character select's victory lines (their French
        // text, 7 KB) land over part of them: the Perfect's clip came out as text read as sound, a loud beep for about
        // a second and a half; on the PS2 (PCSX2) the two do not meet. The top of memory as it is when the boot is over
        // (the first frame out of scene 0x1) is kept, and a transfer from there that is no longer sound (a block whose
        // header is not ADPCM's, and it starts as text: other transfers from there, the music's stream buffers, change as
        // they play and are not text) while the copy is ADPCM, is sent from the copy.
        constexpr uint32_t kKeptFrom = 0x01800000u, kKeptTo = 0x02000000u;
        const uint8_t *g_rdram = nullptr;
        std::vector<uint8_t> g_kept;

        // PS2 ADPCM: each 16-byte block's header, shift 0..12, filter 0..4, flags 0..7.
        bool isAdpcm(const uint8_t *data, uint32_t bytes)
        {
            for (uint32_t at = 0; at + 16u <= bytes; at += 16u)
                if ((data[at] & 0x0Fu) > 12u || (data[at] >> 4) > 4u || data[at + 1] > 7u)
                    return false;
            return true;
        }

        // Text (the victory lines, Latin-1): its first 256 bytes nine in ten letters, accented letters, spaces, punctuation or
        // line breaks (a string's end, a zero, not counted: silence is zeros too).
        bool isText(const uint8_t *data, uint32_t bytes)
        {
            const uint32_t n = bytes < 256u ? bytes : 256u;
            uint32_t text = 0;
            for (uint32_t i = 0; i < n; ++i)
                text += data[i] == 0x0Au || (data[i] >= 0x20u && data[i] < 0x7Fu) || data[i] >= 0xC0u ? 1u : 0u;
            return n != 0u && text * 10u >= n * 9u;
        }

        const uint8_t *sound(const uint8_t *data, uint32_t bytes)
        {
            if (g_rdram == nullptr || g_kept.empty() || data < g_rdram + kKeptFrom || data + bytes > g_rdram + kKeptTo)
                return data;
            const uint8_t *kept = g_kept.data() + (data - g_rdram - kKeptFrom);
            // Whatever overwrote it (the victory lines' text, or other data: with Rock the Perfect still beeped, what was
            // there not text): no longer sound while the copy is, and the copy not silence (zeros read as ADPCM too).
            if (isAdpcm(data, bytes) || !isAdpcm(kept, bytes) || std::all_of(kept, kept + bytes, [](uint8_t b) { return b == 0u; }))
                return data;
            static uint32_t told = 0;
            if (told++ < 32u)
                std::fprintf(stderr, "[sc3-audio] the clip at %#x (%u bytes) is no longer sound (%s): sent as it was after the boot\n",
                             static_cast<unsigned>(data - g_rdram), bytes, isText(data, bytes) ? "text" : "other data");
            return kept;
        }
    }

    void noteFrame(const uint8_t *rdram, uint32_t scene)
    {
        g_rdram = rdram;
        static uint32_t before = 0u;
        if (g_kept.empty() && before == 0x1u && scene != 0x1u)
            g_kept.assign(rdram + kKeptFrom, rdram + kKeptTo);
        before = scene;
    }

    std::string moduleName(const std::string &path)
    {
        const size_t slash = path.find_last_of("\\/:");
        std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
        name = name.substr(0, name.find(';'));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
        return name + ";1";
    }

    bozo::native::irx::CompiledLibraries &attach(bozo::libs::Libraries &libraries)
    {
        g_host = std::make_unique<bozo::native::irx::CompiledLibraries>(libraries, kHeapStart);
        std::vector<std::string> names;
        for (auto &image : images())
        {
            names.push_back(image.name);
            g_host->addImage(std::move(image));
        }
        g_host->bindNative(kNuSoundDelay, [](bozo::native::irx::Env &e)
                         {
                             e.cpu.gpr[2] = 1;
                             e.cpu.pc = e.cpu.gpr[31];
                         });
        auto *h = g_host.get();
        g_otherModules = 0;
        libraries.sif.moduleLoaderWithArguments = [h, names](const std::string &path, const std::vector<std::string> &arguments)
        {
            const std::string name = moduleName(path);
            if (std::find(names.begin(), names.end(), name) != names.end())
            {
                const int32_t id = h->startImage(name, arguments);
                std::printf("[sc3-audio] %s started natively: module %d\n", name.c_str(), id);
                return id;
            }
            return 0x1000 + ++g_otherModules;
        };
        libraries.sif.transfer = [h](uint32_t address, const uint8_t *data, uint32_t bytes) { h->writeBuffer(address, sound(data, bytes), bytes); };
        libraries.sif.allocateBuffer = [h](uint32_t bytes) { return h->allocateBuffer(bytes); };
        libraries.sif.freeBuffer = [h](uint32_t address) { return h->freeBuffer(address); };
        libraries.sif.resetProvider = [h] { h->reset(); };
        libraries.audioProvider = [h](uint64_t cycle) { return h->advanceTo(cycle); };
        return *g_host;
    }

    void state(bozo::state::Archive &a)
    {
        g_host->serialize(a);
        bozo::state::fields(a, g_otherModules);
    }

    std::string unsaveable() { return g_host ? g_host->unsaveable() : std::string(); }
}
