// SC3's texture pack at the game's per-part hooks: which upload lists the frame being built has CALLed, from the game's own
// command list, and where the game read them from ROOT.OLK. Nothing is uploaded: a part's draw takes its texture from here.
#include "sc3_draw.h"
#include "sc3_meshes.h"
#include "sc3_textures.h"
#include "sc3_texture_dump.h"

#include "bozo/render/texture_replace.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace sc3::textures
{
    namespace
    {
        constexpr uint32_t kModelCopyMin = 0x1000u;
        constexpr uint32_t kSector = 2048u;

        struct Group
        {
            const TextureKeys::Entry *entry = nullptr;
            uint32_t target = 0;
            uint32_t vifList = 0;
            TextureKeys::GameData game;
        };

        struct Read
        {
            uint32_t end = 0;
            uint64_t olk = 0;
        };

        std::optional<TextureKeys> g_packOwner{std::in_place};
        TextureKeys &g_pack = *g_packOwner;
        bool g_ready = false;
        uint8_t *g_rdram = nullptr;
        int64_t g_olkLbn = -1;
        uint32_t g_requestDest = 0, g_requestPos = 0;
        bool g_requestPending = false;
        std::map<uint32_t, Read> g_reads;
        std::vector<Group> g_building;
        uint64_t g_frames = 0;
        uint64_t g_calls = 0, g_packed = 0, g_inModels = 0;
        std::map<uint32_t, uint64_t> g_unknownCalls;

        void io(bozo::state::Archive &a, Read &read) { bozo::state::fields(a, read.end, read.olk); }

        uint32_t peek32(uint32_t address)
        {
            uint32_t value = 0;
            std::memcpy(&value, g_rdram + (address & 0x01FFFFFFu & ~3u), 4);
            return value;
        }

        // A target no read covers, in a model the mesh side found where the game put it (a copy of a loaded leaf's model,
        // made at character select and in creation: the mesh side binds those).
        const TextureKeys::Entry *entryInModel(uint32_t address, TextureKeys::GameData *game)
        {
            uint64_t olk = 0, leaf = 0;
            uint32_t lo = 0, hi = 0;
            if (!meshes::leafBytesAt(address, olk, lo, hi))
                return nullptr;
            const TextureKeys::Entry *entry = g_pack.entryAt(olk, &leaf);
            if (entry && game)
            {
                game->rdram = g_rdram;
                game->leaf = address - static_cast<uint32_t>(olk - leaf);
                game->lo = lo;
                game->hi = hi;
                game->frame = g_frames;
            }
            if (entry)
                ++g_inModels;
            return entry;
        }

        // The pack entry a texture CALL's target is: the ROOT.OLK bytes the game read where it sits, in a packed leaf.
        // `game` gets where the game holds that leaf: the reads around it that continue it in RDRAM and in ROOT.OLK.
        const TextureKeys::Entry *entryAt(uint32_t address, TextureKeys::GameData *game = nullptr)
        {
            auto read = g_reads.upper_bound(address);
            if (read == g_reads.begin() || address >= std::prev(read)->second.end)
                return entryInModel(address, game);
            --read;
            const uint64_t olk = read->second.olk + (address - read->first);
            uint64_t leaf = 0;
            const TextureKeys::Entry *entry = g_pack.entryAt(olk, &leaf);
            if (!entry)
                return entryInModel(address, game); // what was read there may have been overwritten since
            if (game)
            {
                game->rdram = g_rdram;
                game->leaf = address - static_cast<uint32_t>(olk - leaf);
                game->lo = read->first;
                game->hi = read->second.end;
                game->frame = g_frames;
                for (auto before = read; before != g_reads.begin();)
                {
                    const auto prev = std::prev(before);
                    if (prev->second.end != before->first || prev->second.olk + (before->first - prev->first) != before->second.olk)
                        break;
                    game->lo = prev->first;
                    before = prev;
                }
                for (auto after = std::next(read), last = read; after != g_reads.end(); last = after++)
                {
                    if (last->second.end != after->first || last->second.olk + (after->first - last->first) != after->second.olk)
                        break;
                    game->hi = after->second.end;
                }
            }
            return entry;
        }

        void noteRead(uint32_t buffer, uint32_t end, uint64_t olk)
        {
            auto it = g_reads.lower_bound(buffer);
            if (it != g_reads.begin() && std::prev(it)->second.end > buffer)
                --it;
            while (it != g_reads.end() && it->first < end)
                it = g_reads.erase(it);
            g_reads[buffer] = Read{end, olk};
        }

        uint32_t callTarget(R5900Context *ctx, uint32_t ra)
        {
            const uint32_t command = getRegU32(ctx, 20);
            if (ra == addr::TextureCall)
                return peek32(command - 8u);
            if (ra == addr::TextureCallOt)
                return peek32(command - 4u);
            const uint32_t table = peek32(command + 4u);
            const uint32_t frame = peek32(peek32(command + 8u));
            return peek32(table + static_cast<uint32_t>(fp::ps2FpuCvtWS(fp::flt(frame))) * 4u);
        }

        void noteCall(R5900Context *ctx, uint32_t ra)
        {
            const uint32_t target = callTarget(ctx, ra);
            Group group;
            group.target = target;
            group.vifList = ot::selectedVif(g_rdram);
            group.entry = entryAt(target, &group.game);
            g_building.push_back(group);
            ++g_calls;
            if (group.entry)
                ++g_packed;
            else
                ++g_unknownCalls[target];
        }

        // ---- a texture no pack key selects, read from the game's own upload list in RDRAM

        // An image transfer of a CALLed list: where it went in GS memory and its texels where the list has them in RDRAM.
        struct Transfer
        {
            uint32_t dbp = 0, dbw = 0, dpsm = 0, dsx = 0, dsy = 0, w = 0, h = 0;
            uint32_t address = 0, bytes = 0;
        };
        struct Uploads
        {
            uint64_t frame = ~0ull;
            std::vector<Transfer> transfers;
        };
        std::map<uint32_t, Uploads> g_uploads;
        struct FromRam
        {
            uint32_t crc = 0;
            uint64_t failed = ~0ull, seen = ~0ull;
            bool told = false;
            TexturePtr texture;
        };
        std::map<std::tuple<uint64_t, uint32_t, uint32_t>, FromRam> g_fromRam;

        uint32_t crc32(uint32_t crc, const uint8_t *data, size_t size)
        {
            crc = ~crc;
            for (size_t i = 0; i < size; ++i)
            {
                crc ^= data[i];
                for (int k = 0; k < 8; ++k)
                    crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
            }
            return ~crc;
        }

        bool inRam(uint32_t address, uint32_t bytes) { return (address & 0xF0000000u) == 0u && (address & 0x01FFFFFFu) + bytes <= 0x02000000u; }

        // The list's image transfers, its GIF data followed as the DMA channel sends it from `start` (CALLed: its RET with
        // nothing on the stack ends it; CNT, REF, NEXT, CALL, RET, END as the channel). Read once a frame, nothing copied.
        const Uploads &uploadsAt(uint32_t start)
        {
            Uploads &u = g_uploads[start];
            if (u.frame == g_frames)
                return u;
            u.frame = g_frames;
            u.transfers.clear();
            // The GIF data's pieces in RDRAM, in order.
            struct Piece
            {
                uint32_t address, bytes;
            };
            std::vector<Piece> pieces;
            const auto take = [&](uint32_t address, uint32_t qwc)
            {
                if (!inRam(address, qwc * 16u))
                    return false;
                if (qwc)
                    pieces.push_back({address & 0x01FFFFF0u, qwc * 16u});
                return true;
            };
            uint32_t q = start & 0x01FFFFF0u, stack[2] = {}, depth = 0;
            bool ended = false;
            for (uint32_t n = 0; n < 4096u && !ended; ++n)
            {
                if (!inRam(q, 16u))
                    break;
                const uint32_t lo = peek32(q), hi = peek32(q + 4u);
                const uint32_t qwc = lo & 0xFFFFu, id = (lo >> 28) & 7u, address = hi & 0x7FFFFFF0u;
                bool ok = true;
                switch (id)
                {
                case 1: ok = take(q + 16u, qwc), q += 16u + qwc * 16u; break; // CNT
                case 3:
                case 4: ok = take(address, qwc), q += 16u; break;             // REF, REFS
                case 0: ok = take(address, qwc), ended = true; break;         // REFE
                case 2: ok = take(q + 16u, qwc), q = address; break;          // NEXT
                case 5:                                                       // CALL
                    ok = take(q + 16u, qwc) && depth < 2u;
                    if (ok)
                        stack[depth++] = q + 16u + qwc * 16u, q = address;
                    break;
                case 6:                                                       // RET
                    ok = take(q + 16u, qwc);
                    if (depth == 0u)
                        ended = true;
                    else
                        q = stack[--depth];
                    break;
                default: ok = take(q + 16u, qwc), ended = true; break;       // END
                }
                if (!ok)
                    break;
            }
            // The GIF tags across the pieces: A+D for BITBLTBUF..TRXDIR, IMAGE for the texels (kept where one piece holds
            // them whole).
            uint64_t regs[4] = {};
            size_t piece = 0;
            uint32_t at = 0; // in pieces[piece]
            const auto next = [&](uint64_t &a, uint64_t &b)
            {
                while (piece < pieces.size() && at >= pieces[piece].bytes)
                    ++piece, at = 0;
                if (piece >= pieces.size())
                    return false;
                std::memcpy(&a, g_rdram + pieces[piece].address + at, 8);
                std::memcpy(&b, g_rdram + pieces[piece].address + at + 8u, 8);
                at += 16u;
                return true;
            };
            uint64_t tag, tagHi;
            while (next(tag, tagHi))
            {
                const uint32_t nloop = static_cast<uint32_t>(tag & 0x7FFFu), flg = static_cast<uint32_t>((tag >> 58) & 3u);
                const uint32_t nreg = static_cast<uint32_t>((tag >> 60) & 0xFu);
                if (flg == 0u && nreg == 1u && (tagHi & 0xFu) == 0xEu)
                {
                    uint64_t value, reg;
                    for (uint32_t i = 0; i < nloop && next(value, reg); ++i)
                        if ((reg & 0xFFu) >= 0x50u && (reg & 0xFFu) <= 0x53u)
                            regs[(reg & 0xFFu) - 0x50u] = value;
                }
                else if (flg == 2u)
                {
                    while (piece < pieces.size() && at >= pieces[piece].bytes)
                        ++piece, at = 0;
                    Transfer t;
                    t.dbp = static_cast<uint32_t>((regs[0] >> 32) & 0x3FFFu), t.dbw = static_cast<uint32_t>((regs[0] >> 48) & 0x3Fu);
                    t.dpsm = static_cast<uint32_t>((regs[0] >> 56) & 0x3Fu);
                    t.dsx = static_cast<uint32_t>((regs[1] >> 32) & 0x7FFu), t.dsy = static_cast<uint32_t>((regs[1] >> 48) & 0x7FFu);
                    t.w = static_cast<uint32_t>(regs[2] & 0xFFFu), t.h = static_cast<uint32_t>((regs[2] >> 32) & 0xFFFu);
                    if (piece < pieces.size() && (regs[3] & 3u) == 0u && pieces[piece].bytes - at >= nloop * 16u)
                    {
                        t.address = pieces[piece].address + at;
                        t.bytes = nloop * 16u;
                        u.transfers.push_back(t);
                    }
                    // Past the texels.
                    for (uint32_t left = nloop * 16u; left > 0u && piece < pieces.size();)
                    {
                        const uint32_t step = std::min(left, pieces[piece].bytes - at);
                        at += step, left -= step;
                        while (piece < pieces.size() && at >= pieces[piece].bytes)
                            ++piece, at = 0;
                    }
                }
                else
                    break; // PACKED other than A+D, REGLIST: not an upload list
            }
            return u;
        }

        // GS local memory's arrangement (the GS User's Manual's block and column tables, as scripts/sc3_texture_pack.py).
        constexpr uint16_t kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
        constexpr uint16_t kColumn32[8][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}, {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31}, {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47}, {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
        constexpr uint16_t kColumn8[16][16] = {{0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54}, {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62}, {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23}, {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31}, {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86}, {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94}, {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119}, {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127}, {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182}, {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190}, {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151}, {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159}, {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214}, {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222}, {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247}, {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255}};
        constexpr uint16_t kBlock4[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15}, {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
        constexpr uint16_t kColumn4[16][32] = {{0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110}, {16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126}, {65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47}, {81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63}, {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174}, {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190}, {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239}, {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255}, {256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362, 260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366}, {272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378, 276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382}, {321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299, 325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303}, {337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315, 341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319}, {448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426, 452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430}, {464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442, 468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446}, {385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491, 389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495}, {401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507, 405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511}};
        constexpr uint32_t kGsBytes = 4u << 20;

        uint32_t addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t page = (bp >> 5) + (y >> 5) * std::max(bw, 1u) + (x >> 6);
            const uint32_t block = (bp & 0x1Fu) + kBlock32[(y >> 3) & 3u][(x >> 3) & 7u];
            return ((page << 13) + ((block >> 5) << 13) + (block & 0x1Fu) * 256u + kColumn32[y & 7u][x & 7u] * 4u) % kGsBytes;
        }
        uint32_t addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t page = (bp >> 5) + (y >> 6) * std::max(bw >> 1, 1u) + (x >> 7);
            const uint32_t block = (bp & 0x1Fu) + kBlock32[(y >> 4) & 3u][(x >> 4) & 7u];
            return ((page << 13) + ((block >> 5) << 13) + (block & 0x1Fu) * 256u + kColumn8[y & 15u][x & 15u]) % kGsBytes;
        }
        // In nibbles.
        uint32_t addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t page = (bp >> 5) + (y >> 7) * std::max(bw >> 1, 1u) + (x >> 7);
            const uint32_t block = (bp & 0x1Fu) + kBlock4[(y >> 4) & 7u][(x >> 5) & 3u];
            return ((page << 14) + ((block >> 5) << 14) + (block & 0x1Fu) * 512u + kColumn4[y & 15u][x & 31u]) % (kGsBytes * 2u);
        }

        // The GS blocks an upload can touch: its pages from DBP's (its rows down to DSY + its height, DBW wide).
        bool touches(const Transfer &t, uint32_t block)
        {
            const bool ct32 = t.dpsm == 0x00u || t.dpsm == 0x1Bu || t.dpsm == 0x24u || t.dpsm == 0x2Cu;
            const uint32_t pageHigh = ct32 ? 32u : t.dpsm == 0x13u ? 64u : 128u, across = std::max(ct32 ? t.dbw : t.dbw >> 1, 1u);
            const uint32_t pages = ((t.dsy + t.h + pageHigh - 1u) / pageHigh) * across + 1u;
            return block >= t.dbp && block < (t.dbp & ~0x1Fu) + pages * 32u;
        }

        // This frame's CALLed lists' uploads that can reach a texture's TBP or CBP played into a model of GS memory, in
        // the order the game CALLed them; `written`: the bytes an upload wrote.
        std::vector<uint8_t> g_gs, g_written;
        // The bytes the last play wrote (only those cleared before the next: not the whole 4 MB twice each time).
        uint32_t g_gsLow = kGsBytes, g_gsHigh = 0;

        void mark(uint32_t at, uint32_t bytes)
        {
            g_gsLow = std::min(g_gsLow, at);
            g_gsHigh = std::max(g_gsHigh, at + bytes);
        }

        void playUploads(uint32_t tbp, uint32_t cbp)
        {
            if (g_gs.size() != kGsBytes)
            {
                g_gs.assign(kGsBytes, 0u);
                g_written.assign(kGsBytes, 0u);
            }
            else if (g_gsHigh > g_gsLow)
            {
                std::memset(&g_gs[g_gsLow], 0, g_gsHigh - g_gsLow);
                std::memset(&g_written[g_gsLow], 0, g_gsHigh - g_gsLow);
            }
            g_gsLow = kGsBytes, g_gsHigh = 0;
            for (const Group &group : g_building)
                for (const Transfer &t : uploadsAt(group.target).transfers)
                {
                    if (!touches(t, tbp) && !touches(t, cbp))
                        continue;
                    const uint8_t *data = g_rdram + t.address;
                    const uint32_t w = std::min(t.w, 2048u), h = std::min(t.h, 2048u);
                    size_t i = 0;
                    bool full = false;
                    for (uint32_t y = 0; y < h && !full; ++y)
                        for (uint32_t x = 0; x < w; ++x, ++i)
                        {
                            const uint32_t gx = t.dsx + x, gy = t.dsy + y;
                            if (t.dpsm == 0x00u) // CT32
                            {
                                if ((i + 1u) * 4u > t.bytes)
                                {
                                    full = true;
                                    break;
                                }
                                const uint32_t at = addr32(t.dbp, t.dbw, gx, gy);
                                std::memcpy(&g_gs[at], data + i * 4u, 4);
                                std::memset(&g_written[at], 1, 4);
                                mark(at, 4u);
                            }
                            else if (t.dpsm == 0x13u || t.dpsm == 0x1Bu) // T8, T8H
                            {
                                if (i >= t.bytes)
                                {
                                    full = true;
                                    break;
                                }
                                const uint32_t at = t.dpsm == 0x13u ? addr8(t.dbp, t.dbw, gx, gy) : addr32(t.dbp, t.dbw, gx, gy) + 3u;
                                g_gs[at] = data[i], g_written[at] = 1u;
                                mark(at, 1u);
                            }
                            else if (t.dpsm == 0x14u || t.dpsm == 0x24u || t.dpsm == 0x2Cu) // T4, T4HL, T4HH
                            {
                                if ((i >> 1) >= t.bytes)
                                {
                                    full = true;
                                    break;
                                }
                                const uint8_t v = (data[i >> 1] >> ((i & 1u) * 4u)) & 0xFu;
                                uint32_t at;
                                bool high;
                                if (t.dpsm == 0x14u)
                                {
                                    const uint32_t n = addr4(t.dbp, t.dbw, gx, gy);
                                    at = n >> 1, high = (n & 1u) != 0u;
                                }
                                else
                                    at = addr32(t.dbp, t.dbw, gx, gy) + 3u, high = t.dpsm == 0x2Cu;
                                g_gs[at] = high ? static_cast<uint8_t>((g_gs[at] & 0x0Fu) | (v << 4)) : static_cast<uint8_t>((g_gs[at] & 0xF0u) | v);
                                g_written[at] = 1u;
                                mark(at, 1u);
                            }
                            else
                            {
                                full = true; // CT24, CT16: not in the 3D's uploads
                                break;
                            }
                        }
                }
        }

        // The texture TEX0 selects at that used size as the GS would read it from the memory this frame's uploads made
        // (any upload's layout; T4, T8 and their high forms through a CT32 CLUT, CSM1, CSA; CT32). Null where no upload
        // this frame wrote any of its texels.
        TexturePtr fromGsMemory(uint64_t tex0, uint32_t width, uint32_t height)
        {
            const uint32_t tbp = static_cast<uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<uint32_t>((tex0 >> 14) & 0x3Fu);
            const uint32_t psm = static_cast<uint32_t>((tex0 >> 20) & 0x3Fu), cbp = static_cast<uint32_t>((tex0 >> 37) & 0x3FFFu);
            const uint32_t cpsm = static_cast<uint32_t>((tex0 >> 51) & 0xFu), csm = static_cast<uint32_t>((tex0 >> 55) & 1u);
            const uint32_t csa = static_cast<uint32_t>((tex0 >> 56) & 0x1Fu);
            const bool four = psm == 0x14u || psm == 0x24u || psm == 0x2Cu, indexed = four || psm == 0x13u || psm == 0x1Bu;
            if ((!indexed && psm != 0x00u) || (indexed && (cpsm != 0x00u || csm != 0u)) || width == 0u || height == 0u || width > 1024u ||
                height > 1024u)
                return nullptr;
            playUploads(tbp, cbp);
            uint32_t palette[256] = {};
            if (indexed)
                for (uint32_t e = 0; e < (four ? 16u : 256u); ++e)
                {
                    const uint32_t entry = four ? e + csa * 16u : e;
                    const uint32_t s = (entry & ~0x18u) | ((entry & 0x08u) << 1) | ((entry & 0x10u) >> 1);
                    std::memcpy(&palette[e], &g_gs[addr32(cbp, 1u, s & 15u, s >> 4)], 4);
                }
            auto image = std::make_shared<bozo::render::Texture>();
            image->width = width;
            image->height = height;
            image->asset = true;
            image->rgba.resize(static_cast<size_t>(width) * height);
            bool any = false;
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint32_t c = 0, at = 0;
                    if (psm == 0x00u)
                        at = addr32(tbp, tbw, x, y), std::memcpy(&c, &g_gs[at], 4);
                    else if (psm == 0x13u)
                        at = addr8(tbp, tbw, x, y), c = palette[g_gs[at]];
                    else if (psm == 0x14u)
                    {
                        const uint32_t n = addr4(tbp, tbw, x, y);
                        at = n >> 1;
                        c = palette[(g_gs[at] >> ((n & 1u) * 4u)) & 0xFu];
                    }
                    else
                    {
                        at = addr32(tbp, tbw, x, y) + 3u;
                        c = palette[psm == 0x1Bu ? g_gs[at] : psm == 0x24u ? (g_gs[at] & 0xFu) : (g_gs[at] >> 4)];
                    }
                    any = any || g_written[at] != 0u;
                    image->rgba[static_cast<size_t>(y) * width + x] = c;
                }
            if (!any)
                return nullptr;
            const uint32_t crc = crc32(0u, reinterpret_cast<const uint8_t *>(image->rgba.data()), image->rgba.size() * 4u);
            FromRam &kept = g_fromRam[{tex0, width, height}];
            if (kept.texture && kept.crc == crc)
                return kept.texture;
            uint64_t id = (static_cast<uint64_t>(crc) << 32) ^ (tex0 & 0xFFFFFFFFull) ^ (static_cast<uint64_t>(width) << 20) ^ height;
            id = (id ^ (id >> 30)) * 0xBF58476D1CE4E5B9ull;
            id = (id ^ (id >> 27)) * 0x94D049BB133111EBull;
            image->key = (id ^ (id >> 31)) | (1ull << 63) | (1ull << 61);
            texture_dump::write(*image);
            if (!kept.texture)
                std::fprintf(stderr, "[sc3:textures] tex0 %#llx %ux%u not in the pack: read from the game's uploads in RAM\n",
                             static_cast<unsigned long long>(tex0), width, height);
            kept.crc = crc;
            kept.texture = image;
            return image;
        }

        // 0x10F808: a texture CALL appended to the GIF list by 0x104AF0's commands 2 and 20.
        void gifPacketClose(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            g_rdram = rdram;
            const uint32_t ra = getRegU32(ctx, 31);
            if (ra == addr::TextureCall || ra == addr::AnimatedTextureCall)
                noteCall(ctx, ra);
            fn::GifPacketClose(rdram, ctx, runtime);
        }
    }

    bool ready() { return g_ready; }

    void noteDepthLink(R5900Context *ctx)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (g_ready && (ra == addr::TextureCallOt || ra == addr::AnimatedTextureCallOt))
            noteCall(ctx, ra);
    }

    void noteRequest(R5900Context *ctx)
    {
        if (getRegU32(ctx, 5) == 1u && g_olkLbn < 0)
        {
            g_requestDest = getRegU32(ctx, 8);
            g_requestPos = getRegU32(ctx, 6);
            g_requestPending = true;
        }
    }

    void noteReadBefore(uint8_t *rdram, R5900Context *ctx)
    {
        g_rdram = rdram;
        const uint32_t lbn = getRegU32(ctx, 4), sectors = getRegU32(ctx, 5), buffer = getRegU32(ctx, 6) & kRamMask;
        if (g_olkLbn < 0 && g_requestPending && buffer == (g_requestDest & kRamMask) && (g_requestPos % kSector) == 0u)
            g_olkLbn = static_cast<int64_t>(lbn) - g_requestPos / kSector;
        if (g_olkLbn >= 0 && lbn >= g_olkLbn && sectors != 0u)
            noteRead(buffer, buffer + sectors * kSector, static_cast<uint64_t>(lbn - g_olkLbn) * kSector);
    }

    void noteCopy(uint8_t *rdram, R5900Context *ctx)
    {
        g_rdram = rdram;
        const uint32_t to = getRegU32(ctx, 4) & kRamMask, from = getRegU32(ctx, 5) & kRamMask, size = getRegU32(ctx, 6);
        if (size >= kModelCopyMin && size < 0x2000000u)
        {
            auto read = g_reads.upper_bound(from);
            if (read != g_reads.begin() && from + size <= (--read)->second.end)
                noteRead(to, to + size, read->second.olk + (from - read->first));
        }
    }

    void frameDone()
    {
        if (!g_ready)
            return;
        g_building.clear();
        if ((g_frames + 1u) % 600u == 0u)
            g_uploads.clear();
        if (++g_frames % 250u != 0u)
            return;
        statsLine("[sc3:textures] 250 frames: %llu upload lists called, %llu in the pack (%llu found in models the mesh side bound), %zu not;\n",
                  static_cast<unsigned long long>(g_calls), static_cast<unsigned long long>(g_packed), static_cast<unsigned long long>(g_inModels),
                  g_unknownCalls.size());
        g_calls = g_packed = g_inModels = 0;
        g_unknownCalls.clear();
    }

    // Two CALLed lists can fill the same GS pages, one for the parts of each VIF1 list.
    TexturePtr atHook(uint64_t tex0, uint32_t width, uint32_t height, uint32_t part)
    {
        const uint32_t list = g_rdram ? ot::selectedVif(g_rdram) : 0u;
        for (const bool ownOnly : {true, false})
        {
            if (ownOnly && part == 0u)
                continue;
            for (const bool sameList : {true, false})
                for (size_t g = g_building.size(); g-- > 0;)
                {
                    Group &group = g_building[g];
                    if (!group.entry || (ownOnly && (part < group.game.lo || part >= group.game.hi)) || (sameList && group.vifList != list))
                        continue;
                    if (TexturePtr texture = g_pack.texture(*group.entry, tex0, width, height, &group.game))
                        return texture;
                }
        }
        // No pack key selects it (a list the pack does not have, or a texture its list feeds that no material of the
        // list's own model selects): read from the game's upload data, the latest group of the part's VIF1 list first.
        // Not found there either: not looked for again for ten seconds (each look plays the frame's uploads).
        if (!g_rdram)
            return nullptr;
        FromRam &kept = g_fromRam[{tex0, width, height}];
        if (kept.failed != ~0ull && g_frames - kept.failed < 600u)
            return nullptr;
        // Found there: read again every five seconds (a colour the game changes; each reading plays the frame's uploads).
        if (kept.texture && kept.seen != ~0ull && g_frames - kept.seen < 300u)
            return kept.texture;
        (void)list;
        if (TexturePtr texture = fromGsMemory(tex0, width, height))
        {
            kept.failed = ~0ull;
            kept.seen = g_frames;
            return texture;
        }
        // Not sent this frame but found before: still there, as the GS keeps a page until something overwrites it.
        if (kept.texture)
        {
            kept.seen = g_frames;
            return kept.texture;
        }
        kept.failed = g_frames;
        return nullptr;
    }

    void state(bozo::state::Archive &a, uint8_t *rdram)
    {
        bozo::state::fields(a, g_olkLbn, g_requestDest, g_requestPos, g_requestPending, g_reads, g_frames);
        if (!a.loading())
            return;
        g_rdram = rdram;
        g_building.clear();
        if (g_packOwner)
            g_pack.forgetLive();
    }

    void install(Registry &runtime)
    {
        if (g_ready)
            return;
        // SC3_TEXTURE_CACHE_GB=<n>: the texture replacements kept decoded in memory, up to n GB (BozoEngine keeps 512 MB and
        // reads again from the disk a replacement it dropped). Taken only as replacements are loaded.
        if (const char *cache = std::getenv("SC3_TEXTURE_CACHE_GB"); cache && *cache)
        {
            const double gb = std::atof(cache);
            if (gb > 0.0)
            {
                bozo::render::TextureReplacements::instance().setBudget(static_cast<size_t>(gb * 1024.0 * 1024.0 * 1024.0));
                std::fprintf(stderr, "[sc3:textures] texture replacements kept in memory up to %.1f GB\n", gb);
            }
        }
        const char *path = std::getenv("SC3_TEXTURE_PACK");
        if (!path || !*path)
        {
            std::fprintf(stderr, "[sc3:textures] no SC3_TEXTURE_PACK\n");
            return;
        }
        if (!g_pack.open(path))
            return;
        std::fprintf(stderr, "[sc3:textures] %s, %zu upload lists, %zu entries, %zu records\n", path, g_pack.lists(), g_pack.entries(), g_pack.records());
        g_ready = true;
        runtime.registerFunction(addr::GifPacketClose, &gifPacketClose);
        texture_dump::startExport("the 3D texture pack", "3d", [] { g_pack.exportAll(); });
    }

    void shutdown()
    {
        texture_dump::stopExports();
        g_ready = false;
        g_building.clear();
        g_packOwner.reset();
    }
}
