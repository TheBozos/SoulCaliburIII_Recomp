// SC3's 2D builders in C++ (word-equal rewrites of their MIPS, checked against the game's packets on the old base:
// RECOMP_NOTES "Native 2D"), drawn through the native ordering table (sc3_ot.h). Textures from the 2D pack by file key.
#include "sc3_draw.h"
#include "sc3_state.h"
#include "sc3_texture_dump.h"

#include "bozo/render/mesh_pack.h"
#include "bozo/render/renderer.h"
#include "bozo/render/texture_pack.h"

#include <optional>
#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace sc3
{
    namespace twoD
    {
    namespace
    {
        using namespace sc3::draw;
        using namespace sc3::fp;
        constexpr uint64_t kMovieKey = 1ull << 63;
        constexpr uint32_t kGlowPage = 0x2C40u;
        constexpr uint32_t kMovieSlots = 3u; // pictures a draw may still be waiting to use from the GS thread
        constexpr uint32_t kView2dMatrix = 0x460u, kView3dMatrix = 0x448u; // the view's matrix slots
        constexpr uint32_t kScratchpad = 0x70000000u;
        constexpr uint32_t kSector = 2048u;
        constexpr uint32_t kTagRegs = 0x100u;
        constexpr uint32_t kTexelsReg = 0x101u, kPaletteReg = 0x102u; // the page's records in the 2D texture pack
        constexpr uint32_t kClutReg = 0x103u;                          // another CLUT the file uploads: CBP << 32 | record
        constexpr uint64_t kTex2Fields = (0x3Full << 20) | (~0ull << 37); // what TEX2 changes of TEX0: PSM, CBP .. CLD
        constexpr uint64_t kNoRecord = 0xFFFFFFFFu;
        constexpr uint32_t kMarkMagic = 0x44324353u;   // "SC2D", the marker tag's upper word
        constexpr int kLabelBucket = 0x1FF2;

        using Function = RecompiledFunction;
                namespace packs = bozo::render::packs;

        struct Leaf
        {
            std::string name;
            uint64_t offset = 0;
            uint32_t size = 0;
            uint32_t base = 0;
            uint32_t covered = 0;
            bool bound = false;
        };

        // A texture page's registers, as the offline pack recorded the game's block (TEX0, TEX1, CLAMP, used size).
        struct Page
        {
            uint64_t tex0 = 0, tex1 = 0, clamp = 0;
            uint64_t alpha = 0, test = 0; // the block's own ALPHA / TEST writes, when it has them
            bool hasAlpha = false, hasTest = false;
            uint32_t width = 0, height = 0;
            std::shared_ptr<const bozo::render::Texture> texture;
            int8_t frameSource = -1;
            uint16_t sourceWidth = 0, sourceHeight = 0;
            bool dropped = false;
        };

        struct BuilderStats
        {
            uint64_t calls = 0, native = 0, sprites = 0, markers = 0, toGs = 0;
            uint64_t noFile = 0, noBlock = 0, noTexture = 0;
            uint64_t blockNotPacked = 0; // among noBlock: the leaf is the pack's, the block is not in it
            uint64_t dropped = 0;
        };

;

        // One sprite as a builder computes it (the words of its packet: colour, two corners' ST and XYZ).
        struct Sprite
        {
            uint32_t rgba = 0;
            float s0 = 0, t0 = 0, s1 = 0, t1 = 0;
            int32_t x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
        };

        // One A+D write or one glyph (its six REGLIST words) of a packet, as the game would have put it in the scratchpad.
        struct TextWrite
        {
            uint32_t reg = 0; // kGlyph: a glyph
            uint64_t w[6] = {};
        };
        constexpr uint32_t kGlyph = 0xFFFFu;

        struct TextPacket
        {
            uint32_t insert = 0, layer = 0;
            std::vector<TextWrite> writes;
        };

        struct LivePicture
        {
            uint64_t sample = 0;
            std::shared_ptr<bozo::render::Texture> texture;
        };

        struct State
        {
            bool ready = false;
            uint8_t *rdram = nullptr, *scratchpad = nullptr;
            packs::MeshPack pack;
            packs::LoadedImages loaded;
            std::vector<Leaf> leaves;
            std::vector<Leaf> elfFiles; // texture files inside the ELF: offset is their address
            int64_t olkLbn = -1;
            uint32_t requestDest = 0, requestPos = 0;
            bool requestPending = false;
            packs::TexturePack textures;
            std::map<std::tuple<uint32_t, uint32_t, uint32_t>, std::shared_ptr<bozo::render::Texture>> decoded; // (pack file, page block offset, CBP)
            uint32_t nextKey = 1;
            BuilderStats labels, triangles, text, quads, lines, shadedLines, icons, effects, strips, objects, screenObjects, screenSprites, billboards, screenStrips;
            std::map<uint32_t, uint64_t> objectForms; // 0x110E50 by +0x1A << 24 | +0x1C << 16 | +0x1D << 8 | +0x1F
            std::map<uint32_t, uint64_t> screenObjectForms, screenSpriteForms, billboardForms; // 0x1107E0 / 0x110258 / 0x112148, as objectForms
            std::map<uint32_t, uint64_t> stripForms, screenStripForms; // 0x1134A0 / 0x114B50 by +0x1A << 24 | +0x1C << 16 | +0x1D << 8 | +0x1F << 4 | insertion
            struct PageCopy
            {
                uint32_t file = 0, page = 0, clut = 0;
                bool absolute = false; // clut is the CBP itself
                bool resolved = false; // resolvedPage is the copied page, found while its file was there
                uint32_t block = 0, cbp = ~0u;
                bool imageFound = false;
                packs::LoadedImages::Image image;
                Page resolvedPage;
            };
            std::map<uint32_t, PageCopy> pageCopies; // 0x119318's copies of page blocks, by where they went
            uint64_t pageCopyChecks = 0, pageCopyMisses = 0; // check mode: head-2 strips whose copy is the recorded page's / not
            uint64_t uploadsDropped = 0;
            std::map<uint32_t, uint64_t> uploadsKept; // file -> uploads the game still built
            std::map<uint64_t, uint64_t> textureMisses; // TEX0 -> draws left to the GS without a pack texture
            // Packets the game still builds for 2D, by the return address of their insertion (ra: the builder) and the
            // insertion function: calls and quadwords.
            uint64_t frames = 0, bound = 0, boundBad = 0;
            // The snapshot a fade draws over the next scene (framePage): the frame its first picture was in, the last frame
            // it was drawn in, the frame its copy was made in.
            uint64_t snapshotStart = 0, snapshotLast = 0, snapshotCopied = ~0ull;
            bool snapshotSeen = false;
            // Texture files of draw items: the last frame an item of theirs linked a game packet, the first frame their upload
            // item (0x115600) was seen, and the file of the item type still the game's that runs now.
            std::map<uint32_t, uint64_t> uploadFilesSeen;
            uint32_t screenItemsGsLogged = 0;
            uint64_t filesRelocated = 0;
            std::shared_ptr<ot::Draw> effectSlot;
            // Small movies the native 2D draws from the host decoder's pictures: by player handle, the pixels the movie task
            // copies them to (0x217E28's destination), and the page blocks of the texture files pointing there.
            struct Movie
            {
                uint32_t number = ~0u, slot = 0;
                uint64_t copied = 0; // the frame of the movie task's last copy
                std::shared_ptr<bozo::render::Texture> picture;
            };
            MoviePicture moviePictures = nullptr;
            std::map<uint32_t, Movie> movies;
            std::map<uint32_t, uint32_t> movieDests, moviePages;
            uint64_t movieCopiesSkipped = 0, movieTextures = 0, movieChecks = 0, movieTexelsDiffering = 0, frameTextures = 0;
            std::map<std::tuple<uint32_t, uint32_t, uint32_t>, bool> blankPages; // (pack file, block offset, TBP): the pack's page is empty
            std::map<std::tuple<uint32_t, uint32_t, uint32_t>, std::vector<std::pair<uint32_t, uint32_t>>> liveUploads; // (pack file, file base, TBP): the upload's (address, bytes), none if the file has no upload of the page
            std::map<std::pair<uint32_t, uint32_t>, LivePicture> livePictures; // (file base, TBP)
        };

        void io(bozo::state::Archive &a, State::Movie &movie) { bozo::state::fields(a, movie.number, movie.slot, movie.copied); }

        std::optional<State> g_owner{std::in_place};
        State &g_state = *g_owner;

        void io(bozo::state::Archive &a, State::PageCopy &copy)
        {
            bool file = copy.image.file != nullptr;
            bozo::state::fields(a, copy.file, copy.page, copy.clut, copy.absolute, copy.resolved, copy.block, copy.cbp, copy.imageFound,
                                copy.image.base, copy.image.size, copy.image.index, file);
            if (!a.loading())
                return;
            const auto &files = g_state.pack.files();
            if (file && copy.image.index >= files.size())
                throw bozo::state::Error("save state: a page copy from a file the 2D pack does not have");
            copy.image.file = file ? &files[copy.image.index] : nullptr;
        }

        RecompiledFunction originalOf(uint32_t address)
        {
            static const std::map<uint32_t, RecompiledFunction> originals = []
            {
                std::map<uint32_t, RecompiledFunction> table;
                for (size_t i = 0; i < sc3_function_count; ++i)
                    table[sc3_function_table[i].address] = sc3_function_table[i].function;
                return table;
            }();
            return originals.at(address);
        }

        void callOriginal(uint32_t address, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { originalOf(address)(rdram, ctx, runtime); }

        // EE memory or the scratchpad (the game keeps stacks and packets there), aligned to the access.
        uint8_t *guest(uint32_t address, uint32_t size)
        {
            if ((address & 0xF0000000u) == kScratchpad)
                return g_state.scratchpad + (address & 0x3FFFu & ~(size - 1u));
            return g_state.rdram + (address & kRamMask & ~(size - 1u));
        }

        template <typename T>
        T peek(uint32_t address)
        {
            T value;
            std::memcpy(&value, guest(address, sizeof(T)), sizeof(T));
            return value;
        }

        template <typename T>
        void poke(uint32_t address, T value)
        {
            std::memcpy(guest(address, sizeof(T)), &value, sizeof(T));
        }

        uint8_t peek8(uint32_t address) { return peek<uint8_t>(address); }
        uint16_t peek16(uint32_t address) { return peek<uint16_t>(address); }
        uint32_t peek32(uint32_t address) { return peek<uint32_t>(address); }
        uint64_t peek64(uint32_t address) { return peek<uint64_t>(address); }
        float peekFloat(uint32_t address) { return peek<float>(address); }
        void poke8(uint32_t address, uint8_t value) { poke(address, value); }
        void poke16(uint32_t address, uint16_t value) { poke(address, value); }
        void poke32(uint32_t address, uint32_t value) { poke(address, value); }
        void poke64(uint32_t address, uint64_t value) { poke(address, value); }

        void pokeFloat(uint32_t address, float value)
        {
            uint32_t bits;
            std::memcpy(&bits, &value, 4);
            poke32(address, bits);
        }

        // ---- where the game loaded ROOT.OLK's leaves (the 2D pack's register blocks are keyed by leaf and offset)

        Leaf *leafAt(uint64_t olk)
        {
            std::vector<Leaf> &leaves = g_state.leaves;
            auto it = std::upper_bound(leaves.begin(), leaves.end(), olk, [](uint64_t o, const Leaf &l) { return o < l.offset; });
            if (it == leaves.begin())
                return nullptr;
            --it;
            return olk < it->offset + it->size ? &*it : nullptr;
        }

        void noteRead(uint32_t buffer, uint64_t olk, uint32_t bytes)
        {
            State &s = g_state;
            for (uint64_t at = olk; at < olk + bytes;)
            {
                Leaf *leaf = leafAt(at);
                if (!leaf)
                {
                    at = (at / kSector + 1u) * kSector;
                    continue;
                }
                const uint32_t base = buffer - static_cast<uint32_t>(olk - leaf->offset);
                const uint64_t end = std::min<uint64_t>(olk + bytes, leaf->offset + leaf->size);
                if (leaf->base != base || leaf->bound)
                {
                    leaf->base = base;
                    leaf->covered = 0;
                    leaf->bound = false;
                }
                leaf->covered += static_cast<uint32_t>(end - at);
                if (leaf->covered >= leaf->size)
                {
                    const packs::LoadedImages::Bound bound = s.loaded.bind(s.pack, s.rdram, leaf->name, base, leaf->size, false);
                    leaf->bound = true;
                    if (bound.image.file)
                        ++s.bound;
                    else
                        ++s.boundBad;
                }
                at = end;
            }
        }

        void fileRequest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            if (getRegU32(ctx, 5) == 1u && s.olkLbn < 0)
            {
                s.requestDest = getRegU32(ctx, 8);
                s.requestPos = getRegU32(ctx, 6);
                s.requestPending = true;
            }
        }

        void cdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t lbn = getRegU32(ctx, 4), sectors = getRegU32(ctx, 5), buffer = getRegU32(ctx, 6) & kRamMask;
            if (s.olkLbn < 0 && s.requestPending && buffer == (s.requestDest & kRamMask) && (s.requestPos % kSector) == 0u)
                s.olkLbn = static_cast<int64_t>(lbn) - s.requestPos / kSector;
        }

        void cdReadAfter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t lbn = getRegU32(ctx, 4), sectors = getRegU32(ctx, 5), buffer = getRegU32(ctx, 6) & kRamMask;
            if (s.olkLbn >= 0 && lbn >= s.olkLbn && sectors != 0u)
                noteRead(buffer, static_cast<uint64_t>(lbn - s.olkLbn) * kSector, sectors * kSector);
        }

        // ---- the game's texture files: 0x117760 (an address the file layer accepts), 0x117A38 (its upload CALLs)

        bool fileAddress(uint32_t address) { return address > 0x000FFFFFu && address <= 0x07FFFFFFu; }

        // 0x118E18 (a0 -> texture file): byte 0 2 or 3 marks a file not relocated yet (its tables are offsets); it relocates
        // the tables, then byte 0 = 0 and byte 3 the old kind. The upload of an item (0x117A38) runs it first.
        void relocateItemFile(uint32_t item, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t file = peek32(item + 0x14u);
            if (peek8(item + 0x1Au) == 0u || peek8(item + 0x1Cu) != 0u || !fileAddress(file) || (peek8(file) != 2u && peek8(file) != 3u))
                return;
            const R5900Context saved = *ctx;
            setRegU32(ctx, 4, file);
            setRegU32(ctx, 31, addr::FileRelocateReturn);
            ctx->pc = addr::FileRelocate;
            runGuest(fn::FileRelocate, rdram, ctx, runtime);
            *ctx = saved;
            ++g_state.filesRelocated;
        }

        // The page `index` of a texture file (0x1177E0's choice: the last one past its count) from the 2D pack, its texture
        // the one the file's own uploads write (decoded on first use, kept for the program's life).
        bool blockPage(uint32_t block, Page &out, BuilderStats &stats, uint32_t cbp);
        bool imagePage(const packs::LoadedImages::Image *found, uint32_t block, Page &out, BuilderStats &stats, uint32_t cbp);
        bool moviePage(uint32_t block, Page &out);
        bool framePage(Page &out);

        bool pageBlock(uint32_t file, uint32_t index, uint32_t &block, BuilderStats &stats)
        {
            if (!fileAddress(file))
            {
                ++stats.noFile;
                return false;
            }
            const uint32_t pages = peek8(file + 5u) + peek8(file + 7u) * 256u;
            if (pages == 0u)
            {
                ++stats.noFile;
                return false;
            }
            block = peek32(peek32(file + 0xCu) + std::min(index, pages - 1u) * 4u) & ~0xFu;
            return true;
        }

        bool page(uint32_t file, uint32_t index, Page &out, BuilderStats &stats, uint32_t cbp = ~0u)
        {
            uint32_t block = 0;
            return pageBlock(file, index, block, stats) && blockPage(block, out, stats, cbp);
        }

        bool droppedPage(Page &out, BuilderStats &stats)
        {
            out.texture.reset();
            out.frameSource = -1;
            out.hasAlpha = true;
            out.dropped = true;
            ++stats.dropped;
            return true;
        }

        // SC3_TEXTURE_EXPORT: every page of every 2D file decoded as imagePage decodes it with the palette its TEX0
        // names, none kept. A page the game draws with another CLUT the file uploads is dumped when it is drawn.
        void exportPages()
        {
            const State &s = g_state;
            uint64_t pages = 0;
            for (const packs::MeshFile &file : s.pack.files())
            {
                const std::vector<packs::TextureRecord> *records = s.textures.file(file.name);
                if (!records)
                    continue;
                for (const packs::RegisterBlock &block : file.blocks)
                {
                    if (texture_dump::exportStopping())
                        return;
                    uint64_t texels = kNoRecord, palette = kNoRecord;
                    uint32_t width = 0, height = 0;
                    for (const auto &[reg, value] : block.writes)
                    {
                        if (reg == kTexelsReg)
                            texels = value;
                        if (reg == kPaletteReg)
                            palette = value;
                        if (reg == kTagRegs)
                        {
                            width = static_cast<uint32_t>((value >> 32) & 0xFFFFu);
                            height = static_cast<uint32_t>((value >> 48) & 0xFFFFu);
                        }
                    }
                    if (texels >= records->size())
                        continue;
                    const packs::TextureRecord &t = (*records)[texels];
                    bozo::render::Texture image;
                    uint32_t colours[256] = {};
                    if (palette < records->size())
                        std::memcpy(colours, (*records)[palette].texels.data(), std::min<size_t>(sizeof(colours), (*records)[palette].texels.size()));
                    packs::decodeRecord(image, width ? width : t.width, height ? height : t.height, t.psm, t, colours, 0);
                    texture_dump::write(image);
                    ++pages;
                }
            }
            std::fprintf(stderr, "[sc3:dump] 2D textures: %llu pages decoded\n", static_cast<unsigned long long>(pages));
        }

        // A register block inside a loaded leaf, as the 2D pack has it (a page's TEX0 / TEX1 / CLAMP and its texture).
        bool blockPage(uint32_t block, Page &out, BuilderStats &stats, uint32_t cbp)
        {
            packs::LoadedImages::Image image;
            const bool found = g_state.loaded.find(block, image);
            return imagePage(found ? &image : nullptr, block, out, stats, cbp);
        }

        // The A+D writes after a BITBLTBUF: TRXPOS at the page's origin and TRXREG of the page's size.
        bool wholePage(uint32_t q, uint32_t w, uint32_t h)
        {
            bool sized = false;
            for (uint32_t r = q; r < q + 48u; r += 16u)
            {
                const uint64_t value = peek64(r), reg = peek64(r + 8u);
                if (reg == 0x51u && (value & 0x07FF07FF00000000ull) != 0u)
                    return false;
                if (reg == 0x52u)
                {
                    if ((value & 0xFFFu) != w || ((value >> 32) & 0xFFFu) != h)
                        return false;
                    sized = true;
                }
                if (reg != 0x51u && reg != 0x52u && reg != 0x53u)
                    break;
            }
            return sized;
        }

        // A large CT32 page the pack has empty: a picture the game loads into the same buffer each time (the gallery's
        // pictures, a 512 x 512 file each, all read to one place; the pack's conversion of them is transparent black but
        // for a few texels; a page with any alpha is not one). Its texels are taken from the game's memory, from the
        // file's own upload: after the A+D write of BITBLTBUF to the page's TBP (CT32) and TRXREG, each IMAGE GIF tag's
        // data, inline or where the DMA REF after it points. Decoded again when what it reads changes (sampled), kept by
        // page.
        std::shared_ptr<bozo::render::Texture> livePage(const packs::LoadedImages::Image &image, uint32_t block, const Page &out,
                                                        const bozo::render::Texture &packed)
        {
            State &s = g_state;
            const uint32_t tbp = static_cast<uint32_t>(out.tex0 & 0x3FFFu), psm = static_cast<uint32_t>((out.tex0 >> 20) & 0x3Fu);
            const uint32_t w = packed.width, h = packed.height, want = w * h * 4u;
            if (psm != 0u || w * h < 256u * 256u || !s.rdram || image.base >= kRamMask || image.size > kRamMask - image.base)
                return nullptr;
            auto [blank, fresh] = s.blankPages.try_emplace({image.index, block - image.base, tbp}, false);
            if (fresh)
            {
                size_t lit = 0;
                for (uint32_t c : packed.rgba)
                    lit += c != 0u ? 1u : 0u;
                blank->second = lit * 100u < packed.rgba.size();
            }
            if (!blank->second)
                return nullptr;
            auto [upload, scanned] = s.liveUploads.try_emplace({image.index, image.base, tbp});
            std::vector<std::pair<uint32_t, uint32_t>> &pieces = upload->second;
            if (scanned)
            {
                const uint32_t end = image.base + image.size;
                uint32_t got = 0;
                bool found = false;
                for (uint32_t q = image.base; q + 16u <= end && got < want; q += 16u)
                {
                    const uint64_t lo = peek64(q), hi = peek64(q + 8u);
                    if (!found)
                    {
                        found = (hi & 0xFFu) == 0x50u && ((lo >> 32) & 0x3FFFu) == tbp && ((lo >> 56) & 0x3Fu) == 0u && wholePage(q + 16u, w, h);
                        continue;
                    }
                    if (((lo >> 58) & 3u) != 2u || (lo & 0x7FFFu) == 0u)
                        continue;
                    const uint32_t n = static_cast<uint32_t>(lo & 0x7FFFu) * 16u;
                    const uint64_t next = peek64(q + 16u);
                    if (((next >> 28) & 7u) == 3u && (next & 0xFFFFu) * 16u == n)
                    {
                        pieces.push_back({static_cast<uint32_t>(next >> 32) & kRamMask, n});
                        q += 16u; // past the REF
                    }
                    else
                    {
                        pieces.push_back({q + 16u, n});
                        q += n;
                    }
                    got += n;
                }
                if (got < want)
                    pieces.clear();
            }
            if (pieces.empty())
                return nullptr;
            // A sample of the texels: a picture read into the same place again is decoded again.
            uint64_t sample = 0xCBF29CE484222325ull;
            for (const auto &[at, bytes] : pieces)
                for (uint32_t o = 0; o + 8u <= bytes; o += 4096u)
                    sample = (sample ^ peek64(at + o)) * 0x100000001B3ull;
            LivePicture &picture = s.livePictures[{image.base, tbp}];
            if (picture.texture && picture.sample == sample && picture.texture->width == w && picture.texture->height == h)
                return picture.texture;
            std::vector<uint8_t> texels;
            texels.reserve(want);
            for (const auto &[at, bytes] : pieces)
            {
                if ((at & kRamMask) + static_cast<uint64_t>(bytes) > kRamMask + 1ull)
                    return nullptr;
                const uint8_t *from = s.rdram + (at & kRamMask);
                texels.insert(texels.end(), from, from + std::min(bytes, want - static_cast<uint32_t>(texels.size())));
                if (texels.size() >= want)
                    break;
            }
            packs::TextureRecord record;
            record.psm = 0u, record.width = w, record.height = h;
            record.texels = std::move(texels);
            auto texture = std::make_shared<bozo::render::Texture>();
            uint32_t none[256] = {};
            packs::decodeRecord(*texture, w, h, 0u, record, none, 0);
            texture->key = packed.key ^ (sample << 1);
            picture.sample = sample;
            picture.texture = texture;
            return texture;
        }

        bool imagePage(const packs::LoadedImages::Image *found, uint32_t block, Page &out, BuilderStats &stats, uint32_t cbp)
        {
            State &s = g_state;
            packs::LoadedImages::Image image;
            if (found)
                image = *found;
            const packs::RegisterBlock *registers = nullptr;
            if (found)
            {
                registers = image.file ? image.file->block(block - image.base) : nullptr;
                if (!registers)
                {
                    ++stats.blockNotPacked;
                    ++stats.noBlock;
                    return droppedPage(out, stats);
                }
            }
            if (!registers)
            {
                ++stats.noBlock;
                return false;
            }
            bool tex0 = false;
            uint64_t texels = kNoRecord, palette = kNoRecord, other = kNoRecord;
            for (const auto &[reg, value] : registers->writes)
            {
                switch (reg & 0xFFu)
                {
                case 0x06:
                case 0x07:
                    out.tex0 = value;
                    tex0 = true;
                    break;
                case 0x14:
                case 0x15:
                    out.tex1 = value;
                    break;
                case 0x08:
                case 0x09:
                    out.clamp = value;
                    break;
                case 0x42:
                case 0x43:
                    out.alpha = value;
                    out.hasAlpha = true;
                    break;
                case 0x47:
                case 0x48:
                    out.test = value;
                    out.hasTest = true;
                    break;
                default:
                    break;
                }
                if (reg == kTexelsReg)
                    texels = value;
                if (reg == kPaletteReg)
                    palette = value;
                if (reg == kClutReg && static_cast<uint32_t>(value >> 32) == cbp)
                    other = value & 0xFFFFFFFFu;
                if (reg == kTagRegs)
                {
                    out.width = static_cast<uint32_t>((value >> 32) & 0xFFFFu);
                    out.height = static_cast<uint32_t>((value >> 48) & 0xFFFFu);
                }
            }
            if (!tex0)
            {
                ++stats.noBlock;
                return false;
            }
            if (cbp != ~0u && cbp != ((out.tex0 >> 37) & 0x3FFFu))
            {
                if (other == kNoRecord)
                {
                    ++stats.noTexture;
                    ++s.textureMisses[(out.tex0 & ~(0x3FFFull << 37)) | (static_cast<uint64_t>(cbp) << 37)];
                    return droppedPage(out, stats);
                }
                palette = other;
            }
            else
                cbp = static_cast<uint32_t>((out.tex0 >> 37) & 0x3FFFu);
            const std::vector<packs::TextureRecord> *records = s.textures.file(image.file->name);
            if (records && texels < records->size())
            {
                auto [it, added] = s.decoded.try_emplace({image.index, block - image.base, cbp});
                if (added)
                {
                    it->second = std::make_shared<bozo::render::Texture>();
                    const packs::TextureRecord &t = (*records)[texels];
                    uint32_t colours[256] = {};
                    if (palette < records->size())
                        std::memcpy(colours, (*records)[palette].texels.data(), std::min<size_t>(sizeof(colours), (*records)[palette].texels.size()));
                    packs::decodeRecord(*it->second, out.width ? out.width : t.width, out.height ? out.height : t.height, t.psm, t, colours, 0);
                    it->second->key = (static_cast<uint64_t>(image.index) << 40) | (static_cast<uint64_t>(cbp) << 26) | (block - image.base);
                    texture_dump::write(*it->second);
                }
                if (!it->second->rgba.empty())
                {
                    out.texture = it->second;
                    if (std::shared_ptr<bozo::render::Texture> live = livePage(image, block, out, *it->second))
                        out.texture = std::move(live);
                    return true;
                }
            }
            if (moviePage(block, out) || framePage(out))
                return true;
            ++stats.noTexture;
            ++s.textureMisses[out.tex0 & ((0x3FFFull) | (0x3Full << 20) | (0x3FFFull << 37))];
            return droppedPage(out, stats);
        }

        // ---- small movies: the host decoder's picture as the texture of the pages the movie task copies it into

        std::shared_ptr<const bozo::render::Texture> moviePicture(uint32_t handle)
        {
            State &s = g_state;
            if (!s.moviePictures)
                return nullptr;
            State::Movie &m = s.movies[handle];
            std::vector<uint32_t> rgba;
            uint32_t width = 0, height = 0, number = 0;
            if (!s.moviePictures(handle, m.number, rgba, width, height, number) || width == 0u || height == 0u)
                return nullptr;
            if (number != m.number || !m.picture)
            {
                m.number = number;
                auto picture = std::make_shared<bozo::render::Texture>();
                picture->width = width;
                picture->height = height;
                picture->rgba = std::move(rgba);
                picture->key = kMovieKey | handle;
                picture->version = number;
                m.picture = std::move(picture);
            }
            return m.picture;
        }

        bool moviePage(uint32_t block, Page &out)
        {
            State &s = g_state;
            const auto it = s.moviePages.find(block);
            if (it == s.moviePages.end())
                return false;
            std::shared_ptr<const bozo::render::Texture> picture = moviePicture(it->second);
            if (!picture)
                return false;
            out.texture = std::move(picture);
            ++s.movieTextures;
            return true;
        }

        // The image a fade's snapshot is kept in (an auxiliary image keeps its pixels until a later frame draws into it).
        constexpr uint8_t kSnapshot = 9u;

        constexpr uint32_t kFrameCopyPage = 0x1180u;
        // A CT32 / CT24 page at TBP 0 (the frame) or 0x2C40 (the glow's half picture, FBP 0x162): what the game drew there.
        bool framePage(Page &out)
        {
            const uint32_t tbp = static_cast<uint32_t>(out.tex0 & 0x3FFFu), psm = static_cast<uint32_t>((out.tex0 >> 20) & 0x3Fu);
            // The page right after the frame (0x1180: the frame's 640 x 448 CT32 is 0x1180 blocks), read CT16 640 wide: the
            // frame as the game copied it there (a local copy the window does not make) for the knock-out's shock wave (rings
            // drawn over the fight, about the blow, from it pulled out of shape): the frame so far, as at TBP 0. Left out
            // for want of it, the wave never showed.
            if (tbp == kFrameCopyPage && psm == 2u && ((out.tex0 >> 14) & 0x3Fu) == 10u)
            {
                out.frameSource = 0;
                out.sourceWidth = 640u;
                out.sourceHeight = 448u;
                ++g_state.frameTextures;
                return true;
            }
            if (psm > 1u || (tbp != 0u && tbp != kGlowPage))
                return false;
            // 0x2C40 read 640 wide (TBW 10, u 0..640, v 0..448): not the glow's half picture but a whole frame the game kept
            // there, the scene before a fade, drawn over the next one as it fades out (the VS screen into the arena, a fight
            // into the title). Read as the 320 x 224 half picture, it filled a quarter of the screen with whatever the glow
            // left there, and its clamped edge smeared over the rest. The frame before the fade's first picture is that
            // scene: the first picture samples it (the previous presentation) and copies it into kSnapshot, which the next
            // ones sample.
            if (tbp == kGlowPage && ((out.tex0 >> 14) & 0x3Fu) == 10u)
            {
                State &s = g_state;
                if (!s.snapshotSeen || s.snapshotLast + 1u < s.frames)
                    s.snapshotStart = s.frames;
                s.snapshotSeen = true;
                s.snapshotLast = s.frames;
                bool first = s.frames == s.snapshotStart;
                if (first && s.snapshotCopied != s.frames && s.rdram)
                {
                    s.snapshotCopied = s.frames;
                    if (!ot::appendGif(s.rdram, [](bozo::render::Renderer &renderer)
                                       {
                                           bozo::render::Material m;
                                           m.textured = true;
                                           m.blend = bozo::render::Material::Blend::Opaque;
                                           m.depthTest = m.depthWrite = false;
                                           m.fromFrame = 1u;
                                           m.target = kSnapshot;
                                           m.source = bozo::render::Material::kPreviousFrame;
                                           m.frameWidth = 640u;
                                           m.frameHeight = 448u;
                                           bozo::render::Vertex v[6];
                                           const float corners[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
                                           for (int i = 0; i < 6; ++i)
                                           {
                                               v[i].x = 2048.0f - 320.0f - 0.5f + corners[i][0] * 640.0f;
                                               v[i].y = 2048.0f - 224.0f - 0.5f + corners[i][1] * 448.0f;
                                               v[i].u = corners[i][0];
                                               v[i].v = corners[i][1];
                                               v[i].rgba = 0x80808080u;
                                           }
                                           renderer.draw(m, draw::kIdentity, v, 6u);
                                       }))
                        s.snapshotCopied = ~0ull; // no copy: every picture of this fade samples the previous presentation
                }
                out.frameSource = static_cast<int8_t>(first || s.snapshotCopied == ~0ull ? bozo::render::Material::kPreviousFrame : kSnapshot);
                out.sourceWidth = 640u;
                out.sourceHeight = 448u;
                ++g_state.frameTextures;
                return true;
            }
            out.frameSource = tbp == 0u ? 0 : static_cast<int8_t>(offscreen::kGlowHalf);
            out.sourceWidth = tbp == 0u ? 640u : 320u;
            out.sourceHeight = tbp == 0u ? 448u : 224u;
            ++g_state.frameTextures;
            return true;
        }

        void movieCopy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t handle = getRegU32(ctx, 4), dest = getRegU32(ctx, 6) & kRamMask;
            if (!s.moviePictures)
            {
                callOriginal(addr::MovieCopy, rdram, ctx, runtime);
                return;
            }
            s.movieDests[dest] = handle;
            s.movies[handle].copied = s.frames;
            ++s.movieCopiesSkipped;
            ctx->pc = getRegU32(ctx, 31);
        }

        void filePixels(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t pixels = getRegU32(ctx, 4) & kRamMask, file = getRegU32(ctx, 5);
            callOriginal(addr::FilePixels, rdram, ctx, runtime);
            const auto it = s.movieDests.find(pixels);
            if (it == s.movieDests.end() || !fileAddress(file))
                return;
            const uint32_t pages = peek8(file + 5u) + peek8(file + 7u) * 256u;
            for (uint32_t i = 0; i < pages; ++i)
                s.moviePages[peek32(peek32(file + 0xCu) + i * 4u) & ~0xFu] = it->second;
        }

        // ---- the OT: 0x10DDF8's link of a packet into a fixed bucket, for the two quadwords a marker takes

        // A CNT with no data (the GIF channel ignores the tag's upper 64 bits: the marker's key there), then a NEXT to the
        // bucket's previous head, at the frame heap's next place, linked as the bucket's new head.
        // fromLayer: a bucket of the current layer (0x10D9A0's, from +0x50), else of the whole table (0x10DDF8's, +0x54).
        // The game's insertions end by switching the scratchpad's packet half (0x70000004 ^= 1, the packet base
        // *(0x70000000) = that half's start): the next builder's packet goes in the other half.
        void switchScratchHalf()
        {
            const uint32_t half = peek32(kScratchpad + 4u) ^ 1u;
            poke32(kScratchpad + 4u, half);
            poke32(kScratchpad, peek32(kScratchpad + 8u + half * 4u));
        }

        bool linkMarker(uint64_t key, int bucket, bool fromLayer = false)
        {
            ot::Draw draw = takeKeyed(key);
            const bool linked = fromLayer ? ot::linkLayerBucket(g_state.rdram, bucket, std::move(draw)) : ot::linkBucket(g_state.rdram, bucket, std::move(draw));
            if (linked)
                switchScratchHalf();
            return linked;
        }

        bool linkGifListMarker(uint64_t key)
        {
            const bool linked = ot::appendGif(g_state.rdram, takeKeyed(key));
            if (linked)
                switchScratchHalf();
            return linked;
        }

        // cvt.w.s / vftoi0 as the EE does them: no NaN or infinity there, an exponent of 255 is a huge value (saturates).
        int32_t truncate(float v) { return ps2FpuCvtWS(v); }

        // 0x120978 (end, start, qwc, depth f12) for a marker: by the mode word, 1 the depth-sorted layer bucket (0x10D9A0:
        // nothing outside 0..12.5), 2 and 3 a fixed bucket from the depth (0x10DDF8); 0 the in-order GIF list (0x10E1C8),
        // a marker appended to it. Dropped: the game links nothing there either.
        enum class Linked
        {
            Yes,
            Dropped, // the game links nothing there either
            NotHere,
        };

        Linked insert2d(uint64_t key, uint32_t mode, float depth)
        {
            if (mode == 1u)
            {
                if (peek32(addr::Renderer) != 0u || depth < 0.0f || depth > 12.5f)
                    return Linked::Dropped;
                const float z = std::min(depth * 0.12f, 1.0f);
                const int32_t bucket = truncate(z * peekFloat(addr::Renderer + 0x34u));
                if (static_cast<uint32_t>(bucket) >= 0x2000u)
                    return Linked::Dropped;
                return linkMarker(key, bucket, true) ? Linked::Yes : Linked::Dropped;
            }
            int bucket;
            if (mode == 2u)
                bucket = depth < 0.0f ? 0x1FEF : depth < 0.5f ? truncate(depth * 15.0f) + 0x1FEA : depth < 1.0f ? truncate(depth * 15.0f) + 0x1FEF : 0x1FFE;
            else if (mode == 3u)
                bucket = depth < 0.0f ? 0x1FEA : depth < 1.0f ? truncate(depth * 3.0f) + 0x1FF3 : 0x1FF6;
            else if (mode == 0u)
            {
                return linkGifListMarker(key) ? Linked::Yes : Linked::Dropped;
            }
            else
                return Linked::Dropped;
            return linkMarker(key, bucket) ? Linked::Yes : Linked::Dropped;
        }

        Linked insert2d(uint64_t key, float depth) { return insert2d(key, peek32(addr::InsertMode), depth); }

        uint64_t newKey()
        {
            State &s = g_state;
            if (s.nextKey == 0u)
                s.nextKey = 1u;
            return (static_cast<uint64_t>(kMarkMagic) << 32) | s.nextKey++;
        }

        // ---- 0x120DE8 (vertex to the GS, ftoi4 on): the 2D view matrix, depth over the point's z, clamped at 0

        int32_t ftoi4(float v) { return ps2FpuCvtWS(v * 16.0f); }

        struct GsPoint
        {
            int32_t x = 0, y = 0, z = 0;
        };

        // Z of a PACKED XYZF2 / XYZF3 write: bits 4..27 of its third word (XYZ2 takes the whole word).
        uint32_t xyzfZ(uint32_t word) { return (word >> 4) & 0xFFFFFFu; }

        GsPoint xyzfPoint(GsPoint p)
        {
            p.z = static_cast<int32_t>(xyzfZ(static_cast<uint32_t>(p.z)));
            return p;
        }

        GsPoint toGs(const float m[16], float x, float y, float z)
        {
            const float q = 1.0f / z;
            float out[4];
            for (int i = 0; i < 3; ++i)
            {
                float acc = m[i] * x;
                acc = acc + m[4 + i] * y;
                acc = acc + m[8 + i] * z;
                out[i] = acc + m[12 + i];
            }
            out[2] = std::max(out[2] * q, 0.0f);
            for (int i = 0; i < 3; ++i)
                pokeFloat(kScratchpad + 0x50u + static_cast<uint32_t>(i) * 4u, q);
            return GsPoint{ftoi4(out[0]), ftoi4(out[1]), ftoi4(out[2])};
        }

        void viewMatrix(float m[16])
        {
            const uint32_t matrix = peek32(peek32(addr::View) + 0x460u);
            for (int i = 0; i < 16; ++i)
                m[i] = peekFloat(matrix + static_cast<uint32_t>(i) * 4u);
        }

        uint32_t halfColour(uint32_t rgba)
        {
            uint32_t out = 0;
            for (int c = 0; c < 4; ++c)
                out |= (((((rgba >> (c * 8)) & 0xFFu) + 1u) >> 1) & 0xFFu) << (c * 8);
            return out;
        }

        GsVertex vertex(const GsPoint &p, float s, float t, uint32_t rgba)
        {
            GsVertex v;
            v.x = static_cast<float>(p.x & 0xFFFF) / 16.0f;
            v.y = static_cast<float>(p.y & 0xFFFF) / 16.0f;
            v.z = static_cast<uint32_t>(p.z);
            v.s = s;
            v.t = t;
            v.q = 1.0f;
            v.rgba = rgba;
            return v;
        }

        // A GS sprite (PRIM 6): its two corners, drawn by the GS renderer as the GS draws a sprite.
        void spriteCorners(std::vector<GsVertex> &out, const GsPoint &p0, const GsPoint &p1, float s0, float t0, float s1, float t1,
                           uint32_t rgba)
        {
            out.push_back(vertex(p0, s0, t0, rgba));
            out.push_back(vertex(p1, s1, t1, rgba));
        }

        GsMaterial spriteMaterial(const Page &page, uint64_t alpha)
        {
            GsMaterial m;
            m.prim.type = GS_PRIM_SPRITE;
            m.prim.tme = true;
            m.prim.abe = true;
            m.prim.ctxt = true;
            m.tex0 = decodeTex0(page.tex0);
            m.tex1 = page.tex1;
            m.clamp = page.clamp;
            m.alpha = alpha;
            m.testFromTarget = true;
            m.texture = page.texture;
            m.frameSource = page.frameSource;
            m.sourceWidth = page.sourceWidth;
            m.sourceHeight = page.sourceHeight;
            m.dropped = page.dropped;
            return m;
        }

        // ---- 0x1388E8 (items, count, alpha index): the small 2D labels, two passes (an item's byte 0x24 is its pass, the
        // texture file's page of that number), sprites of 0x28-byte items into bucket 0x1FF2

        // ---- 0x1388E8 (items, count, alpha index): the small 2D labels, two passes (an item's byte 0x24 is its pass, the
        // texture file's page of that number), sprites of 0x28-byte items into bucket 0x1FF2

        void labels(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.labels;
            const uint32_t items = getRegU32(ctx, 4);
            const int32_t count = static_cast<int32_t>(getRegU32(ctx, 5));
            const uint32_t alphaIndex = getRegU32(ctx, 6);
            const uint32_t gameQwords = 12u + 5u * static_cast<uint32_t>(std::max(count, 0));
            ++stats.calls;
            if (count <= 0)
            {
                callOriginal(addr::Labels, rdram, ctx, runtime);
                return;
            }
            const uint32_t file = peek32(addr::TwoD + 0x4Cu);
            Page pages[2];
            bool used[2] = {false, false};
            for (int32_t i = 0; i < count; ++i)
            {
                const int8_t pass = static_cast<int8_t>(peek8(items + static_cast<uint32_t>(i) * 0x28u + 0x24u));
                if (pass == 0 || pass == 1)
                    used[pass] = true;
            }
            for (uint32_t pass = 0; pass < 2u; ++pass)
                if (used[pass] && !page(file, pass, pages[pass], stats))
                {
                    ++stats.toGs;
                    callOriginal(addr::Labels, rdram, ctx, runtime);
                    return;
                }
            float m[16];
            viewMatrix(m);
            const float z = peekFloat(addr::TwoD + 0x68u);
            const uint64_t alpha = peek64(addr::AlphaTable + alphaIndex * 8u);
            std::vector<std::vector<Sprite>> sprites;
            std::vector<GsVertex> triangles;
            for (uint32_t pass = 0; pass < 2u; ++pass)
            {
                if (!used[pass])
                    continue;
                std::vector<Sprite> &list = sprites.emplace_back();
                for (int32_t i = 0; i < count; ++i)
                {
                    const uint32_t item = items + static_cast<uint32_t>(i) * 0x28u;
                    if (static_cast<int8_t>(peek8(item + 0x24u)) != static_cast<int8_t>(pass))
                        continue;
                    const float x = peekFloat(item), y = peekFloat(item + 4u);
                    const GsPoint p0 = toGs(m, x, y, z);
                    const GsPoint p1 = toGs(m, x + peekFloat(item + 0x1Cu) + 1.0f, y + peekFloat(item + 0x20u) + 1.0f, z);
                    if (((p0.x | p0.y | p1.x | p1.y) & 0xFFFF0000) != 0)
                        continue;
                    Sprite sp;
                    sp.rgba = halfColour(peek32(item + 0x18u));
                    sp.s0 = peekFloat(item + 8u);
                    sp.t0 = peekFloat(item + 0xCu);
                    sp.s1 = peekFloat(item + 0x10u);
                    sp.t1 = peekFloat(item + 0x14u);
                    sp.x0 = p0.x, sp.y0 = p0.y, sp.z0 = p0.z, sp.x1 = p1.x, sp.y1 = p1.y, sp.z1 = p1.z;
                    list.push_back(sp);
                }
                if (list.empty())
                    continue;
                triangles.clear();
                for (const Sprite &sp : list)
                    spriteCorners(triangles, xyzfPoint(GsPoint{sp.x0, sp.y0, sp.z0}), xyzfPoint(GsPoint{sp.x1, sp.y1, sp.z1}), sp.s0, sp.t0, sp.s1, sp.t1, sp.rgba);
                const uint64_t key = newKey();
                drawKeyed(key, spriteMaterial(pages[pass], alpha), triangles.data(),
                                                               static_cast<uint32_t>(triangles.size()));
                if (!linkMarker(key, kLabelBucket))
                {
                    discard(key);
                    continue;
                }
                stats.sprites += list.size();
                ++stats.markers;
            }
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        void word4(const R5900Context *ctx, int reg, uint32_t out[4]) { std::memcpy(out, &ctx->r[reg], 16); }

        GsVertex packedVertex(uint32_t rgba[4], uint32_t xyz[4])
        {
            GsVertex v;
            v.x = static_cast<float>(xyz[0] & 0xFFFFu) / 16.0f;
            v.y = static_cast<float>(xyz[1] & 0xFFFFu) / 16.0f;
            v.z = xyzfZ(xyz[2]);
            v.rgba = (rgba[0] & 0xFFu) | ((rgba[1] & 0xFFu) << 8) | ((rgba[2] & 0xFFu) << 16) | ((rgba[3] & 0xFFu) << 24);
            return v;
        }

        // ---- 0x11EA80 (mode, string, argument): the text renderer. Mode 0 measures (the text state's cursor moves, nothing
        // drawn), else it draws (mode < 0: the cursor placed by the text state first); mode & 7 picks the insertion (2 the
        // in-order GIF list 0x10E1C8, 4 a bucket by layer 0x10E068, else the text layers 0x10DF30), the text state's byte 6
        // the layer. Glyphs are REGLIST sprites (PRIM, ST, RGBAQ, XYZF3, ST, XYZF2) after A+D writes of TEX2_2 (colour:
        // one of the font's CLUTs) and ALPHA_2; a scratchpad packet is inserted when it fills and at the end. Codes 0x23 ..
        // 0x25 go to the game's own formatter 0x11CBC8 (no packet: it formats into the call's buffer and changes the state),
        // which may ask for an ALPHA (1) or TEX2 (2) write. The call frame (the formatter takes pointers into it) is laid
        // out on the guest stack as the game's.

        // The packet the game builds in a scratchpad half, by byte offsets from its start (0x11DDD8's bookkeeping): the
        // cursor, the limit, the open GIF tag and its kind (0 none, 1 A+D, 2 REGLIST).
        struct TextRun
        {
            uint32_t cursor = 0, limit = 0, tag = 0, insert = 0;
            int kind = 0;
            uint32_t adCount = 0;
            std::vector<TextWrite> writes;
            std::vector<TextPacket> packets; // inserted, in the order the game inserts them
        };

        constexpr uint32_t kTextStateSize = 0x68u;
        constexpr uint32_t kTextGlobalsSize = 0xC00u;  // the state and the formatter's tables around it
        constexpr uint32_t kPacketLimit = 0x1F40u;
        constexpr uint64_t kGlyphTag = 0x6400000000008000ull, kGlyphRegs = 0x42C120ull;

        struct TextCall
        {
            uint32_t frame = 0, c = 0, buffer = 0;
            int32_t mode = 0;
            bool dry = false;
            TextRun run;
        };

        float f(uint32_t address) { return peekFloat(address); }
        void setF(uint32_t address, float v) { pokeFloat(address, v); }

        // 0x11AAF8 (colour, 128): the float colour times 128, to integers, each at most 255, as RGBA bytes.
        uint32_t textColour(uint32_t colour)
        {
            uint32_t out = 0;
            for (int i = 0; i < 4; ++i)
            {
                int32_t v = ps2FpuCvtWS(ps2_fmul(f(colour + static_cast<uint32_t>(i) * 4u), 128.0f));
                v = std::min(v, 255);
                out |= (static_cast<uint32_t>(v) & 0xFFu) << (i * 8);
            }
            return out;
        }

        uint32_t zWord(float z)
        {
            if (z >= 2147483648.0f)
                return (static_cast<uint32_t>(ps2FpuCvtWS(ps2_fsub(z, 2147483648.0f))) | 0x80000000u) >> 4;
            return static_cast<uint32_t>(ps2FpuCvtWS(z)) >> 4;
        }

        // 0x11E068 (call, state): the state's cursor through the 2D view to the GS (times 16), the call's corners.
        void textPlace(uint32_t c)
        {
            const uint32_t t = addr::TextState;
            float m[16];
            viewMatrix(m);
            const float x = f(t + 0x10u), y = f(t + 0x14u), z = f(t + 0x18u);
            const float q = 1.0f / z;
            float out[3];
            for (int i = 0; i < 3; ++i)
            {
                float acc = m[i] * x;
                acc = acc + m[4 + i] * y;
                acc = acc + m[8 + i] * z;
                out[i] = acc + m[12 + i];
            }
            out[2] = std::max(out[2] * q, 0.0f);
            for (int i = 0; i < 3; ++i)
                pokeFloat(kScratchpad + 0x50u + static_cast<uint32_t>(i) * 4u, q);
            for (int i = 0; i < 3; ++i)
                setF(t + 0x30u + static_cast<uint32_t>(i) * 4u, out[i] * 16.0f);
            poke32(t + 0x3Cu, 0u);
            const float px = f(t + 0x30u), py = f(t + 0x34u);
            setF(c + 0x0u, px);
            setF(c + 0x4u, py);
            poke32(c + 0x40u, zWord(f(t + 0x38u)));
            setF(c + 0x8u, ps2_fadd(px, f(t + 0x48u)));
            setF(c + 0xCu, ps2_fadd(py, f(t + 0x4Cu)));
            poke16(c + 0x4Cu, static_cast<uint16_t>(ps2FpuCvtWS(f(t + 0x60u))));
        }

        // 0x11DD68: the open REGLIST tag closed (0), or what is open: nothing (1), an empty REGLIST tag (2), an A+D tag (3).
        int textClose(TextRun &r, uint32_t c)
        {
            const uint16_t glyphs = peek16(c + 0x44u);
            if (glyphs != 0u)
            {
                poke16(c + 0x44u, 0u);
                r.kind = 0;
                return 0;
            }
            if (r.kind == 0)
                return 1;
            return r.kind == 1 ? 3 : 2;
        }

        void textInsert(TextCall &call);

        // 0x11DDD8 + an A+D register (0x11DF40 TEX2_2, 0x11DFC8 ALPHA_2): a new packet when none is open, else the open A+D
        // tag one longer or a new one.
        void textAd(TextCall &call, uint32_t reg, uint64_t value)
        {
            TextRun &r = call.run;
            const uint32_t c = call.c;
            int out = 0;
            if (peek16(c + 0x46u) == 0u)
            {
                r.kind = 0;
                r.limit = kPacketLimit;
                r.cursor = 16u;
                r.writes.clear();
                r.insert = 0;
            }
            else
            {
                const int k = textClose(r, c);
                if (k == 2)
                {
                    out -= 1;
                    r.cursor = r.tag;
                    r.kind = 0;
                }
                else if (k != 3)
                    r.kind = 0;
            }
            if (r.kind == 0)
            {
                out += 1;
                r.tag = r.cursor;
                r.kind = 1;
                r.cursor += 16u;
            }
            poke16(c + 0x46u, static_cast<uint16_t>(peek16(c + 0x46u) + out));
            TextWrite w;
            w.reg = reg;
            w.w[0] = value;
            r.writes.push_back(w);
            r.cursor += 16u;
            poke16(c + 0x46u, static_cast<uint16_t>(peek16(c + 0x46u) + 1u));
        }

        void textTex2(TextCall &call)
        {
            const uint32_t t = addr::TextState;
            textAd(call, 0x17u, peek64(addr::TextTex2 + (peek8(t) * 16u + peek8(t + 1u)) * 8u));
        }

        void textAlpha(TextCall &call)
        {
            const uint32_t t = addr::TextState;
            const uint32_t index = peek8(t + 5u);
            textAd(call, 0x43u, peek64(addr::TextAlphas + index * 8u));
            poke32(t + 0x58u, textColour(t + 0x20u));
            if (peek8(t + 5u) == 0u)
                poke8(t + 0x5Bu, 0x80u);
        }

        // 0x11EA10 (call, state, what the formatter asked for).
        void textState(TextCall &call, uint32_t what)
        {
            if (what == 1u)
                textAlpha(call);
            else if (what == 2u)
                textTex2(call);
        }

        uint32_t textInsertion(int32_t mode)
        {
            const int32_t kind = mode & 7;
            return kind == 2 ? addr::InsertList : kind == 4 ? addr::InsertLayer : addr::InsertText;
        }

        // The packet inserted (the game's insertion through the call's +0x48 with the state's layer).
        void textFlush(TextCall &call)
        {
            TextPacket packet;
            packet.insert = textInsertion(call.mode);
            packet.layer = peek8(addr::TextState + 6u);
            packet.writes = std::move(call.run.writes);
            call.run.writes.clear();
            call.run.packets.push_back(std::move(packet));
            textInsert(call);
        }

        // 0x11E740 (buffer, call, state): a run measured, the cursor moved over it.
        void textMeasure(TextCall &call)
        {
            const uint32_t c = call.c, t = addr::TextState;
            if (peek32(c + 0x40u) == 0u)
                textPlace(c);
            const float spacing = f(c + 0x10u);
            const bool spaced = spacing != 0.0f;
            const float advance = f(t + 0x50u);
            const float kernScale = f(t + 8u);
            const bool kerned = peek8(t + 4u) != 0u;
            float x = f(t + 0x10u);
            for (uint32_t at = call.buffer;; ++at)
            {
                const uint8_t code = peek8(at);
                if (code == 0u)
                    break;
                if (code == 0x0Au)
                {
                    if (f(c + 0x58u) < x)
                        setF(c + 0x58u, x);
                    poke32(c + 0x54u, 0u);
                    setF(t + 0x10u, f(c + 0x30u));
                    setF(t + 0x14u, ps2_fadd(f(t + 0x14u), f(t + 0x54u)));
                    textPlace(c);
                    x = f(t + 0x10u);
                    continue;
                }
                if (kerned)
                    x = ps2_fadd(x, ps2_fmul(static_cast<float>(peek8(peek32(c + 0x1Cu) + code * 2u + 1u)), kernScale));
                else
                    x = ps2_fadd(x, advance);
                if (spaced)
                {
                    x = ps2_fadd(x, spacing);
                    poke32(c + 0x54u, 1u);
                }
            }
            setF(t + 0x10u, x);
        }

        void textGlyph(TextCall &call, uint32_t code, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
        {
            const uint32_t c = call.c, t = addr::TextState;
            poke32(c + 0x3Cu, peek32(c + 0x3Cu) + 1u);
            const uint32_t st = peek32(c + 0x18u) + code * 16u;
            const uint64_t z = peek32(c + 0x40u);
            TextWrite w;
            w.reg = kGlyph;
            w.w[0] = 0x256u;
            w.w[1] = peek64(st);
            w.w[2] = peek64(t + 0x58u);
            w.w[3] = (static_cast<uint64_t>(x0) & 0xFFFFu) | ((static_cast<uint64_t>(y0) & 0xFFFFu) << 16) | (z << 32);
            w.w[4] = peek64(st + 8u);
            w.w[5] = (static_cast<uint64_t>(x1) & 0xFFFFu) | ((static_cast<uint64_t>(y1) & 0xFFFFu) << 16) | (z << 32);
            call.run.writes.push_back(w);
            call.run.cursor += 0x30u;
            poke16(c + 0x44u, static_cast<uint16_t>(peek16(c + 0x44u) + 1u));
            poke16(c + 0x46u, static_cast<uint16_t>(peek16(c + 0x46u) + 3u));
        }

        // 0x11E160 (buffer, call, state): a run of glyphs drawn, the cursor moved over it.
        void textDraw(TextCall &call)
        {
            const uint32_t c = call.c, t = addr::TextState;
            TextRun &r = call.run;
            if (peek32(c + 0x40u) == 0u)
                textPlace(c);
            const float spacing = f(c + 0x10u);
            const float spacing16 = ps2_fmul(spacing, 16.0f);
            bool spaced = spacing != 0.0f;
            const float advance = f(t + 0x40u), worldAdvance = f(t + 0x50u), kernScale = f(t + 8u);
            float x0 = f(c + 0x0u), y0f = f(c + 0x4u), x1 = f(c + 0x8u), y1f = f(c + 0xCu), world = f(t + 0x10u);
            const bool kerned = peek8(t + 4u) != 0u;
            uint32_t at = call.buffer;
            if (peek8(at) == 0u)
                return;
            while (true)
            {
                if (peek16(c + 0x46u) == 0u)
                {
                    textTex2(call);
                    textAlpha(call);
                    r.tag = r.cursor;
                    r.kind = 2;
                    r.cursor += 16u;
                    poke16(c + 0x44u, 0u);
                    poke16(c + 0x46u, static_cast<uint16_t>(peek16(c + 0x46u) + 1u));
                }
                else if (r.kind == 1)
                {
                    r.tag = r.cursor;
                    r.kind = 2;
                    r.cursor += 16u;
                    poke16(c + 0x44u, 0u);
                    poke16(c + 0x46u, static_cast<uint16_t>(peek16(c + 0x46u) + 1u));
                }
                int32_t y0 = ps2FpuCvtWS(y0f), y1 = ps2FpuCvtWS(y1f);
                const uint32_t accented = peek8(peek32(c + 0x14u) + 0x19u);
                const int32_t offset = static_cast<int16_t>(peek16(c + 0x4Cu));
                const bool shifted = offset != 0;
                int32_t raised0 = y0 - offset, raised1 = y1 - offset, lowered0 = y0 + offset, lowered1 = y1 + offset;
                if (!shifted)
                    raised0 = lowered0 = y0, raised1 = lowered1 = y1;
                bool full = false;
                if (((static_cast<uint32_t>(y0) | static_cast<uint32_t>(lowered1)) & 0xFFFF0000u) != 0u)
                {
                    while (peek8(at) != 0u)
                        ++at;
                    break;
                }
                for (uint8_t code = peek8(at); code != 0u; code = peek8(++at))
                {
                    if (r.limit - r.cursor < 6u)
                    {
                        full = true;
                        break;
                    }
                    float kernAdvance = 0.0f;
                    bool drawn = false;
                    if (code == 0x20u)
                    {
                        if (kerned)
                            kernAdvance = ps2_fmul(static_cast<float>(peek8(peek32(c + 0x1Cu) + 0x41u)), kernScale);
                        drawn = true;
                    }
                    else if (code == 0x0Au)
                    {
                        setF(t + 0x10u, f(c + 0x30u));
                        setF(t + 0x14u, ps2_fadd(f(t + 0x14u), f(t + 0x54u)));
                        poke32(c + 0x54u, 0u);
                        textPlace(c);
                        x0 = f(c + 0x0u);
                        y0f = f(c + 0x4u);
                        y1f = f(c + 0xCu);
                        y0 = ps2FpuCvtWS(y0f);
                        y1 = ps2FpuCvtWS(y1f);
                        x1 = f(c + 0x8u);
                        if (shifted)
                        {
                            const int32_t o = static_cast<int16_t>(peek16(c + 0x4Cu));
                            lowered1 = y1 + o, raised0 = y0 - o, raised1 = y1 - o, lowered0 = y0 + o;
                        }
                        else
                            raised0 = lowered0 = y0, raised1 = lowered1 = y1;
                        world = f(t + 0x10u);
                        continue;
                    }
                    else
                    {
                        int32_t gx0 = ps2FpuCvtWS(x0), gx1 = ps2FpuCvtWS(x1);
                        if (kerned)
                        {
                            const uint32_t k = peek32(c + 0x1Cu) + code * 2u;
                            const float shift = ps2_fmul(static_cast<float>(static_cast<int32_t>(peek8(k)) << 4), kernScale);
                            kernAdvance = ps2_fmul(static_cast<float>(peek8(k + 1u)), kernScale);
                            const int32_t dx = ps2FpuCvtWS(shift);
                            gx1 -= dx;
                            gx0 -= dx;
                        }
                        if (((static_cast<uint32_t>(gx0) | static_cast<uint32_t>(gx1)) & 0xFFFF0000u) == 0u)
                        {
                            int32_t gy0 = y0, gy1 = y1;
                            if (shifted)
                            {
                                const int8_t how = static_cast<int8_t>(peek8(addr::GlyphShift + code));
                                if (how > 0)
                                    gy0 = raised0, gy1 = raised1;
                                else if (how < 0 && accented != 0u)
                                    gy0 = lowered0, gy1 = lowered1;
                            }
                            textGlyph(call, code, gx0, gy0, gx1, gy1);
                            if (code >= 0xC0u && accented != 0u)
                                if (const uint8_t accent = peek8(peek32(addr::Accents) + (code - 0xC0u)); accent != 0u)
                                    textGlyph(call, accent, gx0, y0, gx1, y1);
                        }
                        drawn = true;
                    }
                    if (drawn)
                    {
                        if (kerned)
                        {
                            world = ps2_fadd(world, kernAdvance);
                            const float a = static_cast<float>(ps2FpuCvtWS(ps2_fmul(kernAdvance, 16.0f)));
                            x1 = ps2_fadd(x1, a);
                            x0 = ps2_fadd(x0, a);
                        }
                        else
                        {
                            x0 = ps2_fadd(x0, advance);
                            x1 = ps2_fadd(x1, advance);
                            world = ps2_fadd(world, worldAdvance);
                        }
                        if (spaced)
                        {
                            world = ps2_fadd(world, spacing);
                            x0 = ps2_fadd(x0, spacing16);
                            poke32(c + 0x54u, 1u);
                            x1 = ps2_fadd(x1, spacing16);
                        }
                    }
                }
                if (!full && r.limit - r.cursor < 3u)
                    full = true;
                if (!full)
                    break;
                if (peek16(c + 0x44u) != 0u)
                {
                    textClose(r, c);
                    textFlush(call);
                    poke16(c + 0x46u, 0u);
                }
                if (peek8(at) == 0u)
                    break;
            }
            setF(c + 0x0u, x0);
            setF(c + 0x4u, y0f);
            setF(t + 0x30u, x0);
            setF(t + 0x34u, y0f);
            setF(c + 0xCu, y1f);
            setF(c + 0x8u, x1);
            setF(t + 0x10u, world);
        }

        // 0x11E898 (buffer, call, state): the last packet inserted, the cursor where the text ends.
        void textEnd(TextCall &call)
        {
            const uint32_t c = call.c, t = addr::TextState;
            TextRun &r = call.run;
            if (peek16(c + 0x44u) != 0u)
            {
                textClose(r, c);
                textFlush(call);
                poke16(c + 0x46u, 0u);
            }
            else if (peek32(c + 0x3Cu) != 0u && r.kind == 1)
                textFlush(call);
            if (peek32(c + 0x54u) != 0u)
            {
                setF(t + 0x10u, ps2_fsub(f(t + 0x10u), f(c + 0x10u)));
                poke32(c + 0x40u, 0u);
            }
            if (peek32(c + 0x40u) == 0u)
                textPlace(c);
        }

        // 0x11E9B0: the end of a measure, the widest line kept.
        void textMeasureEnd(TextCall &call)
        {
            const uint32_t c = call.c, t = addr::TextState;
            if (f(t + 0x10u) < f(c + 0x58u))
                setF(t + 0x10u, f(c + 0x58u));
            if (peek32(c + 0x54u) != 0u)
            {
                setF(t + 0x10u, ps2_fsub(f(t + 0x10u), f(c + 0x10u)));
                poke32(c + 0x40u, 0u);
            }
            textPlace(c);
        }

        void textRunBuffer(TextCall &call)
        {
            if (call.mode != 0)
                textDraw(call);
            else
                textMeasure(call);
        }

        // The whole call on the guest stack frame the game's would use; false: the formatter left the call (not seen).
        void textCall(TextCall &call, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t string, uint32_t argument)
        {
            State &s = g_state;
            const uint32_t t = addr::TextState;
            const uint32_t sp = getRegU32(ctx, 29) - 0x4D0u;
            call.frame = sp;
            call.c = sp + 0x410u;
            call.buffer = sp + 0x10u;
            const uint32_t c = call.c;
            poke32(sp, string);
            poke32(sp + 4u, argument);
            const uint32_t font = peek8(t);
            poke32(c + 0x14u, addr::FontDescs + font * 28u);
            poke32(c + 0x18u, peek32(addr::FontSt + font * 4u));
            poke32(c + 0x1Cu, peek32(addr::FontKerning + font * 4u));
            poke64(c + 0x38u, peek64(t + 0x18u));
            poke64(c + 0x30u, peek64(t + 0x10u));
            poke32(c + 0x28u, 0u);
            poke32(c + 0x2Cu, 0u);
            poke16(c + 0x44u, 0u);
            poke16(c + 0x46u, 0u);
            poke32(c + 0x3Cu, 0u);
            poke32(c + 0x10u, 0u);
            poke32(c + 0x50u, 0u);
            poke32(c + 0x54u, 0u);
            float scale = 1.0f;
            if (peek32(peek32(addr::ScreenMode) + 0x50u) != 0u)
            {
                const uint32_t bits = 0x3F4DB9CCu;
                float k;
                std::memcpy(&k, &bits, 4);
                scale = ps2_fmul(scale, k);
            }
            setF(c + 0x5Cu, scale);
            if (call.mode <= 0)
            {
                textPlace(c);
                call.mode = -call.mode;
            }
            else
            {
                const float px = f(t + 0x30u), py = f(t + 0x34u);
                setF(c + 0x0u, px);
                setF(c + 0x4u, py);
                poke32(c + 0x40u, zWord(f(t + 0x38u)));
                setF(c + 0x8u, ps2_fadd(px, f(t + 0x48u)));
                setF(c + 0xCu, ps2_fadd(py, f(t + 0x4Cu)));
                poke16(c + 0x4Cu, static_cast<uint16_t>(ps2FpuCvtWS(f(t + 0x60u))));
            }
            poke32(c + 0x60u, call.buffer);
            poke64(call.buffer, 0u);
            if (call.mode != 0)
            {
                textState(call, 1u);
                textState(call, 2u);
            }
            else
            {
                const uint32_t bits = 0xCCBEBC20u;
                float v;
                std::memcpy(&v, &bits, 4);
                setF(c + 0x58u, v);
            }
            for (;;)
            {
                const uint32_t str = peek32(sp);
                const uint8_t code = peek8(str);
                poke32(sp, str + 1u);
                if (code == 0u)
                    break;
                if (code < 0x23u || code >= 0x26u)
                {
                    const uint32_t out = peek32(c + 0x60u);
                    poke8(out, code);
                    poke32(c + 0x60u, out + 1u);
                    continue;
                }
                if (peek8(call.buffer) != 0u)
                {
                    poke8(peek32(c + 0x60u), 0u);
                    textRunBuffer(call);
                    poke32(c + 0x60u, call.buffer);
                    poke64(call.buffer, 0u);
                }
                poke32(sp, peek32(sp) - 1u);
                const uint32_t savedSp = getRegU32(ctx, 29), savedRa = getRegU32(ctx, 31);
                const uint32_t savedPc = ctx->pc;
                setRegU32(ctx, 29, sp);
                setRegU32(ctx, 4, sp);
                setRegU32(ctx, 5, c + 0x60u);
                setRegU32(ctx, 6, sp + 4u);
                setRegU32(ctx, 7, c);
                setRegU32(ctx, 8, t);
                setRegU32(ctx, 31, addr::TextFormatReturn);
                ctx->pc = addr::TextFormat;
                runGuest(fn::TextFormat, rdram, ctx, runtime);
                const uint32_t what = getRegU32(ctx, 2);
                setRegU32(ctx, 29, savedSp);
                setRegU32(ctx, 31, savedRa);
                ctx->pc = savedPc;
                if (what != 0u && call.mode != 0)
                    textState(call, what);
            }
            poke8(peek32(c + 0x60u), 0u);
            if (peek8(call.buffer) != 0u)
                textRunBuffer(call);
            if (call.mode != 0)
                textEnd(call);
            else
                textMeasureEnd(call);
        }

        bool linkTextMarker(uint64_t key, uint32_t insert, uint32_t layer)
        {
            if (insert == addr::InsertList)
                return linkGifListMarker(key);
            int32_t l = static_cast<int32_t>(layer);
            if (insert == addr::InsertText)
            {
                l -= 1;
                l = l < 0 ? 0 : l >= 4 ? 3 : l;
                return linkMarker(key, 0x1FF3 + l);
            }
            l = l < 0 ? 0 : l >= 255 ? 255 : l;
            return linkMarker(key, ps2FpuCvtWS(ps2_fmul(ps2_fmul(static_cast<float>(l), 8191.0f), 0.00390625f)));
        }

        GsVertex glyphVertex(uint64_t st, uint64_t rgbaq, uint64_t xyz)
        {
            GsVertex v;
            v.x = static_cast<float>(xyz & 0xFFFFu) / 16.0f;
            v.y = static_cast<float>((xyz >> 16) & 0xFFFFu) / 16.0f;
            v.z = static_cast<uint32_t>(xyz >> 32) & 0xFFFFFFu;
            uint32_t bits = static_cast<uint32_t>(st);
            std::memcpy(&v.s, &bits, 4);
            bits = static_cast<uint32_t>(st >> 32);
            std::memcpy(&v.t, &bits, 4);
            bits = static_cast<uint32_t>(rgbaq >> 32);
            std::memcpy(&v.q, &bits, 4);
            v.rgba = static_cast<uint32_t>(rgbaq);
            return v;
        }

        // A packet's glyphs drawn at a marker: batches split where TEX2 or ALPHA changes; false: a texture missing (the
        // whole text then goes to the GS).
        bool textMaterials(const TextPacket &packet, uint64_t &tex2, uint64_t &alpha, std::vector<std::pair<GsMaterial, std::vector<GsVertex>>> &out)
        {
            State &s = g_state;
            for (const TextWrite &w : packet.writes)
            {
                if (w.reg == 0x17u)
                {
                    tex2 = w.w[0];
                    continue;
                }
                if (w.reg == 0x43u)
                {
                    alpha = w.w[0];
                    continue;
                }
                if (w.reg != kGlyph)
                    continue;
                if (out.empty() || out.back().first.alpha != alpha || out.back().first.tex0.cbp != ((tex2 >> 37) & 0x3FFFu))
                {
                    Page p;
                    if (!page(addr::FontFile, 0u, p, s.text, static_cast<uint32_t>((tex2 >> 37) & 0x3FFFu)))
                        return false;
                    p.tex0 = (p.tex0 & ~kTex2Fields) | (tex2 & kTex2Fields);
                    out.emplace_back(spriteMaterial(p, alpha), std::vector<GsVertex>{});
                }
                out.back().second.push_back(glyphVertex(w.w[1], w.w[2], w.w[3]));
                out.back().second.push_back(glyphVertex(w.w[4], w.w[2], w.w[5]));
            }
            return true;
        }

        void textInsert(TextCall &call)
        {
            State &s = g_state;
            if (call.dry)
                return;
            const TextPacket &packet = call.run.packets.back();
            std::vector<std::pair<GsMaterial, std::vector<GsVertex>>> batches;
            uint64_t tex2 = 0, alpha = 0;
            for (const TextPacket &p : call.run.packets)
                if (&p != &packet)
                    for (const TextWrite &w : p.writes)
                    {
                        if (w.reg == 0x17u)
                            tex2 = w.w[0];
                        if (w.reg == 0x43u)
                            alpha = w.w[0];
                    }
            if (!textMaterials(packet, tex2, alpha, batches))
            {
                ++s.text.toGs;
                return;
            }
            const uint64_t key = newKey();
            size_t glyphs = 0;
            for (auto &[material, vertices] : batches)
            {
                drawKeyed(key, material, vertices.data(), static_cast<uint32_t>(vertices.size()));
                glyphs += vertices.size() / 2u;
            }
            if (!linkTextMarker(key, packet.insert, packet.layer))
            {
                discard(key);
                return;
            }
            s.text.sprites += glyphs;
            ++s.text.markers;
        }

        void text(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.text;
            ++stats.calls;
            const int32_t mode = static_cast<int32_t>(getRegU32(ctx, 4));
            const uint32_t string = getRegU32(ctx, 5), argument = getRegU32(ctx, 6);
            Page font;
            if (mode != 0 && (!page(addr::FontFile, 0u, font, stats)))
            {
                ++stats.toGs;
                callOriginal(addr::Text, rdram, ctx, runtime);
                return;
            }
            TextCall call;
            call.mode = mode;
            textCall(call, rdram, ctx, runtime, string, argument);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- the quadword words of the packets a builder links into a bucket, for check mode

        using Qword = std::array<uint32_t, 4>;


        GsMaterial flatMaterial(GSPrimType type, uint32_t primBits, uint64_t alpha)
        {
            GsMaterial m;
            m.prim.type = type;
            m.prim.iip = (primBits & 0x8u) != 0u;
            m.prim.abe = (primBits & 0x40u) != 0u;
            m.prim.aa1 = (primBits & 0x80u) != 0u;
            m.prim.ctxt = (primBits & 0x200u) != 0u;
            m.alpha = alpha;
            m.testFromTarget = true;
            return m;
        }

        uint64_t reg64(const R5900Context *ctx, int reg)
        {
            return getRegU32(ctx, reg) | (static_cast<uint64_t>(ctx->r[reg].uw[1]) << 32);
        }

        // ---- 0x124C80 (xyz0, xyz1, xyz2 pointers to packed XYZ2 quadwords, a3 / t0 / t1 their RGBAQ quadwords, t2 ALPHA_2,
        // f12 the depth): one Gouraud-shaded blended triangle, untextured, inserted through 0x120978

        void triangle(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.triangles;
            ++stats.calls;
            uint32_t xyz[3][4], rgba[3][4];
            for (int i = 0; i < 3; ++i)
            {
                const uint32_t at = getRegU32(ctx, 4 + i);
                for (int w = 0; w < 4; ++w)
                    xyz[i][w] = peek32(at + static_cast<uint32_t>(w) * 4u);
                word4(ctx, 7 + i, rgba[i]);
            }
            const uint64_t key = newKey();
            const bool drawn = (xyz[2][3] & 0x8000u) == 0u;
            if (drawn)
            {
                GsMaterial m;
                m.prim.type = GS_PRIM_TRIANGLE;
                m.prim.iip = true;
                m.prim.abe = true;
                m.prim.ctxt = true;
                m.alpha = getRegU32(ctx, 10) | (static_cast<uint64_t>(ctx->r[10].uw[1]) << 32);
                m.testFromTarget = true;
                const GsVertex v[3] = {packedVertex(rgba[0], xyz[0]), packedVertex(rgba[1], xyz[1]), packedVertex(rgba[2], xyz[2])};
                drawKeyed(key, m, v, 3u);
            }
            const Linked linked = insert2d(key, ctx->f[12]);
            if (linked != Linked::Yes && drawn)
                discard(key);
            if (linked == Linked::NotHere)
            {
                ++stats.toGs;
                callOriginal(addr::Triangle, rdram, ctx, runtime);
                return;
            }
            if (linked == Linked::Yes && drawn)
            {
                ++stats.sprites;
                ++stats.markers;
            }
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x123340 (a0 -> the corner (x, y, z, w), a1 RGBA, a2 ALPHA_2 (0: 0x2A, alpha byte 0x80), f12 / f13 the size):
        // an untextured blended sprite (PRIM 0x246), inserted through 0x120978 at the corners' mean Q times w (-w when w < 0)

        void quad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.quads;
            ++stats.calls;
            const uint32_t p = getRegU32(ctx, 4);
            uint32_t rgba = getRegU32(ctx, 5);
            uint64_t alpha = reg64(ctx, 6);
            if (alpha == 0u)
            {
                alpha = 0x2Au;
                rgba = (rgba & 0x00FFFFFFu) | 0x80000000u;
            }
            const float dx = ctx->f[12], dy = ctx->f[13];
            const float x = peekFloat(p), y = peekFloat(p + 4u), z = peekFloat(p + 8u), w = peekFloat(p + 12u);
            float m[16];
            viewMatrix(m);
            const GsPoint p0 = toGs(m, x, y, z);
            const float q0 = peekFloat(kScratchpad + 0x58u);
            const GsPoint p1 = toGs(m, x + dx, y + dy, z + 0.0f);
            const float q1 = peekFloat(kScratchpad + 0x58u);
            float depth = (q0 + q1) * 0.5f;
            depth = w < 0.0f ? -w : depth * w;
            const uint32_t colour[4] = {rgba & 0xFFu, (rgba >> 8) & 0xFFu, (rgba >> 16) & 0xFFu, rgba >> 24};
            const uint64_t key = newKey();
            std::vector<GsVertex> corners;
            spriteCorners(corners, xyzfPoint(p0), xyzfPoint(p1), 0.0f, 0.0f, 0.0f, 0.0f, colour[0] | (colour[1] << 8) | (colour[2] << 16) | (colour[3] << 24));
            drawKeyed(key, flatMaterial(GS_PRIM_SPRITE, 0x246u, alpha), corners.data(),
                                                           static_cast<uint32_t>(corners.size()));
            const Linked linked = insert2d(key, depth);
            if (linked != Linked::Yes)
                discard(key);
            if (linked == Linked::NotHere)
            {
                ++stats.toGs;
                callOriginal(addr::Quad, rdram, ctx, runtime);
                return;
            }
            if (linked == Linked::Yes)
            {
                ++stats.sprites;
                ++stats.markers;
            }
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x1223D0 (a0 / a1 -> the ends as packed XYZ2 quadwords, a2 RGBA, a3 ALPHA_2, f12 the depth): one
        // antialiased blended line (PRIM 0x2C1), inserted through 0x120978

        void line(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.lines;
            ++stats.calls;
            uint32_t xyz[2][4];
            for (int i = 0; i < 2; ++i)
                for (int w = 0; w < 4; ++w)
                    xyz[i][w] = peek32(getRegU32(ctx, 4 + i) + static_cast<uint32_t>(w) * 4u);
            const uint32_t rgba = getRegU32(ctx, 6);
            const uint64_t alpha = reg64(ctx, 7);
            const uint64_t key = newKey();
            const bool drawn = (xyz[1][3] & 0x8000u) == 0u;
            if (drawn)
            {
                GsVertex ends[2];
                for (int i = 0; i < 2; ++i)
                {
                    ends[i].x = static_cast<float>(xyz[i][0] & 0xFFFFu) / 16.0f;
                    ends[i].y = static_cast<float>(xyz[i][1] & 0xFFFFu) / 16.0f;
                    ends[i].z = xyzfZ(xyz[i][2]);
                    ends[i].rgba = rgba;
                }
                drawKeyed(key, flatMaterial(GS_PRIM_LINE, 0x2C1u, alpha), ends, 2u);
            }
            const Linked linked = insert2d(key, ctx->f[12]);
            if (linked != Linked::Yes && drawn)
                discard(key);
            if (linked == Linked::NotHere)
            {
                ++stats.toGs;
                callOriginal(addr::Line, rdram, ctx, runtime);
                return;
            }
            if (linked == Linked::Yes && drawn)
            {
                ++stats.sprites;
                ++stats.markers;
            }
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x1220C0 (a0 / a1 -> the ends as packed XYZ2 quadwords, a2 / a3 their RGBAQ quadwords, t0 ALPHA_2, f12 the
        // depth): one antialiased Gouraud-shaded blended line (PRIM 0x2C9), inserted through 0x120978

        void shadedLine(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.shadedLines;
            ++stats.calls;
            uint32_t xyz[2][4], rgba[2][4];
            for (int i = 0; i < 2; ++i)
            {
                for (int w = 0; w < 4; ++w)
                    xyz[i][w] = peek32(getRegU32(ctx, 4 + i) + static_cast<uint32_t>(w) * 4u);
                word4(ctx, 6 + i, rgba[i]);
            }
            const uint64_t alpha = reg64(ctx, 8);
            const uint64_t key = newKey();
            const bool drawn = (xyz[1][3] & 0x8000u) == 0u;
            if (drawn)
            {
                GsVertex ends[2];
                for (int i = 0; i < 2; ++i)
                    ends[i] = packedVertex(rgba[i], xyz[i]);
                drawKeyed(key, flatMaterial(GS_PRIM_LINE, 0x2C9u, alpha), ends, 2u);
            }
            const Linked linked = insert2d(key, ctx->f[12]);
            if (linked != Linked::Yes && drawn)
                discard(key);
            if (linked == Linked::NotHere)
            {
                ++stats.toGs;
                callOriginal(addr::ShadedLine, rdram, ctx, runtime);
                return;
            }
            if (linked == Linked::Yes && drawn)
            {
                ++stats.sprites;
                ++stats.markers;
            }
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x1280F8 (a0 the icon, a1 -> float colour, a2 ALPHA_2, f12 / f13 x, y, f14 / f15 width, height): one textured
        // sprite of the menu icons' file (in the ELF at 0x4AF170, page 0) into bucket 0x1FF2. Icons 0x12 and up (another
        // builder, 0x127AD8) and the first call (the file's set-up, 0x128038) are the game's.

        // 0x11AAA0 (colour, scale): a float colour's RGBAQ words, int(c.xyz * scale), int(c.w * 128), each at most 255.
        void colourWords(uint32_t colour, float scale, uint32_t out[4])
        {
            for (int i = 0; i < 4; ++i)
            {
                const float c = peekFloat(colour + static_cast<uint32_t>(i) * 4u);
                out[i] = static_cast<uint32_t>(std::min(ps2FpuCvtWS(ps2_fmul(c, i < 3 ? scale : 128.0f)), 255));
            }
        }

        void icon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.icons;
            ++stats.calls;
            const int32_t asked = static_cast<int32_t>(getRegU32(ctx, 4));
            const uint32_t index = static_cast<uint32_t>(std::min(std::max(asked, 0), 0x39));
            Page pageRegs;
            if (peek8(addr::NoGsPackets) != 0u || index >= 0x12u || peek32(addr::IconReady) == 0u ||
                !page(addr::IconFile, 0u, pageRegs, stats))
            {
                if (peek8(addr::NoGsPackets) == 0u)
                    ++stats.toGs;
                callOriginal(addr::Icon, rdram, ctx, runtime);
                return;
            }
            const uint32_t colourVec = getRegU32(ctx, 5);
            const uint64_t alpha = reg64(ctx, 6);
            const float x = ctx->f[12], y = ctx->f[13], width = ctx->f[14], height = ctx->f[15];
            float z = peekFloat(addr::IconDepth);
            if (z == 0.0f)
            {
                const uint32_t pc = ctx->pc, ra = getRegU32(ctx, 31);
                const float saved[4] = {ctx->f[12], ctx->f[13], ctx->f[14], ctx->f[15]};
                setRegU32(ctx, 31, addr::Icon + 0x8u);
                ctx->pc = addr::DefaultDepth;
                runGuest(originalOf(addr::DefaultDepth), rdram, ctx, runtime);
                z = ctx->f[0];
                setRegU32(ctx, 31, ra);
                ctx->pc = pc;
                for (int i = 0; i < 4; ++i)
                    ctx->f[12 + i] = saved[i];
            }
            float m[16];
            viewMatrix(m);
            const float q = 1.0f / z;
            float at[3];
            for (int i = 0; i < 3; ++i)
            {
                float acc = m[i] * x;
                acc = acc + m[4 + i] * y;
                acc = acc + m[8 + i] * z;
                at[i] = acc + m[12 + i];
            }
            at[2] = std::max(at[2] * q, 0.0f);
            for (int i = 0; i < 3; ++i)
                pokeFloat(kScratchpad + 0x50u + static_cast<uint32_t>(i) * 4u, q);
            const float sx = width * 21.0f, sy = height * 21.0f;
            uint32_t colour[4];
            colourWords(colourVec, 128.0f, colour);
            const uint32_t st = addr::IconSt + index * 16u;
            const GsPoint p0{ftoi4(at[0]), ftoi4(at[1]), ftoi4(at[2])};
            const GsPoint p1{ftoi4(at[0] + sx), ftoi4(at[1] + sy), ftoi4(at[2] + 0.0f)};
            const uint32_t s0 = peek32(st), t0 = peek32(st + 4u), s1 = peek32(st + 8u), t1 = peek32(st + 12u);
            float fs0, ft0, fs1, ft1;
            std::memcpy(&fs0, &s0, 4), std::memcpy(&ft0, &t0, 4), std::memcpy(&fs1, &s1, 4), std::memcpy(&ft1, &t1, 4);
            std::vector<GsVertex> corners;
            spriteCorners(corners, xyzfPoint(p0), xyzfPoint(p1), fs0, ft0, fs1, ft1, colour[0] | (colour[1] << 8) | (colour[2] << 16) | (colour[3] << 24));
            const uint64_t key = newKey();
            drawKeyed(key, spriteMaterial(pageRegs, alpha), corners.data(),
                                                           static_cast<uint32_t>(corners.size()));
            if (!linkMarker(key, kLabelBucket))
                discard(key);
            else
            {
                ++stats.sprites;
                ++stats.markers;
            }
            poke32(addr::IconUpload, 1u);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- the once-a-frame uploads of the 2D texture files whose draws are native (0x11FCF0 the font, 0x138860 the
        // labels' file *(0x5BEE1C), 0x128080 the icons): CALLs of the file's upload lists and ALPHA_2 0x44 into the text and
        // label buckets, for the GS only. Dropped while the native 2D is on and the file's page is in the pack (else the
        // builders fall back to the GS, which needs them).

        void upload(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t at = ctx->pc;
            const uint32_t file = at == addr::FontUpload ? addr::FontFile : at == addr::IconsUpload ? addr::IconFile : peek32(addr::TwoD + 0x4Cu);
            Page p;
            BuilderStats unused;
            if (!page(file, 0u, p, unused))
            {
                callOriginal(at, rdram, ctx, runtime);
                return;
            }
            ++s.uploadsDropped;
            ctx->pc = getRegU32(ctx, 31);
        }

        // 0x115600 (a0 -> item, type 13 of the draw items): CALLs of the upload lists of the texture file +0x14 (0x117920 /
        // 0x118430) or of the block +0x10 (0x117B80 / 0x118700), then TEXFLUSH, for later draws. Dropped while the native 2D
        // is on and every page of the file +0x14 is in the pack with its texture; never in the first two frames the upload is
        // seen.

        void uploadItem(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            const uint32_t item = getRegU32(ctx, 4), file = peek32(item + 0x14u);
            const uint64_t seen = s.uploadFilesSeen.try_emplace(file, s.frames).first->second;
            bool packed = fileAddress(file) && seen + 2u <= s.frames;
            const uint32_t pages = packed ? peek8(file + 5u) + peek8(file + 7u) * 256u : 0u;
            packed = packed && pages != 0u;
            BuilderStats unused;
            for (uint32_t i = 0; packed && i < pages; ++i)
            {
                Page p;
                packed = page(file, i, p, unused);
            }
            if (!packed)
            {
                ++s.uploadsKept[file];
                callOriginal(addr::UploadItem, rdram, ctx, runtime);
                return;
            }
            ++s.uploadsDropped;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x1134A0 (a0 -> item): textured triangle strips, VU0 macro code. The item: +0 ALPHA_2 (0: 0x2A), +8 the vertex
        // count, +0xA & 3 the insertion (the table at 0x467510: 0x1132A8 the GIF list, 0x10D9A0, 0x110D78, 0x113250, as
        // 0x120978's modes), +0xB more PRIM bits, +0xC the vertices (0x40 bytes: ST, a restart word at +0xC, position,
        // colour), +0x10 a matrix +0x1D multiplies the view's with, +0x14 / +0x18 the texture file and its page, +0x1A its
        // uploads, +0x1C the head (0: a REF of the page; PRIM 0x54 in context 1 when 1, else 0x254), +0x1F Z from the
        // view's projection, +0x20 an ST offset (z: Z scale), +0x28 a fixed depth when negative, +0x2C out: the mean w.
        // A packet takes 0x9C vertices and the two before them; a vertex behind w 0.08 or off the GS's range and the two
        // after it carry ADC.

        constexpr uint32_t kStripPacketVertices = 0x9Cu;
        constexpr uint32_t kUnknownWord = 0xFFFFFFFFu;

        using Vec = __m128;

        Vec lane(Vec v, int i)
        {
            switch (i)
            {
            case 0:
                return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0));
            case 1:
                return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1));
            case 2:
                return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
            default:
                return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3));
            }
        }

        // fd with the lanes of `mask` (1 x, 2 y, 4 z, 8 w) from r.
        Vec put(Vec fd, Vec r, unsigned mask)
        {
            const __m128i m = _mm_set_epi32((mask & 8u) ? -1 : 0, (mask & 4u) ? -1 : 0, (mask & 2u) ? -1 : 0, (mask & 1u) ? -1 : 0);
            const __m128 keep = _mm_castsi128_ps(m);
            return _mm_or_ps(_mm_and_ps(keep, r), _mm_andnot_ps(keep, fd));
        }

        Vec loadVec(uint32_t address)
        {
            address &= ~0xFu;
            return _mm_castsi128_ps(_mm_set_epi32(static_cast<int32_t>(peek32(address + 12u)), static_cast<int32_t>(peek32(address + 8u)),
                                                  static_cast<int32_t>(peek32(address + 4u)), static_cast<int32_t>(peek32(address))));
        }

        // vftoi0 / vftoi4 / vftoi12 / vftoi15 as the recompiler does them (truncated, saturated).
        Vec ftoiVec(Vec v, float scale)
        {
            const __m128 src = _mm_mul_ps(v, _mm_set1_ps(scale));
            const __m128i positiveOverflow =
                _mm_andnot_si128(_mm_srai_epi32(_mm_castps_si128(src), 31), _mm_castps_si128(_mm_cmpnlt_ps(src, _mm_set1_ps(2147483648.0f))));
            return _mm_castsi128_ps(_mm_xor_si128(_mm_cvttps_epi32(src), positiveOverflow));
        }

        Qword vecWords(Vec v)
        {
            Qword q;
            std::memcpy(q.data(), &v, 16);
            return q;
        }

        float vecLane(Vec v, int i)
        {
            float f[4];
            std::memcpy(f, &v, 16);
            return f[i];
        }

        // Words off the GS's coordinate range (vftoi4 X or Y above 0xFFFF): psrlw 16, ppach, and with the X / Y halves.
        bool offRange(Vec xyz)
        {
            const Qword w = vecWords(xyz);
            return ((w[0] >> 16) | (w[1] >> 16)) != 0u;
        }

        struct Vu0
        {
            Vec vf[32];
            Vec acc;
            float q = 0;
        };

        // 0x101058 (out a0, a a1, b a2): out row i = a times b's row i (vf1 .. vf8, ACC).
        void matrixMultiply(Vu0 &vu, uint32_t a, uint32_t b, Vec out[4])
        {
            for (int i = 0; i < 4; ++i)
                vu.vf[5 + i] = loadVec(a + static_cast<uint32_t>(i) * 16u);
            for (int i = 0; i < 4; ++i)
            {
                Vec &r = vu.vf[1 + i];
                r = loadVec(b + static_cast<uint32_t>(i) * 16u);
                vu.acc = ps2_vmul(vu.vf[5], lane(r, 0));
                vu.acc = ps2_vadd(vu.acc, ps2_vmul(vu.vf[6], lane(r, 1)));
                vu.acc = ps2_vadd(vu.acc, ps2_vmul(vu.vf[7], lane(r, 2)));
                r = ps2_vadd(vu.acc, ps2_vmul(vu.vf[8], lane(r, 3)));
                out[i] = r;
            }
        }

        struct StripPacket
        {
            std::vector<Qword> words; // from the packet's first CNT: A+D tag, ALPHA_2, a stale A+D, the DMA tag, GIF tag, vertices
            uint32_t qwc = 0;
            bool inserted = false;
            float depth = 0;
        };

        struct StripCall
        {
            uint32_t mode = 0, insertion = 0, file = 0, page = 0, prim = 0;
            uint64_t alpha = 0;
            std::vector<StripPacket> packets;
            std::vector<float> meanW; // +0x2C after each packet
        };

        // The packets 0x1134A0 builds for `item` (false: it returns before any), on a copy of VU0 that ends as the game's.
        bool stripBuild(uint32_t item, Vu0 &vu, StripCall &call)
        {
            if (peek8(item + 0x1Eu) == 0u)
                return false;
            const uint32_t count = peek16(item + 8u);
            call.mode = peek8(item + 0xAu) & 3u;
            call.insertion = peek32(addr::StripTable + call.mode * 4u);
            uint32_t p = peek32(item + 0xCu);
            call.file = peek32(item + 0x14u);
            if (p == 0u || (p & 0xFu) != 0u || call.file == 0u || (call.file & 0xFu) != 0u)
                return false;
            call.page = peek8(item + 0x18u);
            call.prim = (peek8(item + 0x1Cu) == 1u ? 0x54u : 0x254u) | peek8(item + 0xBu);
            const uint64_t tag = (static_cast<uint64_t>(call.prim) << 47) | (0x30004000ull << 32) | 0x8000u;
            call.alpha = peek64(item);
            if (call.alpha == 0u)
                call.alpha = 0x2Au;
            const uint32_t view = peek32(addr::View);
            Vec matrix[4];
            const uint32_t kind = peek8(item + 0x1Du);
            if (kind == 1u || kind == 2u)
                matrixMultiply(vu, peek32(view + (kind == 1u ? 0x448u : 0x454u)), peek32(item + 0x10u), matrix);
            else
                for (int i = 0; i < 4; ++i)
                    matrix[i] = loadVec(peek32(view + 0x448u) + static_cast<uint32_t>(i) * 16u);
            Vec *vf = vu.vf;
            const Vec one = lane(vf[0], 3);
            vf[23] = loadVec(addr::StripClip);
            vf[24] = loadVec(item + 0x20u);
            vf[25] = ps2_vsub(vf[0], one);
            vf[24] = put(vf[24], ps2_vadd(vf[0], lane(vf[23], 2)), 8u);
            vf[26] = loadVec(addr::StripColourMax);
            vf[27] = loadVec(view + 0x380u);
            for (int i = 0; i < 4; ++i)
                vf[28 + i] = matrix[i];
            vf[24] = put(vf[24], ftoiVec(vf[24], 1.0f), 8u);
            const float nearW = 0.08f;
            const bool projected = peek8(item + 0x1Fu) != 0u;
            bool fixedDepth = false;
            if (projected)
            {
                const uint32_t projection = peek32(view + 0x454u);
                vf[18] = loadVec(addr::StripDepthMin);
                vf[21] = loadVec(projection + 0x20u);
                vf[22] = loadVec(projection + 0x30u);
                vf[24] = put(vf[24], ps2_vsub(vf[0], lane(vf[24], 2)), 4u);
            }
            else
                fixedDepth = FPU_C_OLT_S(peekFloat(item + 0x28u), 0.0f);
            int32_t restart = 0;
            int32_t left = static_cast<int32_t>(count);
            const std::vector<Qword> *previous = nullptr;
            while (left > 0)
            {
                const int32_t total = left;
                left -= static_cast<int32_t>(kStripPacketVertices);
                const uint32_t n = left < 0 ? static_cast<uint32_t>(total) : kStripPacketVertices;
                StripPacket &packet = call.packets.emplace_back();
                if (call.packets.size() > 1u)
                    previous = &call.packets[call.packets.size() - 2u].words;
                std::vector<Qword> &w = packet.words;
                w.push_back({0x10000003u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({2u, 0x10000000u, 0xEu, 0u});
                w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
                w.push_back({kUnknownWord, kUnknownWord, 3u, 0u});
                w.push_back({kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord});
                uint32_t vertices = n;
                const size_t tagAt = w.size();
                w.push_back({});
                if (previous)
                {
                    w.insert(w.end(), previous->end() - 6, previous->end());
                    vertices += 2u;
                }
                const uint64_t gifTag = vertices | tag;
                w[tagAt] = {static_cast<uint32_t>(gifTag), static_cast<uint32_t>(gifTag >> 32), 0x412u, 0u};
                vf[20] = ps2_vsub(vf[0], one);
                for (uint32_t i = 0; i < n; ++i, p += 0x40u)
                {
                    vf[3] = loadVec(p + 0x10u);
                    vu.acc = ps2_vmul(vf[31], one);
                    vf[2] = loadVec(p);
                    vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[28], lane(vf[3], 0)));
                    vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[29], lane(vf[3], 1)));
                    vf[3] = ps2_vadd(vu.acc, ps2_vmul(vf[30], lane(vf[3], 2)));
                    const uint32_t restartWord = peek32(p + 0xCu);
                    vf[4] = loadVec(p + 0x20u);
                    if (projected)
                        vf[19] = put(vf[19], ps2_vadd(vf[24], lane(vf[3], 3)), 4u);
                    vu.q = ps2_fdiv(1.0f, vecLane(vf[3], 3));
                    if (!projected)
                        vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[24], 2)), 4u);
                    vf[4] = ps2_vmul(vf[4], lane(vf[27], 1));
                    vf[2] = put(vf[2], ps2_vadd(vf[2], vf[24]), 3u);
                    vf[2] = put(vf[2], ps2_vadd(vf[0], one), 4u);
                    if (projected)
                        vf[19] = put(vf[19], _mm_max_ps(vf[19], vf[18]), 4u);
                    const float w3 = vecLane(vf[3], 3);
                    if (restart <= 0 && restartWord != 0u)
                        restart = 1;
                    vf[4] = _mm_max_ps(vf[4], vf[25]);
                    const bool behind = FPU_C_OLT_S(w3, nearW);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], _mm_set1_ps(vu.q)), 7u);
                    bool clipped = behind;
                    if (!behind)
                    {
                        vf[2] = put(vf[2], ps2_vmul(vf[2], _mm_set1_ps(vu.q)), 7u);
                        if (projected)
                            vu.q = ps2_fdiv(1.0f, vecLane(vf[19], 2));
                        vf[2] = put(vf[2], ps2_vsub(vf[2], lane(vf[2], 3)), 8u);
                        vf[4] = _mm_min_ps(vf[4], vf[26]);
                        vf[5] = put(vf[5], ftoiVec(vf[3], 16.0f), projected ? 3u : 7u);
                        vf[4] = ftoiVec(vf[4], 1.0f);
                        if (projected)
                        {
                            vf[19] = put(vf[19], ps2_vmul(vf[19], lane(vf[21], 2)), 4u);
                            vf[19] = put(vf[19], ps2_vadd(vf[19], lane(vf[22], 2)), 4u);
                        }
                        clipped = offRange(vf[5]);
                        vf[5] = put(vf[5], ps2_vsub(vf[0], one), 8u);
                        if (!clipped)
                        {
                            if (projected)
                                vf[19] = put(vf[19], ps2_vmul(vf[19], _mm_set1_ps(vu.q)), 4u);
                            vf[20] = put(vf[20], ps2_vadd(vf[20], one), 2u);
                            if (restart != 0)
                            {
                                vf[5] = put(vf[5], vf[24], 8u);
                                --restart;
                            }
                            if (projected)
                                vf[5] = put(vf[5], ftoiVec(vf[19], 16.0f), 4u);
                            vf[20] = put(vf[20], ps2_vadd(vf[20], lane(vf[3], 3)), 1u);
                        }
                    }
                    if (clipped)
                    {
                        vf[5] = put(vf[5], vf[24], 8u);
                        restart = 2;
                    }
                    w.push_back(vecWords(vf[2]));
                    w.push_back(vecWords(vf[4]));
                    w.push_back(vecWords(vf[5]));
                }
                packet.qwc = vertices * 3u + 1u;
                const float x = vecLane(vf[20], 0), y = vecLane(vf[20], 1);
                float depth = ps2_fdiv(y, x);
                vu.q = ps2_fdiv(x, y);
                if (FPU_C_OLT_S(0.0f, x))
                {
                    if (fixedDepth)
                    {
                        depth = -peekFloat(item + 0x28u);
                        if (peek8(item + 0xAu) == 1u)
                            depth = ps2_fmul(depth, 12.5f);
                    }
                    packet.inserted = true;
                    packet.depth = depth;
                    call.meanW.push_back(vu.q);
                }
                else
                    call.meanW.push_back(-1.0f);
            }
            return true;
        }

        // ---- 0x114B50 (a0 -> item): 0x1134A0's item and packets in screen space (the fight's health gauges): the view's 2D
        // matrix (+0x460, times +0x10 when +0x1D is 1 or 2), X / Y as it gives them, Z times the Z scale (+0x28, 1 when
        // negative) over the position's z, ST with Q 1; a vertex whose position z is under 0.08 or off the GS's range and
        // the two after it carry ADC. Depth: the drawn vertices over the sum of their z / the Z scale (-(+0x28) when
        // negative), +0x2C their mean.

        bool screenStripBuild(uint32_t item, Vu0 &vu, StripCall &call)
        {
            if (peek8(item + 0x1Eu) == 0u)
                return false;
            const uint32_t count = peek16(item + 8u);
            call.mode = peek8(item + 0xAu) & 3u;
            call.insertion = peek32(addr::StripTable + call.mode * 4u);
            uint32_t p = peek32(item + 0xCu);
            call.file = peek32(item + 0x14u);
            if (p == 0u || (p & 0xFu) != 0u || call.file == 0u || (call.file & 0xFu) != 0u)
                return false;
            call.page = peek8(item + 0x18u);
            call.prim = (peek8(item + 0x1Cu) == 1u ? 0x54u : 0x254u) | peek8(item + 0xBu);
            const uint64_t tag = (static_cast<uint64_t>(call.prim) << 47) | (0x30004000ull << 32) | 0x8000u;
            call.alpha = peek64(item);
            if (call.alpha == 0u)
                call.alpha = 0x2Au;
            const uint32_t view = peek32(addr::View);
            Vec matrix[4];
            const uint32_t kind = peek8(item + 0x1Du);
            if (kind == 1u || kind == 2u)
                matrixMultiply(vu, peek32(view + kView2dMatrix), peek32(item + 0x10u), matrix);
            else
                for (int i = 0; i < 4; ++i)
                    matrix[i] = loadVec(peek32(view + kView2dMatrix) + static_cast<uint32_t>(i) * 16u);
            const float fixed = peekFloat(item + 0x28u);
            const bool fixedDepth = FPU_C_OLT_S(fixed, 0.0f);
            Vec *vf = vu.vf;
            const Vec one = lane(vf[0], 3);
            vf[23] = loadVec(addr::StripClip);
            vf[24] = loadVec(item + 0x20u);
            if (fixedDepth)
                vf[24] = put(vf[24], _mm_set1_ps(1.0f), 4u);
            vf[25] = ps2_vsub(vf[0], one);
            vu.q = ps2_fdiv(1.0f, vecLane(vf[24], 2));
            vf[24] = put(vf[24], ps2_vadd(vf[0], lane(vf[23], 2)), 8u);
            vf[26] = loadVec(addr::StripColourMax);
            vf[27] = loadVec(view + 0x380u);
            for (int i = 0; i < 4; ++i)
                vf[28 + i] = matrix[i];
            vf[24] = put(vf[24], ftoiVec(vf[24], 1.0f), 8u);
            vf[7] = ps2_vadd(vf[0], _mm_set1_ps(vu.q));
            const float nearZ = 0.08f;
            int32_t restart = 0;
            int32_t left = static_cast<int32_t>(count);
            const std::vector<Qword> *previous = nullptr;
            while (left > 0)
            {
                const int32_t total = left;
                left -= static_cast<int32_t>(kStripPacketVertices);
                const uint32_t n = left < 0 ? static_cast<uint32_t>(total) : kStripPacketVertices;
                StripPacket &packet = call.packets.emplace_back();
                if (call.packets.size() > 1u)
                    previous = &call.packets[call.packets.size() - 2u].words;
                std::vector<Qword> &w = packet.words;
                w.push_back({0x10000003u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({2u, 0x10000000u, 0xEu, 0u});
                w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
                w.push_back({kUnknownWord, kUnknownWord, 3u, 0u});
                w.push_back({kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord});
                uint32_t vertices = n;
                const size_t tagAt = w.size();
                w.push_back({});
                if (previous)
                {
                    w.insert(w.end(), previous->end() - 6, previous->end());
                    vertices += 2u;
                }
                const uint64_t gifTag = vertices | tag;
                w[tagAt] = {static_cast<uint32_t>(gifTag), static_cast<uint32_t>(gifTag >> 32), 0x412u, 0u};
                vf[20] = ps2_vsub(vf[0], vf[0]);
                for (uint32_t i = 0; i < n; ++i, p += 0x40u)
                {
                    vf[6] = loadVec(p + 0x10u);
                    vu.acc = ps2_vmul(vf[31], one);
                    vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[28], lane(vf[6], 0)));
                    vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[29], lane(vf[6], 1)));
                    vf[3] = ps2_vadd(vu.acc, ps2_vmul(vf[30], lane(vf[6], 2)));
                    vu.q = ps2_fdiv(1.0f, vecLane(vf[6], 2));
                    vf[2] = loadVec(p);
                    const uint32_t restartWord = peek32(p + 0xCu);
                    vf[4] = loadVec(p + 0x20u);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[24], 2)), 4u);
                    vf[4] = ps2_vmul(vf[4], lane(vf[27], 1));
                    vf[2] = put(vf[2], ps2_vadd(vf[2], vf[24]), 3u);
                    vf[2] = put(vf[2], ps2_vadd(vf[0], one), 4u);
                    vf[6] = put(vf[6], ps2_vmul(vf[6], lane(vf[7], 2)), 4u);
                    const float z = peekFloat(p + 0x18u);
                    if (restart <= 0 && restartWord != 0u)
                        restart = 1;
                    vf[4] = _mm_max_ps(vf[4], vf[25]);
                    const bool behind = FPU_C_OLT_S(z, nearZ);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], _mm_set1_ps(vu.q)), 4u);
                    bool clipped = behind;
                    if (!behind)
                    {
                        vf[2] = put(vf[2], ps2_vsub(vf[2], lane(vf[2], 3)), 8u);
                        vf[4] = _mm_min_ps(vf[4], vf[26]);
                        vf[5] = put(vf[5], ftoiVec(vf[3], 16.0f), 7u);
                        vf[4] = ftoiVec(vf[4], 1.0f);
                        clipped = offRange(vf[5]);
                        vf[5] = put(vf[5], ps2_vsub(vf[0], one), 8u);
                        if (!clipped)
                        {
                            vf[20] = put(vf[20], ps2_vadd(vf[20], one), 2u);
                            if (restart > 0)
                            {
                                vf[5] = put(vf[5], vf[24], 8u);
                                --restart;
                            }
                            vf[20] = put(vf[20], ps2_vadd(vf[20], lane(vf[6], 2)), 1u);
                        }
                    }
                    if (clipped)
                    {
                        vf[5] = put(vf[5], vf[24], 8u);
                        restart = 2;
                    }
                    w.push_back(vecWords(vf[2]));
                    w.push_back(vecWords(vf[4]));
                    w.push_back(vecWords(vf[5]));
                }
                packet.qwc = vertices * 3u + 1u;
                const float x = vecLane(vf[20], 0), y = vecLane(vf[20], 1);
                float depth = ps2_fdiv(y, x);
                vu.q = ps2_fdiv(x, y);
                if (FPU_C_OLT_S(0.0f, x))
                {
                    if (fixedDepth)
                        depth = -fixed;
                    packet.inserted = true;
                    packet.depth = depth;
                    call.meanW.push_back(vu.q);
                }
                else
                    call.meanW.push_back(-1.0f);
            }
            return true;
        }

        GsVertex stripVertex(const Qword &st, const Qword &rgba, const Qword &xyz)
        {
            GsVertex v;
            v.x = static_cast<float>(xyz[0] & 0xFFFFu) / 16.0f;
            v.y = static_cast<float>(xyz[1] & 0xFFFFu) / 16.0f;
            v.z = xyzfZ(xyz[2]);
            std::memcpy(&v.s, &st[0], 4);
            std::memcpy(&v.t, &st[1], 4);
            std::memcpy(&v.q, &st[2], 4);
            v.rgba = (rgba[0] & 0xFFu) | ((rgba[1] & 0xFFu) << 8) | ((rgba[2] & 0xFFu) << 16) | ((rgba[3] & 0xFFu) << 24);
            return v;
        }

        // A strip's triangles as the GS draws them: each vertex without ADC from the third on closes one with the two before.
        std::vector<GsVertex> stripTriangles(const StripPacket &packet)
        {
            std::vector<GsVertex> out;
            const size_t first = 6u;
            const size_t count = (packet.words.size() - first) / 3u;
            for (size_t i = 2; i < count; ++i)
            {
                const Qword &xyz = packet.words[first + i * 3u + 2u];
                if ((xyz[3] & 0x8000u) != 0u)
                    continue;
                for (size_t k = i - 2u; k <= i; ++k)
                    out.push_back(stripVertex(packet.words[first + k * 3u], packet.words[first + k * 3u + 1u], packet.words[first + k * 3u + 2u]));
            }
            return out;
        }

        void loadVu0(Vu0 &vu, const R5900Context *ctx)
        {
            std::memcpy(vu.vf, ctx->vu0_vf, sizeof(vu.vf));
            std::memcpy(&vu.acc, &ctx->vu0_acc, 16);
            vu.q = ctx->vu0_q;
        }

        void storeVu0(const Vu0 &vu, R5900Context *ctx)
        {
            std::memcpy(ctx->vu0_vf, vu.vf, sizeof(vu.vf));
            std::memcpy(&ctx->vu0_acc, &vu.acc, 16);
            ctx->vu0_q = vu.q;
        }

        // The REF 0x1177E0 puts in front: the page's register block (the last page past the file's count).
        Qword pageRef(uint32_t file, uint32_t index)
        {
            const uint32_t pages = peek8(file + 5u) + peek8(file + 7u) * 256u;
            const uint32_t entry = peek32(peek32(file + 0xCu) + (index < pages ? index : pages - 1u) * 4u);
            const uint32_t qwc = (entry & 0xFu) + 1u;
            return {0x30000000u | qwc, entry & ~0xFu, 0u, 0x51000000u | qwc};
        }

        // ---- copies of a texture file's page block (TEX1, TEX0, CLAMP) into draw items (their head 2), (file, out, page):
        // 0x1191D0 as it is (0x1FB128's table of 15 pages, 0x13BB08), 0x119318 with a CLUT offset a3 added to TEX0's CBP
        // (times 4 for 8-bit pages; 0x215998, 0x36C3D0 and others), 0x119248 with CBP a3 + (t1 ? the file's CLUT t0's
        // base +4 + t2 * 4 : t2). Recorded by where the copy goes, so a head-2 draw finds its page and CLUT without
        // reading the copy.

        bool resolveCopy(State::PageCopy &copy, Page &out, BuilderStats &stats);

        void pageCopy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t at = ctx->pc, file = getRegU32(ctx, 4);
            State::PageCopy &copy = g_state.pageCopies[getRegU32(ctx, 5)];
            copy = {file, getRegU32(ctx, 6), at == addr::PageCopyClut ? getRegU32(ctx, 7) : 0u, false};
            if (at == addr::PageCopyCbp)
            {
                uint32_t base = getRegU32(ctx, 10);
                if (getRegU32(ctx, 9) != 0u)
                    base = peek16(peek32(file + 0x10u) + getRegU32(ctx, 8) * 8u + 4u) + base * 4u;
                copy.clut = (getRegU32(ctx, 7) + base) & 0x3FFFu;
                copy.absolute = true;
            }
            BuilderStats unused;
            copy.resolved = resolveCopy(copy, copy.resolvedPage, unused);
            callOriginal(at, rdram, ctx, runtime);
        }

        // The page a head-2 item's copy came from, with its CLUT (false: not copied by 0x119318, or no pack texture). Resolved
        // when the copy is made: the file it came from can be gone by the time the copy is drawn.
        bool copiedBlockPage(const State::PageCopy &copy, Page &out, BuilderStats &stats)
        {
            if (!imagePage(copy.imageFound ? &copy.image : nullptr, copy.block, out, stats, copy.cbp))
                return false;
            if (copy.cbp != ~0u)
                out.tex0 = (out.tex0 & ~(0x3FFFull << 37)) | (static_cast<uint64_t>(copy.cbp) << 37);
            return true;
        }

        bool resolveCopy(State::PageCopy &copy, Page &out, BuilderStats &stats)
        {
            Page base;
            if (!pageBlock(copy.file, copy.page, copy.block, stats))
                return false;
            copy.imageFound = g_state.loaded.find(copy.block, copy.image);
            if (!imagePage(copy.imageFound ? &copy.image : nullptr, copy.block, base, stats, ~0u))
                return false;
            if (copy.clut == 0u && !copy.absolute)
            {
                copy.cbp = ~0u;
                out = base;
                return true;
            }
            const uint32_t psm = static_cast<uint32_t>((base.tex0 >> 20) & 0x3Fu);
            copy.cbp = copy.absolute ? copy.clut
                                     : (static_cast<uint32_t>((base.tex0 >> 37) & 0x3FFFu) + ((psm & 1u) == 0u ? copy.clut : copy.clut * 4u)) & 0x3FFFu;
            return copiedBlockPage(copy, out, stats);
        }

        bool copiedPage(uint32_t block, Page &out, BuilderStats &stats)
        {
            State &s = g_state;
            const auto copy = s.pageCopies.find(block);
            if (copy == s.pageCopies.end())
            {
                ++stats.noBlock;
                return false;
            }
            if (copy->second.resolved)
            {
                out = copy->second.resolvedPage;
                return true;
            }
            return resolveCopy(copy->second, out, stats);
        }

        void stripsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
        void objectsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);

        void trackItem(void (*draw)(uint8_t *, R5900Context *, PS2Runtime *), BuilderStats &stats, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            draw(rdram, ctx, runtime);
        }

        void strips(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { trackItem(stripsDraw, g_state.strips, rdram, ctx, runtime); }
        void objects(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { trackItem(objectsDraw, g_state.objects, rdram, ctx, runtime); }

        using StripBuild = bool (*)(uint32_t, Vu0 &, StripCall &);

        void stripItemDraw(uint32_t address, StripBuild build, BuilderStats &stats, std::map<uint32_t, uint64_t> &forms, uint8_t *rdram,
                           R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            ++stats.calls;
            const uint32_t item = getRegU32(ctx, 4);
            const uint32_t uploads = peek8(item + 0x1Au), head = peek8(item + 0x1Cu);
            ++forms[(uploads << 24) | (head << 16) | (peek8(item + 0x1Du) << 8) | (peek8(item + 0x1Fu) << 4) | (peek8(item + 0xAu) & 3u)];
            relocateItemFile(item, rdram, ctx, runtime);
            const uint32_t file = peek32(item + 0x14u);
            const uint32_t prim = (head == 1u ? 0x54u : 0x254u) | peek8(item + 0xBu);
            if (head > 2u || (prim & 0x100u) != 0u)
            {
                ++stats.toGs;
                callOriginal(address, rdram, ctx, runtime);
                return;
            }
            if (uploads != 0u && head != 1u && fileAddress(file) && (peek8(file) == 2u || peek8(file) == 3u))
            {
                ++stats.toGs;
                callOriginal(address, rdram, ctx, runtime);
                return;
            }
            Page pageRegs;
            if (peek8(item + 0x1Eu) != 0u && fileAddress(file) &&
                !(head == 2u   ? copiedPage(file, pageRegs, stats)
                  : head == 1u ? blockPage(file, pageRegs, stats, ~0u) && pageRegs.hasAlpha
                               : page(file, peek8(item + 0x18u), pageRegs, stats)))
            {
                ++stats.toGs;
                callOriginal(address, rdram, ctx, runtime);
                return;
            }
            Vu0 vu;
            loadVu0(vu, ctx);
            StripCall call;
            if (!build(item, vu, call))
            {
                if (peek8(item + 0x1Eu) != 0u)
                    poke32(addr::StripInsertion, call.insertion);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            poke32(addr::StripInsertion, call.insertion);
            GsMaterial m = spriteMaterial(pageRegs, head == 1u ? pageRegs.alpha : call.alpha);
            m.prim = decodePrim(call.prim);
            m.prim.type = GS_PRIM_TRIANGLE;
            if (head == 1u && pageRegs.hasTest)
            {
                m.test = pageRegs.test;
                m.testFromTarget = false;
            }
            for (size_t i = 0; i < call.packets.size(); ++i)
            {
                pokeFloat(item + 0x2Cu, call.meanW[i]);
                const StripPacket &packet = call.packets[i];
                if (!packet.inserted)
                    continue;
                const uint64_t key = newKey();
                const std::vector<GsVertex> triangles = stripTriangles(packet);
                if (!triangles.empty())
                    drawKeyed(key, m, triangles.data(), static_cast<uint32_t>(triangles.size()));
                const Linked linked = insert2d(key, call.mode, packet.depth);
                if (linked != Linked::Yes && !triangles.empty())
                    discard(key);
                if (linked == Linked::Yes)
                {
                    stats.sprites += triangles.size() / 3u;
                    ++stats.markers;
                }
            }
            storeVu0(vu, ctx);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        void stripsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            stripItemDraw(addr::Strips, stripBuild, g_state.strips, g_state.stripForms, rdram, ctx, runtime);
        }

        void screenStripsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            stripItemDraw(addr::ScreenStrips, screenStripBuild, g_state.screenStrips, g_state.screenStripForms, rdram, ctx, runtime);
        }

        void screenStrips(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            trackItem(screenStripsDraw, g_state.screenStrips, rdram, ctx, runtime);
        }

        // ---- the screen-effect layer: the background behind the 3D (a sky band and a ground band split at the horizon,
        // context 1, Z written 0), built inline in the GIF list by 0x12C690 or into a slot it leaves there by 0x12C7E0.

        struct EffectDraw
        {
            GSPrimType type = GS_PRIM_SPRITE;
            bool abe = false;
            uint64_t alpha = 0, test = 0;
            std::vector<GsVertex> vertices; // sprite corners, XYOFFSET_1 (0x6C00, 0x7200) frame
        };

        struct EffectBuild
        {
            std::vector<Qword> words; // the GIF data after the CNT header (check mode)
            std::vector<EffectDraw> draws;
            bool toGame = false;      // a path not drafted: the caller runs the original
        };

        void effectWord(EffectBuild &b, uint64_t lo, uint64_t hi)
        {
            b.words.push_back({static_cast<uint32_t>(lo), static_cast<uint32_t>(lo >> 32), static_cast<uint32_t>(hi), static_cast<uint32_t>(hi >> 32)});
        }

        // 0x11AAA0 (colour, 255): RGBAQ words, min(vftoi0(c.xyz * 255), 255) and min(cvt.w.s(c.w * 128), 255) (signed min).
        void effectWords255(const float c[4], int32_t out[4])
        {
            for (int i = 0; i < 3; ++i)
                out[i] = std::min(ps2FpuCvtWS(c[i] * 255.0f), 255);
            out[3] = std::min(ps2FpuCvtWS(ps2_fmul(c[3], 128.0f)), 255);
        }

        uint32_t effectRgba(const int32_t w[4], bool alpha)
        {
            return (static_cast<uint32_t>(w[0]) & 0xFFu) | ((static_cast<uint32_t>(w[1]) & 0xFFu) << 8) | ((static_cast<uint32_t>(w[2]) & 0xFFu) << 16) |
                   (alpha ? (static_cast<uint32_t>(w[3]) & 0xFFu) << 24 : 0u);
        }

        GsVertex effectVertex(int32_t x, int32_t y, uint32_t rgba)
        {
            GsVertex v;
            v.x = static_cast<float>(x & 0xFFFF) / 16.0f;
            v.y = static_cast<float>(y & 0xFFFF) / 16.0f;
            v.z = 0u;
            v.rgba = rgba;
            v.fog = 0u;
            return v;
        }

        // The TEST_1 the layer leaves (0x13D0B0 / 0x12B658): 0x5002D, or 0x30000 when the globals' +0x10 is 0 or bits 2-3 of
        // +0x108 are set.
        uint64_t effectTestAfter()
        {
            const uint32_t g = peek32(addr::EffectGlobals);
            if (peek32(g + 0x10u) == 0u)
                return 0x30000u;
            return ((peek64(g + 0x108u) >> 2) & 3u) != 0u ? 0x30000u : 0x5002Du;
        }

        // 0x13CDC0 (packet, mode, x0, y0, x1, y1 (12.4, XYOFFSET (0x6C00, 0x7200) frame), colour vec4, &count): one colour
        // over a rectangle, untextured sprites (PRIM 6, context 1, no ABE) in 64-pixel columns; TEST_1 by mode (1 0x1001 colour
        // only, 2 0x32001 Z only, 3 0x30000 both; 0 or other: nothing); RGBA from 0x11AAF8(colour, 255) with alpha 0.
        // Full screen (0x6C00, 0x7200, 0x9400, 0x8E00): the prebuilt list 0x5BEE80 (XYOFFSET_1 0, ten columns 0..640 x 0..448,
        // XYOFFSET_1 back, and its NLOOP 2 A+D tag's second write the TEST after). Else the rectangle moved into the current
        // XYOFFSET_2 (shadow 0x470FA8 / 0x470FAC), clamped to 0..0xFFFF.
        void effectRect(EffectBuild &b, uint32_t mode, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const float colour[4])
        {
            uint64_t test;
            if (mode == 1u)
                test = 0x1001u;
            else if (mode == 2u)
                test = 0x32001u;
            else if (mode == 3u)
                test = 0x30000u;
            else
                return;
            int32_t w[4];
            for (int i = 0; i < 3; ++i)
                w[i] = std::min(ps2FpuCvtWS(colour[i] * 255.0f), 255);
            w[3] = 0;
            const uint32_t rgba = effectRgba(w, false);
            const auto colourWord = [&]() { b.words.push_back({static_cast<uint32_t>(w[0]) & 0xFFu, static_cast<uint32_t>(w[1]) & 0xFFu,
                                                               static_cast<uint32_t>(w[2]) & 0xFFu, 0u}); };
            EffectDraw d;
            d.test = test;
            if (x0 == 0x6C00 && y0 == 0x7200 && x1 == 0x9400 && y1 == 0x8E00)
            {
                effectWord(b, 0x2000000000000001ull, 0x1Eu);
                effectWord(b, test, 0x47u);
                colourWord();
                effectWord(b, 0x1003400000000001ull, 0xEu);
                effectWord(b, 0u, 0x18u);
                effectWord(b, 0x240000000000000Aull, 0x4Cu);
                for (int32_t i = 0; i < 10; ++i)
                {
                    const uint64_t lo = static_cast<uint64_t>(0x400 * i), hi = static_cast<uint64_t>(0x3F8 + 0x400 * i) | (0x1BF8ull << 16);
                    effectWord(b, lo, hi);
                    d.vertices.push_back(effectVertex(0x6C00 + 0x400 * i, 0x7200, rgba));
                    d.vertices.push_back(effectVertex(0x6C00 + 0x3F8 + 0x400 * i, 0x7200 + 0x1BF8, rgba));
                }
                effectWord(b, 0x1000000000008002ull, 0xEu);
                effectWord(b, 0x0000720000006C00ull, 0x18u);
                effectWord(b, effectTestAfter(), 0x47u);
                b.draws.push_back(std::move(d));
                return;
            }
            const int32_t ox = 0x6C00 - static_cast<int32_t>(peek16(addr::XyoffsetShadow + 0x28u));
            const int32_t oy = 0x7200 - static_cast<int32_t>(peek16(addr::XyoffsetShadow + 0x2Cu));
            const auto clamp = [](int32_t v) { return std::min(std::max(v, 0), 0xFFFF); };
            int32_t a = clamp(x0 - ox), c = clamp(x1 - ox);
            const int32_t top = clamp(y0 - oy), bottom = clamp(y1 - oy);
            effectWord(b, 0x2003400000000001ull, 0x1Eu);
            effectWord(b, test, 0x47u);
            colourWord();
            if (static_cast<uint32_t>(c) < static_cast<uint32_t>(a))
                std::swap(a, c);
            uint32_t n = ((static_cast<uint32_t>(c + 0x400) & 0xFFFFu) - (static_cast<uint32_t>(a) & 0xFFFFu)) >> 10;
            if (n == 0u)
                n = 1u;
            effectWord(b, 0x2000000000000000ull | n, 0x44u);
            int32_t x = a;
            for (uint32_t i = 0; i + 1u < n; ++i, x += 0x400)
            {
                b.words.push_back({static_cast<uint32_t>(x), static_cast<uint32_t>(top), 0u, 0u});
                b.words.push_back({static_cast<uint32_t>(x + 0x400), static_cast<uint32_t>(bottom), 0u, 0u});
                d.vertices.push_back(effectVertex(x + ox, top + oy, rgba));
                d.vertices.push_back(effectVertex(x + 0x400 + ox, bottom + oy, rgba));
            }
            b.words.push_back({static_cast<uint32_t>(x), static_cast<uint32_t>(top), 0u, 0u});
            b.words.push_back({static_cast<uint32_t>(c), static_cast<uint32_t>(bottom), 0u, 0u});
            d.vertices.push_back(effectVertex(x + ox, top + oy, rgba));
            d.vertices.push_back(effectVertex(c + ox, bottom + oy, rgba));
            effectWord(b, 0x1000000000008001ull, 0xEu);
            effectWord(b, effectTestAfter(), 0x47u);
            b.draws.push_back(std::move(d));
        }

        // 0x13B8C0 (packet, file, page 0, colour, flag A, flag B): 0x13CDC0 over the rectangle the file's page measures
        // (0x117E30: the used size in the page block's tag, centred on 0x8000), mode = A | B << 1.
        void effectFill(EffectBuild &b, uint32_t file, const float colour[4], uint32_t flagA, uint32_t flagB)
        {
            int32_t width = 0, height = 0;
            if (fileAddress(file) && (peek8(file + 5u) + peek8(file + 7u) * 256u) > 0u)
            {
                const uint32_t block = peek32(peek32(file + 0xCu)) & ~0xFu;
                const uint32_t used = peek32(block + 0xCu);
                width = static_cast<int32_t>(used & 0xFFFFu);
                height = static_cast<int32_t>(used >> 16);
            }
            const uint32_t mode = (flagA & 1u) | ((flagB & 1u) << 1);
            effectRect(b, mode, (0x1000 - width) << 3, (0x1000 - height) << 3, (width << 3) + 0x8000, (height << 3) + 0x8000, colour);
        }

        // 0x12B458 (packet, mode, x0, y0, split, x1, y1, colour A (above), colour B (below)): two bands of 64-pixel sprite
        // columns. Mode 2: ALPHA_1 0x48 first (0x127698, no EOP), PRIM 0x46 (ABE), both colours 0; mode 3: PRIM 6; mode 1
        // (0x13AA98 FRAME_1 / ZBUF_1 from a page): not drafted; mode 0: nothing. Then A+D TEST_1 0x30000, XYOFFSET_1
        // (0x6C00, 0x7200); full screen: 0x12B390 (ten fixed columns), else 0x12B290; A+D TEST_1 the TEST after (EOP).
        // 0x12B290 / 0x12B390's columns, as the GS gets them.
        void effectColumns(EffectBuild &b, EffectDraw &d, uint64_t prim, const int32_t w[4], int32_t xFirst, int32_t step, uint32_t n, int32_t xEndFirst,
                           int32_t yTop, int32_t yBottom, bool alpha)
        {
            effectWord(b, prim | 0x1000000000000001ull, 1u);
            b.words.push_back({static_cast<uint32_t>(w[0]), static_cast<uint32_t>(w[1]), static_cast<uint32_t>(w[2]), static_cast<uint32_t>(w[3])});
            effectWord(b, 0x2400000000000000ull | n, 0x4Cu);
            const uint32_t rgba = effectRgba(w, alpha);
            for (uint32_t i = 0; i < n; ++i)
            {
                const int32_t xa = xFirst + step * static_cast<int32_t>(i), xb = xEndFirst + step * static_cast<int32_t>(i);
                effectWord(b, (static_cast<uint64_t>(xa) & 0xFFFFu) | ((static_cast<uint64_t>(yTop) & 0xFFFFu) << 16),
                           (static_cast<uint64_t>(xb) & 0xFFFFu) | ((static_cast<uint64_t>(yBottom) & 0xFFFFu) << 16));
                d.vertices.push_back(effectVertex(xa, yTop, rgba));
                d.vertices.push_back(effectVertex(xb, yBottom, rgba));
            }
        }

        bool effectBands(EffectBuild &b, uint32_t mode, int32_t x0, int32_t y0, int32_t split, int32_t x1, int32_t y1, const float above[4],
                         const float below[4])
        {
            if (mode == 1u)
                return false;
            if (mode != 2u && mode != 3u)
                return true;
            int32_t a[4], c[4];
            effectWords255(above, a);
            effectWords255(below, c);
            uint64_t prim = 0x0003400000000000ull;
            EffectDraw top, bottom;
            if (mode == 2u)
            {
                effectWord(b, 0x1000000000000001ull, 0xEu);
                effectWord(b, 0x48u, 0x42u);
                prim = 0x0023400000000000ull;
                for (int i = 0; i < 4; ++i)
                    a[i] = c[i] = 0;
                top.abe = bottom.abe = true;
                top.alpha = bottom.alpha = 0x48u;
            }
            top.test = bottom.test = 0x30000u;
            effectWord(b, 0x1000000000000002ull, 0xEu);
            effectWord(b, 0x30000u, 0x47u);
            effectWord(b, 0x0000720000006C00ull, 0x18u);
            if (x0 == 0x6C00 && y0 == 0x7200 && x1 == 0x9400 && y1 == 0x8E00)
            {
                effectColumns(b, top, prim, a, 0x6C00, 0x400, 10u, 0x6FF8, 0x7200, split, true);
                effectColumns(b, bottom, prim, c, 0x6C00, 0x400, 10u, 0x6FF8, split, 0x8DF8, true);
            }
            else
            {
                // 0x12B290: the columns from x0 & ~0x3F, (x1 + 0x3F & ~0x3F) - that >> 6 of them, 0x400 apart (64 pixels: the
                // count is in 4-pixel steps, so they run past x1 on the right, which the scissor cuts). The game writes the
                // second band's PACKED tag one quadword short, over the first band's last column (the packet is malformed
                // there); the draft gives the words as the game writes them and draws both bands as meant.
                const int32_t first = x0 & ~0x3F;
                const uint32_t n = static_cast<uint32_t>((((x1 + 0x3F) & ~0x3F) - first) >> 6);
                effectColumns(b, top, prim, a, first, 0x400, n, first + 0x400, y0, split, true);
                if (n > 0u)
                {
                    Qword &last = b.words[b.words.size() - 1u];
                    last = {static_cast<uint32_t>(prim | 0x1000000000000001ull), static_cast<uint32_t>((prim | 0x1000000000000001ull) >> 32), 1u, 0u};
                }
                else
                    effectWord(b, prim | 0x1000000000000001ull, 1u);
                b.words.push_back({static_cast<uint32_t>(c[0]), static_cast<uint32_t>(c[1]), static_cast<uint32_t>(c[2]), static_cast<uint32_t>(c[3])});
                effectWord(b, 0x2400000000000000ull | n, 0x4Cu);
                const uint32_t rgba = effectRgba(c, true);
                for (uint32_t i = 0; i < n; ++i)
                {
                    const int32_t xa = first + 0x400 * static_cast<int32_t>(i), xb = xa + 0x400;
                    effectWord(b, (static_cast<uint64_t>(xa) & 0xFFFFu) | ((static_cast<uint64_t>(split) & 0xFFFFu) << 16),
                               (static_cast<uint64_t>(xb) & 0xFFFFu) | ((static_cast<uint64_t>(y1) & 0xFFFFu) << 16));
                    bottom.vertices.push_back(effectVertex(xa, split, rgba));
                    bottom.vertices.push_back(effectVertex(xb, y1, rgba));
                }
            }
            effectWord(b, 0x1000000000008001ull, 0xEu);
            effectWord(b, effectTestAfter(), 0x47u);
            b.draws.push_back(std::move(top));
            b.draws.push_back(std::move(bottom));
            return true;
        }

        // 0x12B7D0 (packet, camera 0x4696C0, file, colour above, colour below, flag A, flag B, f12 half width, f13 half height,
        // f14 the light's height) without a camera roll: where the horizon falls on screen, the point 10000 units from the
        // light towards the camera's position (y 0, normalised) put at the light's height, through the 3D view (*(0x46DA88)
        // +0x448); above it colour A, below colour B, all of one when it is off screen.
        // Game calls (logic, not packets): 0x135F78 (camera) -> f0 (the roll), 0x135C68 (camera, out) -> the light's position.
        // a game function (logic, not a packet builder) called from a hook and run to its return (runToReturn), on a frame
        // below the caller's; the caller's GPRs, FPRs and pc are kept (the hook may still hand the call to the original).
        float callGame(uint32_t address, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a0, uint32_t a1, uint32_t frame)
        {
            decltype(ctx->r) gprs;
            decltype(ctx->f) fprs;
            std::memcpy(&gprs, &ctx->r, sizeof(gprs));
            std::memcpy(&fprs, &ctx->f, sizeof(fprs));
            const uint32_t pc = ctx->pc;
            setRegU32(ctx, 29, frame);
            setRegU32(ctx, 4, a0);
            setRegU32(ctx, 5, a1);
            setRegU32(ctx, 31, addr::EffectLayer + 8u);
            ctx->pc = address;
            runGuest(originalOf(address), rdram, ctx, runtime);
            const float f0 = ctx->f[0];
            std::memcpy(&ctx->r, &gprs, sizeof(gprs));
            std::memcpy(&ctx->f, &fprs, sizeof(fprs));
            ctx->pc = pc;
            return f0;
        }

        bool effectHorizon(EffectBuild &b, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t file, const float above[4],
                           const float below[4], uint32_t flagA, uint32_t flagB, float halfWidth, float halfHeight, float lightHeight)
        {
            const uint32_t frame = (getRegU32(ctx, 29) - 0x200u) & ~0xFu;
            if (callGame(addr::Roll, rdram, ctx, runtime, addr::EffectCamera, 0u, frame) != 0.0f)
                return false;
            const uint32_t lightAt = frame + 0x100u;
            callGame(addr::Light, rdram, ctx, runtime, addr::EffectCamera, lightAt, frame);
            float light[4], dir[4];
            for (int i = 0; i < 4; ++i)
            {
                light[i] = peekFloat(lightAt + static_cast<uint32_t>(i) * 4u);
                dir[i] = peekFloat(addr::EffectCamera + 0x20u + static_cast<uint32_t>(i) * 4u);
            }
            for (int i = 0; i < 3; ++i)
                dir[i] = dir[i] - light[i];
            dir[1] = 0.0f;
            const float inv = 1.0f / std::sqrt(ps2_fadd(ps2_fadd(ps2_fmul(dir[0], dir[0]), ps2_fmul(dir[1], dir[1])), ps2_fmul(dir[2], dir[2])));
            for (int i = 0; i < 3; ++i)
                dir[i] = ps2_fmul(dir[i], inv);
            light[1] = lightHeight;
            float p[4];
            for (int i = 0; i < 3; ++i)
                p[i] = light[i] + dir[i] * 10000.0f;
            p[3] = 1.0f;
            const uint32_t view = peek32(addr::View);
            const uint32_t m = peek32(view + 0x448u);
            float q[4];
            for (int i = 0; i < 4; ++i)
            {
                float acc = peekFloat(m + static_cast<uint32_t>(i) * 4u) * p[0];
                acc = acc + peekFloat(m + 0x10u + static_cast<uint32_t>(i) * 4u) * p[1];
                acc = acc + peekFloat(m + 0x20u + static_cast<uint32_t>(i) * 4u) * p[2];
                q[i] = acc + peekFloat(m + 0x30u + static_cast<uint32_t>(i) * 4u) * p[3];
            }
            const int32_t yBottom = ps2FpuCvtWS(ps2_fadd(halfHeight, 4096.0f)) << 3;
            const int32_t yTop = ps2FpuCvtWS(ps2_fsub(4096.0f, halfHeight)) << 3;
            int32_t split;
            if (q[3] < 0.08f)
                split = q[1] < 0.0f ? yTop : yBottom + 1;
            else
                split = ps2FpuCvtWS(ps2_fmul(ps2_fsub(ps2_fadd(ps2_fdiv(q[1], q[3]), peekFloat(view + 0x3D4u)), 224.0f), 16.0f));
            if (yBottom < split)
            {
                effectFill(b, file, above, flagA, flagB);
                return true;
            }
            if (split <= yTop)
            {
                effectFill(b, file, below, flagA, flagB);
                return true;
            }
            const int32_t x1 = ps2FpuCvtWS(ps2_fmul(ps2_fadd(halfWidth, 4096.0f), 8.0f));
            const int32_t x0 = ps2FpuCvtWS(ps2_fmul(ps2_fsub(4096.0f, halfWidth), 8.0f));
            return effectBands(b, (flagA & 1u) | ((flagB & 1u) << 1), x0, yTop, split, x1, yBottom, above, below);
        }

        // The colours both entries hand 0x12B7D0 / 0x13B8C0: the view's +0x90 (above) and +0x80 (below) times +0x7C, w 0.
        void effectColours(uint32_t view, float above[4], float below[4])
        {
            const float k = peekFloat(view + 0x7Cu);
            for (int i = 0; i < 3; ++i)
            {
                above[i] = peekFloat(view + 0x90u + static_cast<uint32_t>(i) * 4u) * k;
                below[i] = peekFloat(view + 0x80u + static_cast<uint32_t>(i) * 4u) * k;
            }
            above[3] = below[3] = 0.0f;
        }

        void effectDraw(const EffectBuild &b, uint64_t key)
        {
            for (const EffectDraw &d : b.draws)
            {
                if (d.vertices.empty())
                    continue;
                GsMaterial m;
                m.prim.type = d.type;
                m.prim.abe = d.abe;
                m.alpha = d.alpha;
                m.test = d.test;
                m.sceneSpace = true; // placed in the 3D scene: zoomed with the meshes in 16:9, never brought back as 2D
                drawKeyed(key, m, d.vertices.data(), static_cast<uint32_t>(d.vertices.size()));
            }
        }

        // 0x12C7E0 (view): when 0x12C690 left a slot (*(0x469210)), the layer built and CALLed from it; native: a marker in the
        // slot (CNT QWC 0, the key in its upper 64 bits), *(0x469210) = 0. Frame not built (the game's copy fails): CNT 0.
        void screenEffectLayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.effects;
            ++stats.calls;
            const uint32_t slot = peek32(addr::EffectSlot);
            if (slot == 0u)
            {
                callOriginal(addr::EffectLayer, rdram, ctx, runtime);
                return;
            }
            const uint32_t view = getRegU32(ctx, 4);
            float above[4], below[4];
            effectColours(view, above, below);
            const uint64_t flags = peek64(view + 0xE8u);
            EffectBuild b;
            const bool drafted = effectHorizon(b, rdram, ctx, runtime, peek32(view + 4u), above, below, static_cast<uint32_t>(flags >> 24) & 1u,
                                               static_cast<uint32_t>(flags >> 32) & 1u, peekFloat(view + 0x18u), peekFloat(view + 0x1Cu),
                                               peekFloat(view + 0x78u));
            if (!drafted)
            {
                ++stats.toGs;
                callOriginal(addr::EffectLayer, rdram, ctx, runtime);
                return;
            }
            if (peek32(addr::Renderer) == 0u && s.effectSlot)
            {
                const uint64_t key = newKey();
                effectDraw(b, key);
                *s.effectSlot = takeKeyed(key);
                stats.sprites += b.draws.size();
                ++stats.markers;
            }
            s.effectSlot.reset();
            poke32(addr::EffectSlot, 0u);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // 0x12C690 (view, cursor) -> cursor: the layer in the GIF list being built: nothing when 0x46E5DB is set; a one-quadword
        // slot for 0x12C7E0 when 0x46E5D1 is 0 and the globals' +0x70 is set (*(0x469210) = its list address, 0x10DB68);
        // else built inline (+0x70 0: 0x13B8C0 with colour A over the screen; else 0x12B7D0). Native inline: a marker quadword
        // at the cursor (CNT QWC 0 with the key) for the packet, the cursor after it.
        void screenEffectInline(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.effects;
            ++stats.calls;
            const uint32_t view = getRegU32(ctx, 4), cursor = getRegU32(ctx, 5);
            poke32(addr::EffectSlot, 0u);
            if (peek8(addr::NoPacketsByte) != 0u)
            {
                setReturnU32(ctx, cursor);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            const uint32_t wanted = peek32(peek32(addr::EffectGlobals) + 0x70u);
            if (peek8(addr::InlineByte) == 0u && wanted != 0u)
            {
                poke32(addr::EffectSlot, peek32(addr::GifListCursor) + (cursor - peek32(kScratchpad)));
                s.effectSlot = ot::gifSlot(rdram);
                poke64(cursor, 0x10000000ull);
                poke64(cursor + 8u, 0u);
                setReturnU32(ctx, cursor + 16u);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            float above[4], below[4];
            effectColours(view, above, below);
            const uint64_t flags = peek64(view + 0xE8u);
            const uint32_t flagA = static_cast<uint32_t>(flags >> 24) & 1u, flagB = static_cast<uint32_t>(flags >> 32) & 1u;
            EffectBuild b;
            bool drafted = true;
            if (wanted == 0u)
                effectFill(b, peek32(view + 4u), above, flagA, flagB);
            else
                drafted = effectHorizon(b, rdram, ctx, runtime, peek32(view + 4u), above, below, flagA, flagB, peekFloat(view + 0x18u),
                                        peekFloat(view + 0x1Cu), peekFloat(view + 0x78u));
            if (!drafted)
            {
                ++stats.toGs;
                callOriginal(addr::EffectInline, rdram, ctx, runtime);
                return;
            }
            const uint64_t key = newKey();
            effectDraw(b, key);
            ot::appendGif(rdram, takeKeyed(key));
            poke64(cursor, 0x10000000ull);
            poke64(cursor + 8u, 0u);
            stats.sprites += b.draws.size();
            ++stats.markers;
            ++stats.native;
            setReturnU32(ctx, cursor + 16u);
            ctx->pc = getRegU32(ctx, 31);
        }

        // 0x13AB70 (page, a1, link, flag): 0x13AA98's ZBUF write for the page (flag >= 0 ZBUF_2, ZMSK when flag is 0; else
        // ZBUF_1, ZMSK when flag is even, not followed here), linked by link: 0 the GIF list (0x10F860), 1 the VIF1 list
        // (0x10F910), 2 the current layer's first bucket (0x10D9A0 at depth 0). The views (0x12A400) mask ZBUF_2 for their
        // layer and unmask it after, so the menus' 2D hides what lies under it through depth. Not followed: the ZBUF_2 the
        // off-screen passes' set-ups write (0x13AC88, 0x13B3F0).
        void depthBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t page = getRegU32(ctx, 4), link = getRegU32(ctx, 6);
            const int32_t flag = getRegS32(ctx, 7);
            fn::DepthBuffer(rdram, ctx, runtime);
            if (page == 0u || flag < 0)
                return;
            const bool masked = flag == 0;
            ot::Draw state = [masked](bozo::render::Renderer &) { draw::setSecondDepthMasked(masked); };
            if (link == 0u)
                ot::appendGif(rdram, std::move(state));
            else if (link == 1u)
                ot::appendVif(rdram, std::move(state));
            else if (link == 2u)
                ot::linkLayerBucket(rdram, 0, std::move(state));
        }

        // ---- 0x110E50 (a0 -> item): object sprites, VU0 macro code. The item as 0x1134A0's (+0 ALPHA_2, +8 the count, +0xA
        // the insertion, +0xC the entries, +0x14 / +0x18 / +0x1A / +0x1C the texture head) and +0x10 an ST table (0: the
        // page's), +0x1D & 2 TEXA 0x80 / 0x80, & 1 an A+D first, +0x1F & 0x40 TEST_2 0x30000, & 0xF Z from the projection;
        // +0xB set to 2. An entry (0x50 bytes): +0 / +0x10 position and offset, +0x1C out w, +0x20 colour (+0x4A & 6: 0
        // RGBA bytes times the view's +0x390 halfwords, 2 a pointer to floats, else floats), +0x30 size (z the depth scale, w
        // the angle), +0x40 more size, +0x48 the ST rows, +0x4C drawn, +0x4D the corners' order. One rotated quad each (a
        // strip of four vertices, PRIM 0x254) with its own head and packet (0x10FE50), at depth +0x38 / w (Z: 1 / the
        // clamped w - size z).

        // 0x100AC0 (f12 -> *a0, *a1): its set-up in C++ and its VU0 microprogram (0x38) run as the game's vcallms runs it;
        // the quadrant picks the two lanes of vf2 it stores.
        void sinCos(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, Vu0 &vu, float angle, uint32_t &first, uint32_t &second)
        {
            storeVu0(vu, ctx);
            namespace vux = bozo::vu0;
            Vu0Vector *vf = ctx->vu0_vf;
            vf[2].f[0] = vf[2].f[2] = 0.25f;
            vf[2].f[1] = vf[2].f[3] = 0.5f;
            vf[1].f[0] = vf[1].f[1] = vf[1].f[2] = vf[1].f[3] = angle;
            vux::add(ctx, vf[1], vf[1], vf[2], 15u);
            std::memcpy(&vf[3], &vf[1], 16);
            {
                const Vec truncated = _mm_cvtepi32_ps(_mm_castps_si128(ftoiVec(_mm_load_ps(vf[1].f), 1.0f)));
                _mm_store_ps(vf[3].f, truncated);
            }
            vux::sub(ctx, vf[4], vf[1], vf[3], 15u);
            vf[3].u[0] = vf[3].u[1] = 0x3F400000u;
            vf[3].u[2] = vf[3].u[3] = 0u;
            for (int i = 0; i < 4; ++i)
                vf[4].u[i] = (vf[4].u[i] & 0x7F800000u) == 0u ? 0u : vf[4].u[i] & 0x7FFFFFFFu;
            vux::sub(ctx, vf[1], vf[3], vf[4], 12u);
            vux::sub(ctx, vf[1], vf[4], vux::bc(vf[2], 0u), 3u);
            const Qword fraction = {vf[4].u[0], vf[4].u[1], vf[4].u[2], vf[4].u[3]};
            bozo_vu0_callms(rdram, ctx, runtime, 0x38u);
            const uint32_t quadrant = (static_cast<int32_t>(fraction[1]) > 0x3F000000 ? 2u : 0u) | (static_cast<int32_t>(fraction[0]) > 0x3F000000 ? 1u : 0u);
            const Qword v = {ctx->vu0_vf[2].u[0], ctx->vu0_vf[2].u[1], ctx->vu0_vf[2].u[2], ctx->vu0_vf[2].u[3]};
            first = (quadrant & 1u) ? v[0] : v[2];
            second = (quadrant & 2u) ? v[1] : v[3];
            loadVu0(vu, ctx);
        }

        struct ObjectSprite
        {
            Qword st[4], xyz[4];
            Qword colour;
            uint32_t tex1 = 0;
            float depth = 0;
            bool inserted = false;
        };

        struct ObjectCall
        {
            uint32_t mode = 0, insertion = 0, file = 0, page = 0;
            uint64_t alpha = 0, tag = 0, regs = 0;
            bool texa = false, test = false, tex1 = false, staleSt = false;
            std::vector<ObjectSprite> sprites;
        };

        // 0x118020
        void pageSizes(uint32_t file, uint32_t index, int32_t &width, int32_t &height, int32_t &tw, int32_t &th)
        {
            const int32_t count = static_cast<int32_t>(peek8(file + 7u) * 256u + peek8(file + 5u));
            if (static_cast<int32_t>(index) >= count)
            {
                width = height = 0;
                tw = th = 2;
                return;
            }
            const uint32_t block = peek32(peek32(file + 0xCu) + index * 4u) & ~0xFu;
            const uint32_t size = peek32(block + 0xCu);
            const uint64_t tex0 = peek64(block + 0x20u);
            width = static_cast<int32_t>(size & 0xFFFFu);
            height = static_cast<int32_t>(size >> 16);
            tw = 1 << ((tex0 >> 26) & 0xFu);
            th = 1 << ((tex0 >> 30) & 0xFu);
        }

        void scalePageSt(uint32_t file, uint32_t index)
        {
            int32_t width = 0, height = 0, tw = 0, th = 0;
            pageSizes(file, index, width, height, tw, th);
            const float sw = FPU_DIV_S(FPU_CVT_S_W(static_cast<uint32_t>(width)), FPU_CVT_S_W(static_cast<uint32_t>(tw)));
            const float sh = FPU_DIV_S(FPU_CVT_S_W(static_cast<uint32_t>(height)), FPU_CVT_S_W(static_cast<uint32_t>(th)));
            pokeFloat(addr::ObjectSt + 0x10u, sw);
            pokeFloat(addr::ObjectSt + 0x30u, sw);
            pokeFloat(addr::ObjectSt + 0x24u, sh);
            pokeFloat(addr::ObjectSt + 0x34u, sh);
        }

        // The sprites 0x110E50 builds for `item` (false: none), VU0 on a copy that ends as the game's.
        bool objectBuild(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t item, Vu0 &vu, ObjectCall &call, const Page &pageRegs)
        {
            const uint32_t count = peek16(item + 8u);
            uint32_t e = peek32(item + 0xCu);
            if (count == 0u || e == 0u)
                return false;
            const uint32_t view = peek32(addr::View);
            call.alpha = peek64(item);
            if (call.alpha == 0u)
                call.alpha = 0x2Au;
            call.texa = (peek8(item + 0x1Du) & 2u) != 0u;
            const bool adFirst = (peek8(item + 0x1Du) & 1u) != 0u;
            call.test = (peek8(item + 0x1Fu) & 0x40u) != 0u;
            call.mode = peek8(item + 0xAu) & 3u;
            call.insertion = peek32(addr::StripTable + call.mode * 4u);
            call.file = peek32(item + 0x14u);
            call.page = peek8(item + 0x18u);
            uint32_t prim = 0x254u;
            if (peek8(item + 0x1Cu) == 1u)
                prim ^= 0x200u;
            call.tag = (12ull << 60) | (static_cast<uint64_t>(prim) << 47) | (1ull << 46) | 1u;
            call.regs = adFirst ? 0x424242421EFEull : 0x424242421EFFull;
            Vec *vf = vu.vf;
            const Vec one = lane(vf[0], 3);
            vf[26] = loadVec(addr::StripColourMax);
            vf[27] = loadVec(view + 0x380u);
            const uint32_t matrix = peek32(view + 0x448u);
            for (int i = 0; i < 4; ++i)
                vf[28 + i] = loadVec(matrix + static_cast<uint32_t>(i) * 16u);
            uint16_t scale[8];
            std::memcpy(scale, guest(view + 0x390u, 16), 16);
            const float width = peekFloat(view + 0x380u);
            for (int i = 10; i <= 13; ++i)
                vf[i] = put(vf[i], ps2_vsub(vf[i], vf[i]), 8u);
            const bool projected = (peek8(item + 0x1Fu) & 0xFu) != 0u;
            uint32_t table = peek32(item + 0x10u);
            if (table == 0u && call.file != 0u)
                table = addr::ObjectSt;
            for (uint32_t n = 0; n < count; ++n, e += 0x50u)
            {
                vf[1] = loadVec(e);
                vf[2] = loadVec(e + 0x10u);
                vf[4] = put(vf[4], ps2_vadd(vf[1], vf[2]), 7u);
                if (peek8(e + 0x4Cu) == 0u)
                    continue;
                if (!projected)
                    vf[5] = put(vf[5], _mm_set1_ps(peekFloat(e + 0x38u)), 1u);
                vu.acc = ps2_vmul(vf[31], one);
                vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[28], lane(vf[4], 0)));
                vu.acc = ps2_vadd(vu.acc, ps2_vmul(vf[29], lane(vf[4], 1)));
                vf[3] = ps2_vadd(vu.acc, ps2_vmul(vf[30], lane(vf[4], 2)));
                vf[24] = ps2_vsub(vf[0], vf[0]);
                vu.q = ps2_fdiv(1.0f, vecLane(vf[3], 3));
                const Vec point = vf[3];
                const float w = vecLane(point, 3);
                ObjectSprite sprite;
                if (!projected)
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[5], 0)), 4u);
                vf[3] = put(vf[3], ps2_vsub(vf[3], lane(vf[3], 3)), 8u);
                std::memcpy(guest(kScratchpad + 0x50u, 16), &point, 16);
                if (!FPU_C_OLT_S(0.08f, w))
                {
                    pokeFloat(e + 0x1Cu, w);
                    continue;
                }
                vf[3] = put(vf[3], ps2_vmul(vf[3], _mm_set1_ps(vu.q)), 7u);
                const Vec screen = vf[3];
                if (table == 0u)
                {
                    if (!projected)
                        pokeFloat(e + 0x1Cu, w);
                    continue;
                }
                if (peek32(item + 0x10u) == 0u)
                    scalePageSt(call.file, call.page);
                if (projected)
                    pokeFloat(e + 0x1Cu, w);
                const float inverse = FPU_DIV_S(1.0f, w);
                const uint32_t colourKind = peek8(e + 0x4Au) & 6u;
                if (colourKind != 0u)
                {
                    vf[1] = loadVec(colourKind == 2u ? peek32(e + 0x20u) : e + 0x20u);
                    vf[1] = ps2_vmul(vf[1], lane(vf[27], 1));
                    vf[1] = _mm_min_ps(vf[1], vf[26]);
                    if (!projected)
                        vf[2] = _mm_set1_ps(w);
                    vf[1] = _mm_max_ps(vf[1], vf[24]);
                    if (!projected && FPU_C_OLT_S(w, 1.0f))
                        vf[1] = put(vf[1], ps2_vmul(vf[1], lane(vf[2], 0)), 8u);
                    vf[1] = ftoiVec(vf[1], 1.0f);
                    sprite.colour = vecWords(vf[1]);
                }
                else
                {
                    const uint32_t rgba = peek32(e + 0x20u);
                    for (int i = 0; i < 4; ++i)
                    {
                        const int32_t product = static_cast<int32_t>(static_cast<int16_t>(((rgba >> (i * 8)) & 0xFFu) + 1u)) *
                                                static_cast<int32_t>(static_cast<int16_t>(scale[i * 2]));
                        sprite.colour[i] = static_cast<uint32_t>(product) >> 8;
                    }
                }
                static constexpr int kOrder[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
                const uint32_t order = peek8(e + 0x4Du);
                const uint32_t rows = table + peek16(e + 0x48u) * 64u;
                for (int i = 0; i < 4; ++i)
                {
                    if (order < 4u)
                    {
                        const uint32_t row = rows + static_cast<uint32_t>(kOrder[order][i]) * 16u;
                        sprite.st[i] = {peek32(row), peek32(row + 4u), peek32(row + 8u), peek32(row + 12u)};
                    }
                    else
                        sprite.st[i] = {kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord};
                }
                const float f20 = FPU_MUL_S(width, inverse);
                uint32_t first, second;
                sinCos(rdram, ctx, runtime, vu, peekFloat(e + 0x3Cu), first, second);
                vf[5] = _mm_castsi128_ps(_mm_setr_epi32(static_cast<int32_t>(second), static_cast<int32_t>(first), 0, 0));
                vf[5] = put(vf[5], _mm_set1_ps(f20), 0xCu);
                vf[3] = loadVec(e + 0x30u);
                vf[24] = put(vf[24], ps2_vsub(vf[24], vf[24]), 0xAu);
                vf[4] = loadVec(e + 0x40u);
                vf[5] = put(vf[5], ps2_vmul(vf[5], lane(vf[3], 0)), 4u);
                if (!projected)
                {
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[4], 1)), 2u);
                    vf[25] = screen;
                    for (int i = 20; i <= 23; ++i)
                        vf[i] = put(vf[i], ps2_vsub(vf[i], lane(vf[i], 3)), 8u);
                    vf[5] = put(vf[5], ps2_vmul(vf[5], lane(vf[4], 0)), 4u);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[5], 3)), 2u);
                    for (int i = 20; i <= 23; ++i)
                        vf[i] = put(vf[i], vf[25], 4u);
                    vf[24] = put(vf[24], ps2_vadd(vf[0], lane(vf[5], 0)), 5u);
                    vf[24] = put(vf[24], ps2_vadd(vf[24], lane(vf[5], 1)), 0xAu);
                    vf[24] = put(vf[24], ps2_vmul(vf[24], lane(vf[5], 2)), 3u);
                    vf[24] = put(vf[24], ps2_vmul(vf[24], lane(vf[3], 1)), 0xCu);
                    vf[24] = put(vf[24], ps2_vmul(vf[24], lane(vf[27], 2)), 9u);
                    vf[19] = put(vf[19], ps2_vmul(vf[24], lane(vf[27], 3)), 6u);
                    vf[3] = put(vf[3], ps2_vadd(vf[24], lane(vf[24], 3)), 1u);
                    vf[5] = put(vf[5], ps2_vsub(vf[19], lane(vf[19], 2)), 2u);
                    vf[4] = put(vf[4], ps2_vsub(vf[24], lane(vf[24], 3)), 1u);
                    vf[6] = put(vf[6], ps2_vadd(vf[19], lane(vf[19], 2)), 2u);
                    vf[20] = put(vf[20], ps2_vsub(vf[25], lane(vf[3], 0)), 1u);
                    vf[23] = put(vf[23], ps2_vadd(vf[25], lane(vf[3], 0)), 1u);
                    vf[21] = put(vf[21], ps2_vadd(vf[25], lane(vf[4], 0)), 1u);
                    vf[22] = put(vf[22], ps2_vsub(vf[25], lane(vf[4], 0)), 1u);
                    vf[20] = put(vf[20], ps2_vadd(vf[25], lane(vf[5], 1)), 2u);
                    vf[23] = put(vf[23], ps2_vsub(vf[25], lane(vf[5], 1)), 2u);
                    vf[21] = put(vf[21], ps2_vsub(vf[25], lane(vf[6], 1)), 2u);
                    vf[22] = put(vf[22], ps2_vadd(vf[25], lane(vf[6], 1)), 2u);
                    for (int i = 0; i < 4; ++i)
                    {
                        vf[20 + i] = ftoiVec(vf[20 + i], 16.0f);
                        sprite.xyz[i] = vecWords(vf[20 + i]);
                    }
                    sprite.depth = FPU_MUL_S(peekFloat(e + 0x38u), inverse);
                }
                else
                {
                    const uint32_t projection = peek32(view + 0x454u);
                    const Qword p = vecWords(point);
                    vf[18] = _mm_castsi128_ps(_mm_setr_epi32(static_cast<int32_t>(p[2]), 0, static_cast<int32_t>(p[3]), 0));
                    vf[19] = loadVec(addr::ObjectDepthClamp);
                    vf[18] = put(vf[18], ps2_vsub(vf[18], lane(vf[3], 2)), 4u);
                    vf[21] = put(vf[21], ps2_vadd(vf[0], lane(vf[19], 3)), 4u);
                    vf[22] = loadVec(projection + 0x20u);
                    vf[23] = loadVec(projection + 0x30u);
                    vf[18] = put(vf[18], _mm_max_ps(vf[18], vf[19]), 4u);
                    vf[24] = put(vf[24], ps2_vsub(vf[24], vf[24]), 0xAu);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[4], 1)), 2u);
                    vf[18] = put(vf[18], _mm_min_ps(vf[18], vf[21]), 4u);
                    vf[24] = put(vf[24], ps2_vadd(vf[0], lane(vf[5], 0)), 5u);
                    vf[5] = put(vf[5], ps2_vmul(vf[5], lane(vf[4], 0)), 4u);
                    vf[24] = put(vf[24], ps2_vadd(vf[24], lane(vf[5], 1)), 0xAu);
                    vf[3] = put(vf[3], ps2_vmul(vf[3], lane(vf[5], 3)), 2u);
                    vu.q = ps2_fdiv(1.0f, vecLane(vf[18], 2));
                    vf[18] = put(vf[18], ps2_vmul(vf[18], lane(vf[22], 2)), 4u);
                    vf[24] = put(vf[24], ps2_vmul(vf[24], lane(vf[5], 2)), 3u);
                    vf[25] = screen;
                    vf[24] = put(vf[24], ps2_vmul(vf[24], lane(vf[3], 1)), 0xCu);
                    vf[18] = put(vf[18], ps2_vadd(vf[18], lane(vf[23], 2)), 4u);
                    vf[25] = put(vf[25], ps2_vsub(vf[25], lane(vf[25], 3)), 8u);
                    vf[20] = ps2_vadd(vf[0], _mm_set1_ps(vu.q));
                    vf[18] = put(vf[18], ps2_vmul(vf[18], _mm_set1_ps(vu.q)), 4u);
                    vf[25] = put(vf[25], ps2_vsub(vf[25], one), 8u);
                    sprite.depth = vecLane(vf[20], 0);
                    vf[25] = put(vf[25], vf[18], 4u);
                    vf[1] = put(vf[1], ps2_vsub(vf[25], lane(vf[24], 0)), 1u);
                    vf[1] = put(vf[1], ps2_vadd(vf[25], lane(vf[24], 1)), 2u);
                    vf[2] = put(vf[2], ps2_vadd(vf[25], lane(vf[24], 0)), 1u);
                    vf[2] = put(vf[2], ps2_vsub(vf[25], lane(vf[24], 1)), 2u);
                    const Vec zw = ps2_vadd(vf[0], vf[25]);
                    vf[20] = put(put(put(vf[20], ps2_vsub(vf[1], lane(vf[24], 3)), 1u), ps2_vsub(vf[1], lane(vf[24], 2)), 2u), zw, 0xCu);
                    vf[21] = put(put(put(vf[21], ps2_vsub(vf[2], lane(vf[24], 3)), 1u), ps2_vsub(vf[2], lane(vf[24], 2)), 2u), zw, 0xCu);
                    vf[22] = put(put(put(vf[22], ps2_vadd(vf[1], lane(vf[24], 3)), 1u), ps2_vadd(vf[1], lane(vf[24], 2)), 2u), zw, 0xCu);
                    vf[23] = put(put(put(vf[23], ps2_vadd(vf[2], lane(vf[24], 3)), 1u), ps2_vadd(vf[2], lane(vf[24], 2)), 2u), zw, 0xCu);
                    for (int i = 0; i < 4; ++i)
                    {
                        vf[10 + i] = put(vf[10 + i], ftoiVec(vf[20 + i], 16.0f), 7u);
                        sprite.xyz[i] = vecWords(vf[10 + i]);
                    }
                }
                bool off = false;
                for (const Qword &xyz : sprite.xyz)
                    off |= ((xyz[0] >> 16) | (xyz[1] >> 16)) != 0u;
                if (!projected)
                    pokeFloat(e + 0x1Cu, w);
                sprite.inserted = !off;
                call.sprites.push_back(sprite);
            }
            return true;
        }

        // The quadwords of a sprite's packet from its DMA tag slot (TEXA and TEST_2 A+D packets before it when the item asks).
        std::vector<Qword> objectWords(const ObjectCall &call, const ObjectSprite &sprite)
        {
            std::vector<Qword> w;
            if (call.texa)
            {
                w.push_back({0x10000002u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({1u, 0x10000000u, 0xEu, 0u});
                w.push_back({0x80u, 0x80u, 0x3Bu, 0u});
            }
            if (call.test)
            {
                w.push_back({0x10000002u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({1u, 0x10000000u, 0xEu, 0u});
                w.push_back({0x30000u, 0u, 0x48u, 0u});
            }
            w.push_back({kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord});
            w.push_back({static_cast<uint32_t>(call.tag), static_cast<uint32_t>(call.tag >> 32), static_cast<uint32_t>(call.regs),
                         static_cast<uint32_t>(call.regs >> 32)});
            w.push_back({0u, 0u, 0u, 0u});
            w.push_back({0u, 0u, 0u, 0u});
            w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
            w.push_back(sprite.colour);
            for (int i = 0; i < 4; ++i)
            {
                w.push_back(sprite.st[i]);
                w.push_back(sprite.xyz[i]);
            }
            return w;
        }

        using ObjectWords = std::vector<Qword> (*)(const ObjectCall &, const ObjectSprite &);


        void objectsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            BuilderStats &stats = s.objects;
            ++stats.calls;
            const uint32_t item = getRegU32(ctx, 4);
            const uint32_t uploads = peek8(item + 0x1Au), head = peek8(item + 0x1Cu);
            ++s.objectForms[(uploads << 24) | (head << 16) | (peek8(item + 0x1Du) << 8) | peek8(item + 0x1Fu)];
            relocateItemFile(item, rdram, ctx, runtime);
            const uint32_t file = peek32(item + 0x14u);
            Page pageRegs;
            if (head > 2u || (peek8(item + 0x1Du) & 1u) != 0u || !fileAddress(file) || (head != 0u && peek32(item + 0x10u) == 0u) ||
                (uploads != 0u && head == 0u && (peek8(file) == 2u || peek8(file) == 3u)))
            {
                ++stats.toGs;
                callOriginal(addr::Objects, rdram, ctx, runtime);
                return;
            }
            const bool found = head == 0u   ? page(file, peek8(item + 0x18u), pageRegs, stats)
                               : head == 2u ? copiedPage(file, pageRegs, stats)
                                            : blockPage(file, pageRegs, stats, ~0u) && pageRegs.hasAlpha;
            if (!found)
            {
                ++stats.toGs;
                callOriginal(addr::Objects, rdram, ctx, runtime);
                return;
            }
            if (peek16(item + 8u) == 0u || peek32(item + 0xCu) == 0u)
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            Vu0 vu;
            loadVu0(vu, ctx);
            poke8(item + 0xBu, 2u);
            poke32(addr::StripInsertion, peek32(addr::StripTable + (peek8(item + 0xAu) & 3u) * 4u));
            ObjectCall call;
            if (!objectBuild(rdram, ctx, runtime, item, vu, call, pageRegs))
            {
                storeVu0(vu, ctx);
                ++stats.native;
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            GsMaterial m = spriteMaterial(pageRegs, head == 1u ? pageRegs.alpha : call.alpha);
            m.prim = decodePrim(static_cast<uint32_t>(call.tag >> 47) & 0x7FFu);
            m.prim.type = GS_PRIM_TRIANGLE;
            if (head == 1u ? pageRegs.hasTest : call.test)
            {
                m.test = head == 1u ? pageRegs.test : 0x30000u;
                m.testFromTarget = false;
            }
            for (const ObjectSprite &o : call.sprites)
            {
                if (!o.inserted)
                    continue;
                GsVertex v[4];
                for (int i = 0; i < 4; ++i)
                    v[i] = stripVertex(o.st[i], o.colour, o.xyz[i]);
                const GsVertex triangles[6] = {v[0], v[1], v[2], v[1], v[2], v[3]};
                const uint64_t key = newKey();
                drawKeyed(key, m, triangles, 6u);
                if (insert2d(key, call.mode, o.depth) != Linked::Yes)
                    discard(key);
                else
                {
                    stats.sprites += 1u;
                    ++stats.markers;
                }
            }
            storeVu0(vu, ctx);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        // ---- 0x1107E0 (draw item type 6) and 0x110258 (type 2): 0x110E50's siblings in the 2D view (*(view +0x460), the matrix
        // 0x10FD78 loads with a3 = 1), the same item, entries and head (0x10FE50). The position's Z is the depth, not divided
        // through: Z = the view's z times the depth scale (+0x38, 1 when negative) over the position's z, drawn when that z is
        // over 0.08. Depth for the insertion: +0x38 over the z, or when +0x38 is not positive -(+0x38) (x 12.5 for mode 1).
        // +0x4A & 0x40 with +0x1F & 0x80 or *(*(0x469230) +0x50) (the display's aspect) picks the width correction.

        // 0x10FD78: the colour cap, the view's +0x380 and a matrix in vf26 .. vf31, the 2D one (a3 = 1) or the 3D one (a3 = 0).
        void screenView(Vu0 &vu, uint32_t view, uint32_t slot)
        {
            vu.vf[26] = loadVec(addr::StripColourMax);
            vu.vf[27] = loadVec(view + 0x380u);
            const uint32_t matrix = peek32(view + slot);
            for (int i = 0; i < 4; ++i)
                vu.vf[28 + i] = loadVec(matrix + static_cast<uint32_t>(i) * 16u);
        }

        // vf3 = the matrix (vf28 .. vf31) times (p, 1), as the VU0 macro code's ACC chain.
        Vec screenPoint(const Vu0 &vu, Vec p)
        {
            Vec acc = ps2_vmul(vu.vf[31], lane(vu.vf[0], 3));
            acc = ps2_vadd(acc, ps2_vmul(vu.vf[28], lane(p, 0)));
            acc = ps2_vadd(acc, ps2_vmul(vu.vf[29], lane(p, 1)));
            return ps2_vadd(acc, ps2_vmul(vu.vf[30], lane(p, 2)));
        }

        // 0x10FE50's ST table: the item's +0x10, else the page's whole texture (0x467580, scaled to the page's used size).
        uint32_t screenTable(uint32_t item, const Page &pageRegs)
        {
            const uint32_t table = peek32(item + 0x10u);
            if (table != 0u || peek32(item + 0x14u) == 0u)
                return table;
            scalePageSt(peek32(item + 0x14u), peek8(item + 0x18u));
            return addr::ObjectSt;
        }

        // 0x10FD78 / 0x10FE50's head fields of the call: ALPHA_2, TEXA, TEST_2 and the TEX1_2 A+D first.
        void screenCall(uint32_t item, ObjectCall &call)
        {
            call.alpha = peek64(item);
            if (call.alpha == 0u)
                call.alpha = 0x2Au;
            call.texa = (peek8(item + 0x1Du) & 2u) != 0u;
            call.tex1 = (peek8(item + 0x1Du) & 1u) != 0u;
            call.test = (peek8(item + 0x1Fu) & 0x40u) != 0u;
            call.mode = peek8(item + 0xAu);
            call.insertion = peek32(addr::StripTable + (call.mode & 3u) * 4u);
            call.file = peek32(item + 0x14u);
            call.page = peek8(item + 0x18u);
        }

        // Colour from an entry: +0x4A & 6 nonzero floats (2: through a pointer) times the view's +0x384, capped, from `low`
        // up; else the RGBA bytes of +0x20, each (byte + 1) times the view's +0x390 halfword, over 256 (`halve`: (byte + 1) / 2).
        Qword screenColour(const Vu0 &vu, uint32_t e, Vec low, bool halve)
        {
            const uint32_t kind = peek8(e + 0x4Au) & 6u;
            if (kind != 0u)
            {
                Vec c = ps2_vmul(loadVec(kind == 2u ? peek32(e + 0x20u) : e + 0x20u), lane(vu.vf[27], 1));
                c = _mm_max_ps(_mm_min_ps(c, vu.vf[26]), low);
                return vecWords(ftoiVec(c, 1.0f));
            }
            const uint32_t rgba = peek32(e + 0x20u);
            const uint32_t view = peek32(addr::View);
            Qword out;
            for (int i = 0; i < 4; ++i)
            {
                const uint32_t b = ((rgba >> (i * 8)) & 0xFFu) + 1u;
                out[i] = halve ? b >> 1 : static_cast<uint32_t>(static_cast<int32_t>(b) * static_cast<int16_t>(peek16(view + 0x390u + i * 4u))) >> 8;
            }
            return out;
        }

        float wordFloat(uint32_t bits)
        {
            float f;
            std::memcpy(&f, &bits, 4);
            return f;
        }

        // The game's 16:9 setting, as the screen objects' width correction reads it (*(*(0x469230) + 0x50)). With the port's
        // own 2D correction on (SC3_WIDE_2D, the window bringing the 2D back to its 4:3 shape), not at the character, weapon
        // and arena select (scene 0xB), the mission select (0x2F) nor the logos at start-up (0x1D, ADX's square came out
        // narrow): the game's narrowing on top of it made their portraits
        // and pictures a fifth too narrow (40 wide where they are 50, 46.7 apart where 58). Left out, they are as on a 4:3
        // screen.
        bool objectsAspect()
        {
            if (peek32(peek32(addr::ScreenMode) + 0x50u) == 0u)
                return false;
            if (twoD::wide2d() <= 0.0f)
                return true;
            const uint32_t scene = peek32(addr::Scene);
            return scene != 0xBu && scene != 0x2Fu && scene != 0x1Du;
        }

        // 0x110258's order: ACC = the rows times x, y, z, then vf3 = ACC + vf31.
        Vec screenPointLast(const Vu0 &vu, Vec p)
        {
            Vec acc = ps2_vmul(vu.vf[28], lane(p, 0));
            acc = ps2_vadd(acc, ps2_vmul(vu.vf[29], lane(p, 1)));
            acc = ps2_vadd(acc, ps2_vmul(vu.vf[30], lane(p, 2)));
            return ps2_vadd(acc, ps2_vmul(vu.vf[31], lane(vu.vf[0], 3)));
        }

        Qword stRow(uint32_t row) { return {peek32(row), peek32(row + 4u), peek32(row + 8u), peek32(row + 12u)}; }

        // The sprites 0x1107E0 builds for `item` (false: none): one rotated quad (four vertices of a strip) per entry.
        bool screenObjectsBuild(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t item, Vu0 &vu, ObjectCall &call,
                                const Page &pageRegs)
        {
            const uint32_t count = peek16(item + 8u);
            uint32_t e = peek32(item + 0xCu);
            if (count == 0u || e == 0u)
                return false;
            const uint32_t view = peek32(addr::View);
            screenCall(item, call);
            uint32_t prim = 0x254u;
            if (peek8(item + 0x1Cu) == 1u)
                prim ^= 0x200u;
            call.tag = (12ull << 60) | (static_cast<uint64_t>(prim) << 47) | (1ull << 46) | 1u;
            call.regs = call.tex1 ? 0x424242421EFEull : 0x424242421EFFull;
            Vec *vf = vu.vf;
            screenView(vu, view, kView2dMatrix);
            for (int i = 10; i <= 13; ++i)
                vf[i] = put(vf[i], ps2_vsub(vf[i], vf[i]), 8u);
            const bool wideFlag = (peek8(item + 0x1Fu) & 0x80u) != 0u;
            const bool aspect = objectsAspect();
            for (uint32_t n = 0; n < count; ++n, e += 0x50u)
            {
                if (peek8(e + 0x4Cu) == 0u)
                    continue;
                const Vec p = put(vf[4], ps2_vadd(loadVec(e), loadVec(e + 0x10u)), 7u);
                vf[4] = p;
                const float f21 = peekFloat(e + 0x38u);
                const float depthScale = FPU_C_OLT_S(f21, 0.0f) ? 1.0f : f21;
                vf[24] = ps2_vsub(vf[0], vf[0]);
                Vec point = screenPoint(vu, p);
                vu.q = ps2_fdiv(1.0f, vecLane(p, 2));
                point = put(point, ps2_vadd(vf[24], lane(p, 2)), 8u);
                std::memcpy(guest(kScratchpad + 0x50u, 16), &point, 16);
                const uint32_t outW = peek32(kScratchpad + 0x5Cu);
                Vec screen = put(point, ps2_vmul(point, _mm_set1_ps(depthScale)), 4u);
                screen = put(screen, ps2_vsub(screen, lane(screen, 3)), 8u);
                vf[3] = screen;
                const float z = vecLane(p, 2);
                if (!FPU_C_OLT_S(0.08f, z))
                {
                    poke32(e + 0x1Cu, outW);
                    continue;
                }
                const uint32_t table = screenTable(item, pageRegs);
                if (table == 0u)
                {
                    poke32(e + 0x1Cu, outW);
                    continue;
                }
                screen = put(screen, ps2_vmul(screen, _mm_set1_ps(vu.q)), 4u);
                ObjectSprite sprite;
                if (call.tex1)
                    sprite.tex1 = peek32(addr::ScreenTex1 + peek8(e + 0x4Bu) * 4u);
                sprite.colour = screenColour(vu, e, vf[24], false);
                static constexpr int kOrder[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
                const uint32_t order = peek8(e + 0x4Du);
                const uint32_t rows = table + peek16(e + 0x48u) * 64u;
                for (int i = 0; i < 4; ++i)
                    sprite.st[i] = order < 4u ? stRow(rows + static_cast<uint32_t>(kOrder[order][i]) * 16u)
                                              : Qword{kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord};
                call.staleSt |= order >= 4u;
                const float depth = FPU_MUL_S(FPU_DIV_S(1.0f, z), depthScale);
                uint32_t first, second;
                sinCos(rdram, ctx, runtime, vu, peekFloat(e + 0x3Cu), first, second);
                const uint8_t flags = peek8(e + 0x4Au);
                uint32_t vec = addr::ScreenVector;
                float offset = 0.0f, scale = 1.0f;
                if ((flags & 0x40u) != 0u && (aspect || wideFlag))
                {
                    if (aspect && wideFlag)
                        vec = addr::ScreenVectorAspectWide;
                    else
                    {
                        vec = aspect ? addr::ScreenVectorAspect : addr::ScreenVectorWide;
                        if ((flags & 0x80u) != 0u)
                        {
                            scale = wordFloat(aspect ? 0x3F4DB9CCu : 0x3F9F47ADu);
                            offset = 2048.0f;
                        }
                    }
                }
                const float x = FPU_ADD_S(FPU_MUL_S(FPU_SUB_S(vecLane(screen, 0), offset), scale), offset);
                const Vec size = put(loadVec(e + 0x30u), ps2_vmul(loadVec(e + 0x30u), loadVec(e + 0x40u)), 3u);
                Vec v19 = put(screen, ftoiVec(screen, 16.0f), 0xCu);
                const Vec v4 = put(loadVec(vec), ps2_vmul(loadVec(vec), size), 3u);
                const Vec v6 = _mm_castsi128_ps(_mm_setr_epi32(static_cast<int32_t>(second), static_cast<int32_t>(first), 0, 0));
                v19 = put(v19, _mm_set1_ps(x), 1u);
                const Vec v25 = ps2_vmul(v6, lane(v4, 1));
                const Vec v24 = ps2_vmul(v6, lane(v4, 0));
                Vec v20 = v19, v21 = v19, v22 = v19, v23 = v19;
                v23 = put(v23, ps2_vadd(v24, lane(v25, 1)), 1u);
                v20 = put(v20, ps2_vsub(v24, lane(v25, 0)), 2u);
                v21 = put(v21, ps2_vsub(v24, lane(v25, 1)), 1u);
                v22 = put(v22, ps2_vadd(v24, lane(v25, 0)), 2u);
                v23 = put(v23, ps2_vmul(v23, lane(v4, 2)), 1u);
                v20 = put(v20, ps2_vmul(v20, lane(v4, 3)), 2u);
                v21 = put(v21, ps2_vmul(v21, lane(v4, 2)), 1u);
                v22 = put(v22, ps2_vmul(v22, lane(v4, 3)), 2u);
                v20 = put(v20, ps2_vsub(v19, lane(v23, 0)), 1u);
                v23 = put(v23, ps2_vadd(v19, lane(v23, 0)), 1u);
                v22 = put(v22, ps2_vsub(v19, lane(v21, 0)), 1u);
                v21 = put(v21, ps2_vadd(v19, lane(v21, 0)), 1u);
                v23 = put(v23, ps2_vsub(v19, lane(v20, 1)), 2u);
                v20 = put(v20, ps2_vadd(v19, lane(v20, 1)), 2u);
                v21 = put(v21, ps2_vsub(v19, lane(v22, 1)), 2u);
                v22 = put(v22, ps2_vadd(v19, lane(v22, 1)), 2u);
                const Vec corners[4] = {v20, v21, v22, v23};
                for (int i = 0; i < 4; ++i)
                {
                    vf[20 + i] = put(corners[i], ftoiVec(corners[i], 16.0f), 3u);
                    sprite.xyz[i] = vecWords(vf[20 + i]);
                }
                vf[19] = v19;
                sprite.depth = FPU_C_OLT_S(0.0f, f21) ? depth : call.mode == 1u ? FPU_MUL_S(-f21, 12.5f) : -f21;
                sprite.inserted = true;
                poke32(e + 0x1Cu, outW);
                call.sprites.push_back(sprite);
            }
            return true;
        }

        // The sprites 0x110258 builds for `item` (false: none, also when the heap is near full: 0x10D528): one GS sprite (two
        // corners) per entry, its size +0x30 / +0x34 times +0x40, its anchor by +0x4A >> 4 & 3; dropped off the GS's range.
        bool screenSpritesBuild(uint32_t item, Vu0 &vu, ObjectCall &call, const Page &pageRegs)
        {
            if (static_cast<int32_t>(peek32(addr::Renderer + 0x2Cu) + peek32(addr::Renderer + 0x1Cu) + 0x64u) > 0x895C)
                return false;
            const uint32_t count = peek16(item + 8u);
            uint32_t e = peek32(item + 0xCu);
            if (count == 0u || e == 0u)
                return false;
            const uint32_t view = peek32(addr::View);
            screenCall(item, call);
            uint64_t prim = 0x95A0ull << 41;
            if (peek8(item + 0x1Cu) == 1u)
                prim ^= 1ull << 56;
            call.tag = ((call.tex1 ? 7ull : 6ull) << 60) | prim | 0x8000u | 1u;
            call.regs = call.tex1 ? 0x042421EEull : 0x0042421Eull;
            Vec *vf = vu.vf;
            screenView(vu, view, kView2dMatrix);
            const bool wideFlag = (peek8(item + 0x1Fu) & 0x80u) != 0u;
            const bool aspect = objectsAspect();
            // The gallery (scene 0x1F) lays out all its 2D narrowed by the game's factor (its words, shadows and glow by its own
            // code), the sprites too: each one corrected alike, a picture zoomed in (marked wide) as well, so that one
            // correction of the port's brings it all back to 4:3 (the zoomed picture changed shape between its sizes). Only
            // with that correction on (SC3_WIDE_2D): in plain 16:9 the game's own sprites are as the game makes them.
            const bool gallery = peek32(addr::Scene) == 0x1Fu && aspect && twoD::wide2d() > 0.0f;
            const bool corrected = gallery ? true : wideFlag ? !aspect : aspect;
            for (uint32_t n = 0; n < count; ++n, e += 0x50u)
            {
                if (peek8(e + 0x4Cu) == 0u)
                    continue;
                const uint32_t table = screenTable(item, pageRegs);
                if (table == 0u)
                    continue;
                const float w = peekFloat(e + 0x30u), h = peekFloat(e + 0x34u);
                if (!FPU_C_OLT_S(0.0f, w) || !FPU_C_OLT_S(0.0f, h))
                    continue;
                const float d = peekFloat(e + 0x38u);
                const float depthScale = FPU_C_OLT_S(0.0f, d) ? d : 1.0f;
                const uint8_t flags = peek8(e + 0x4Au);
                const bool fix = corrected && (flags & 0x40u) != 0u;
                ObjectSprite sprite;
                if (call.tex1)
                {
                    uint32_t index = peek8(e + 0x4Bu);
                    if (fix && index == 1u)
                        index = 2u;
                    sprite.tex1 = peek32(addr::ScreenTex1 + index * 4u);
                }
                const Vec p = put(loadVec(e), ps2_vadd(loadVec(e), loadVec(e + 0x10u)), 7u);
                vf[4] = p;
                Vec v3 = screenPointLast(vu, p);
                vu.q = ps2_fdiv(1.0f, vecLane(p, 2));
                const uint32_t kind = flags & 6u;
                if (kind != 0u)
                    vf[24] = ps2_vsub(vf[0], lane(vf[0], 3));
                if (!FPU_C_OLT_S(0.08f, peekFloat(e + 8u)))
                    continue;
                v3 = put(v3, ps2_vmul(v3, _mm_set1_ps(vu.q)), 4u);
                const float depth = FPU_MUL_S(vu.q, depthScale);
                pokeFloat(e + 0x1Cu, depth);
                Vec v6 = _mm_setr_ps(w, h, depthScale, 0.0f);
                const Vec v7 = loadVec(e + 0x40u);
                v3 = put(v3, ps2_vsub(v3, v3), 8u);
                sprite.colour = screenColour(vu, e, vf[24], true);
                Vec v8 = put(v6, ps2_vadd(v6, lane(vf[0], 3)), 3u);
                v3 = put(v3, _mm_max_ps(v3, vf[0]), 4u);
                v6 = put(v6, ps2_vmul(v6, v7), 3u);
                v8 = put(v8, ps2_vmul(v8, v7), 3u);
                const uint32_t order = peek8(e + 0x4Du);
                const uint32_t rows = table + peek16(e + 0x48u) * 64u;
                static constexpr uint32_t kRows[4][2] = {{0u, 3u}, {1u, 2u}, {2u, 1u}, {3u, 0u}};
                const uint32_t *r = kRows[order < 4u ? order : 0u];
                sprite.st[0] = stRow(rows + r[0] * 16u);
                sprite.st[1] = stRow(rows + r[1] * 16u);
                if (fix)
                {
                    const Vec a = loadVec(addr::ScreenSpriteAspect);
                    const Vec factor = lane(a, wideFlag && !gallery ? 3 : 2);
                    if ((flags & 0x80u) != 0u)
                        v3 = put(v3, ps2_vsub(v3, lane(a, 0)), 1u);
                    v6 = put(v6, ps2_vmul(v6, factor), 1u);
                    v8 = put(v8, ps2_vmul(v8, factor), 1u);
                    if ((flags & 0x80u) != 0u)
                    {
                        v3 = put(v3, ps2_vmul(v3, factor), 1u);
                        v3 = put(v3, ps2_vadd(v3, lane(a, 0)), 1u);
                    }
                }
                Vec v4 = v3;
                switch ((flags >> 4) & 3u)
                {
                case 1u:
                    v4 = put(v4, ps2_vadd(v4, v6), 3u);
                    break;
                case 2u:
                    v3 = put(v3, ps2_vsub(v3, v6), 1u);
                    v4 = put(v4, ps2_vadd(v4, v6), 2u);
                    break;
                default:
                    v3 = put(v3, ps2_vsub(v3, v6), 3u);
                    v4 = put(v4, ps2_vadd(v4, v8), 3u);
                    break;
                }
                v3 = put(v3, ftoiVec(v3, 16.0f), 7u);
                v4 = put(v4, ftoiVec(v4, 16.0f), 7u);
                vf[3] = v3;
                vf[6] = v6;
                vf[7] = v7;
                vf[8] = v8;
                if (offRange(v3) || offRange(v4))
                    continue;
                sprite.xyz[0] = vecWords(v3);
                sprite.xyz[1] = vecWords(v4);
                sprite.depth = FPU_C_OLT_S(0.0f, d) ? depth : call.mode == 1u ? FPU_MUL_S(-d, 12.5f) : -d;
                sprite.inserted = true;
                call.sprites.push_back(sprite);
            }
            return true;
        }

        // The sprites 0x112148 builds for `item` (false: none, also when the heap is near full): one GS sprite per entry at
        // its position (+0 plus +0x10, w +0xC) through the view's 3D matrix, w out to +0x1C, drawn when w is over 0.08; its
        // half size +0x30 / +0x34 times the view's +0x388 / +0x38C, +0x40 and Q times the view's +0x380, centred; Z times
        // +0x38, the depth Q times +0x38. Dropped off the GS's range.
        bool billboardsBuild(uint32_t item, Vu0 &vu, ObjectCall &call, const Page &pageRegs)
        {
            if (static_cast<int32_t>(peek32(addr::Renderer + 0x2Cu) + peek32(addr::Renderer + 0x1Cu) + 0x64u) > 0x895C)
                return false;
            const uint32_t count = peek16(item + 8u);
            uint32_t e = peek32(item + 0xCu);
            if (count == 0u || e == 0u)
                return false;
            const uint32_t view = peek32(addr::View);
            screenCall(item, call);
            uint64_t prim = 0x95A0ull << 41;
            if (peek8(item + 0x1Cu) == 1u)
                prim ^= 1ull << 56;
            call.tag = ((call.tex1 ? 7ull : 6ull) << 60) | prim | 0x8000u | 1u;
            call.regs = call.tex1 ? 0x042421EEull : 0x0042421Eull;
            Vec *vf = vu.vf;
            screenView(vu, view, kView3dMatrix);
            for (uint32_t n = 0; n < count; ++n, e += 0x50u)
            {
                if (peek8(e + 0x4Cu) == 0u)
                    continue;
                const uint32_t table = screenTable(item, pageRegs);
                if (table == 0u)
                    continue;
                ObjectSprite sprite;
                if (call.tex1)
                    sprite.tex1 = peek32(addr::ScreenTex1 + peek8(e + 0x4Bu) * 4u);
                const Vec p = put(loadVec(e), ps2_vadd(loadVec(e), loadVec(e + 0x10u)), 7u);
                vf[4] = p;
                Vec acc = ps2_vmul(vf[28], lane(p, 0));
                acc = ps2_vadd(acc, ps2_vmul(vf[29], lane(p, 1)));
                acc = ps2_vadd(acc, ps2_vmul(vf[30], lane(p, 2)));
                Vec v3 = ps2_vadd(acc, ps2_vmul(vf[31], lane(p, 3)));
                const float w = vecLane(v3, 3);
                vu.q = ps2_fdiv(1.0f, w);
                const uint8_t flags = peek8(e + 0x4Au);
                if ((flags & 6u) != 0u)
                    vf[24] = ps2_vsub(vf[0], lane(vf[0], 3));
                pokeFloat(e + 0x1Cu, w);
                vf[3] = v3;
                if (!FPU_C_OLT_S(0.08f, w))
                    continue;
                v3 = put(v3, ps2_vmul(v3, _mm_set1_ps(vu.q)), 7u);
                vf[1] = put(vf[1], _mm_set1_ps(vu.q), 1u);
                const float depth = FPU_MUL_S(vu.q, peekFloat(e + 0x38u));
                Vec v6 = loadVec(e + 0x30u);
                const Vec v7 = loadVec(e + 0x40u);
                v6 = put(v6, ps2_vmul(v6, lane(vf[27], 2)), 1u);
                v3 = put(v3, ps2_vsub(v3, v3), 8u);
                sprite.colour = screenColour(vu, e, vf[24], false);
                v6 = put(v6, ps2_vmul(v6, lane(vf[27], 3)), 2u);
                v6 = put(v6, ps2_vmul(v6, v7), 3u);
                v3 = put(v3, ps2_vmul(v3, lane(v6, 2)), 4u);
                vf[2] = put(vf[2], ps2_vmul(vf[1], vf[27]), 1u);
                const uint32_t order = peek8(e + 0x4Du);
                const uint32_t rows = table + peek16(e + 0x48u) * 64u;
                static constexpr uint32_t kRows[4][2] = {{0u, 3u}, {1u, 2u}, {2u, 1u}, {3u, 0u}};
                const uint32_t *r = kRows[order < 4u ? order : 0u];
                sprite.st[0] = stRow(rows + r[0] * 16u);
                sprite.st[1] = stRow(rows + r[1] * 16u);
                v6 = put(v6, ps2_vmul(v6, lane(vf[2], 0)), 3u);
                Vec v4 = v3;
                v3 = put(v3, ps2_vsub(v3, v6), 3u);
                v4 = put(v4, ps2_vadd(v4, v6), 3u);
                v3 = put(v3, ftoiVec(v3, 16.0f), 7u);
                v4 = put(v4, ftoiVec(v4, 16.0f), 7u);
                vf[3] = v3;
                vf[4] = v4;
                vf[6] = v6;
                vf[7] = v7;
                if (offRange(v3) || offRange(v4))
                    continue;
                sprite.xyz[0] = vecWords(v3);
                sprite.xyz[1] = vecWords(v4);
                sprite.depth = depth;
                sprite.inserted = true;
                call.sprites.push_back(sprite);
            }
            return true;
        }

        // A sprite's packet from its DMA tag slot: 0x1107E0's 12 registers (NOP or TEX1_2, NOP, ALPHA_2, RGBAQ, four ST /
        // XYZF2), after 0x10FE50's TEXA / TEST_2 packets.
        std::vector<Qword> screenHead(const ObjectCall &call)
        {
            std::vector<Qword> w;
            if (call.texa)
            {
                w.push_back({0x10000002u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({1u, 0x10000000u, 0xEu, 0u});
                w.push_back({0x80u, 0x80u, 0x3Bu, 0u});
            }
            if (call.test)
            {
                w.push_back({0x10000002u, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({1u, 0x10000000u, 0xEu, 0u});
                w.push_back({0x30000u, 0u, 0x48u, 0u});
            }
            w.push_back({kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord});
            w.push_back({static_cast<uint32_t>(call.tag), static_cast<uint32_t>(call.tag >> 32), static_cast<uint32_t>(call.regs),
                         static_cast<uint32_t>(call.regs >> 32)});
            return w;
        }

        std::vector<Qword> screenObjectWords(const ObjectCall &call, const ObjectSprite &sprite)
        {
            std::vector<Qword> w = screenHead(call);
            w.push_back(call.tex1 ? Qword{sprite.tex1, 0u, 0x15u, 0u} : Qword{0u, 0u, 0u, 0u});
            w.push_back({0u, 0u, 0u, 0u});
            w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
            w.push_back(sprite.colour);
            for (int i = 0; i < 4; ++i)
            {
                w.push_back(sprite.st[i]);
                w.push_back(sprite.xyz[i]);
            }
            return w;
        }

        // 0x110258's: [TEX1_2,] ALPHA_2, RGBAQ, two ST / XYZF2; with TEST_2 a CNT of two after it puts TEST_2 back (0x5002D).
        std::vector<Qword> screenSpriteWords(const ObjectCall &call, const ObjectSprite &sprite)
        {
            std::vector<Qword> w = screenHead(call);
            if (call.tex1)
                w.push_back({sprite.tex1, 0u, 0x15u, 0u});
            w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
            w.push_back(sprite.colour);
            for (int i = 0; i < 2; ++i)
            {
                w.push_back(sprite.st[i]);
                w.push_back(sprite.xyz[i]);
            }
            if (call.test)
            {
                w.push_back({kUnknownWord, kUnknownWord, kUnknownWord, kUnknownWord});
                w.push_back({1u, 0x10000000u, 0xEu, 0u});
                w.push_back({0x5002Du, 0u, 0x48u, 0u});
            }
            return w;
        }

        // 0x112148's: [TEX1_2,] ALPHA_2, RGBAQ, two ST / XYZ2.
        std::vector<Qword> billboardWords(const ObjectCall &call, const ObjectSprite &sprite)
        {
            std::vector<Qword> w = screenHead(call);
            if (call.tex1)
                w.push_back({sprite.tex1, 0u, 0x15u, 0u});
            w.push_back({static_cast<uint32_t>(call.alpha), static_cast<uint32_t>(call.alpha >> 32), 0x43u, 0u});
            w.push_back(sprite.colour);
            for (int i = 0; i < 2; ++i)
            {
                w.push_back(sprite.st[i]);
                w.push_back(sprite.xyz[i]);
            }
            return w;
        }

        // The page an object-like item draws from (false: its draws stay the game's), as objectsDraw takes it.
        bool screenPage(uint32_t item, Page &pageRegs, BuilderStats &stats)
        {
            const uint32_t file = peek32(item + 0x14u);
            const uint32_t uploads = peek8(item + 0x1Au), head = peek8(item + 0x1Cu);
            if (head > 2u || !fileAddress(file) || (head != 0u && peek32(item + 0x10u) == 0u) || peek8(item + 0xAu) > 3u ||
                (uploads != 0u && head == 0u && (peek8(file) == 2u || peek8(file) == 3u)))
                return false;
            return head == 0u ? page(file, peek8(item + 0x18u), pageRegs, stats)
                   : head == 2u ? copiedPage(file, pageRegs, stats)
                                : blockPage(file, pageRegs, stats, ~0u) && pageRegs.hasAlpha;
        }

        using ScreenBuild = bool (*)(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, Vu0 &, ObjectCall &, const Page &);

        bool screenSpritesBuildHook(uint8_t *, R5900Context *, PS2Runtime *, uint32_t item, Vu0 &vu, ObjectCall &call, const Page &pageRegs)
        {
            return screenSpritesBuild(item, vu, call, pageRegs);
        }

        bool billboardsBuildHook(uint8_t *, R5900Context *, PS2Runtime *, uint32_t item, Vu0 &vu, ObjectCall &call, const Page &pageRegs)
        {
            return billboardsBuild(item, vu, call, pageRegs);
        }

        void screenItemDraw(uint32_t address, ScreenBuild build, ObjectWords words, const char *name, BuilderStats &stats,
                            std::map<uint32_t, uint64_t> &forms, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            State &s = g_state;
            ++stats.calls;
            const uint32_t item = getRegU32(ctx, 4);
            const uint32_t uploads = peek8(item + 0x1Au), head = peek8(item + 0x1Cu);
            const bool sprites = address != addr::ScreenObjects;
            ++forms[(uploads << 24) | (head << 16) | (peek8(item + 0x1Du) << 8) | peek8(item + 0x1Fu)];
            relocateItemFile(item, rdram, ctx, runtime);
            if (address == addr::Billboards && (peek16(item + 8u) == 0u || peek32(item + 0xCu) == 0u))
            {
                ++stats.native;
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            Page pageRegs;
            const uint64_t reasons = stats.noFile + stats.noBlock + stats.noTexture;
            const bool pageless = !sprites && peek32(item + 0x14u) == 0u && peek32(item + 0x10u) == 0u;
            if ((sprites && peek8(item + 0xBu) != 0u) || (!pageless && !screenPage(item, pageRegs, stats)))
            {
                ++stats.toGs;
                if (stats.noFile + stats.noBlock + stats.noTexture == reasons && ++s.screenItemsGsLogged <= 8u)
                    std::fprintf(stderr, "[sc3:2d] %s to the GS: item %#x count %u insertion %u prim %#x file %#x page %u head %u uploads %u, block %#x\n", name, item,
                                 peek16(item + 8u), peek8(item + 0xAu), peek8(item + 0xBu), peek32(item + 0x14u), peek8(item + 0x18u), peek8(item + 0x1Cu),
                                 peek8(item + 0x1Au), peek32(item + 0x10u));
                callOriginal(address, rdram, ctx, runtime);
                return;
            }
            Vu0 vu;
            loadVu0(vu, ctx);
            ObjectCall call;
            const bool built = build(rdram, ctx, runtime, item, vu, call, pageRegs);
            if (call.staleSt)
            {
                ++stats.toGs;
                callOriginal(address, rdram, ctx, runtime);
                return;
            }
            if (!sprites && peek16(item + 8u) != 0u && peek32(item + 0xCu) != 0u)
                poke8(item + 0xBu, 2u);
            if (built)
                poke32(addr::StripInsertion, call.insertion);
            GsMaterial m = spriteMaterial(pageRegs, head == 1u ? pageRegs.alpha : call.alpha);
            m.prim = decodePrim(static_cast<uint32_t>(call.tag >> 47) & 0x7FFu);
            if (!sprites)
                m.prim.type = GS_PRIM_TRIANGLE;
            if (head == 1u ? pageRegs.hasTest : call.test)
            {
                m.test = head == 1u ? pageRegs.test : 0x30000u;
                m.testFromTarget = false;
            }
            for (const ObjectSprite &o : call.sprites)
            {
                if (!o.inserted)
                    continue;
                if (call.tex1)
                    m.tex1 = o.tex1;
                const uint64_t key = newKey();
                if (sprites)
                {
                    const GsVertex corners[2] = {stripVertex(o.st[0], o.colour, o.xyz[0]), stripVertex(o.st[1], o.colour, o.xyz[1])};
                    drawKeyed(key, m, corners, 2u);
                }
                else
                {
                    GsVertex v[4];
                    for (int i = 0; i < 4; ++i)
                        v[i] = stripVertex(o.st[i], o.colour, o.xyz[i]);
                    const GsVertex triangles[6] = {v[0], v[1], v[2], v[1], v[2], v[3]};
                    drawKeyed(key, m, triangles, 6u);
                }
                if (insert2d(key, call.mode, o.depth) != Linked::Yes)
                    discard(key);
                else
                {
                    stats.sprites += 1u;
                    ++stats.markers;
                }
            }
            storeVu0(vu, ctx);
            ++stats.native;
            ctx->pc = getRegU32(ctx, 31);
        }

        void screenObjectsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            screenItemDraw(addr::ScreenObjects, screenObjectsBuild, screenObjectWords, "screen objects", g_state.screenObjects,
                           g_state.screenObjectForms, rdram, ctx, runtime);
        }

        void screenSpritesDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            screenItemDraw(addr::ScreenSprites, screenSpritesBuildHook, screenSpriteWords, "screen sprites", g_state.screenSprites,
                           g_state.screenSpriteForms, rdram, ctx, runtime);
        }

        void billboardsDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            screenItemDraw(addr::Billboards, billboardsBuildHook, billboardWords, "billboards", g_state.billboards, g_state.billboardForms, rdram,
                           ctx, runtime);
        }

        void screenObjects(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            trackItem(screenObjectsDraw, g_state.screenObjects, rdram, ctx, runtime);
        }

        void screenSprites(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            trackItem(screenSpritesDraw, g_state.screenSprites, rdram, ctx, runtime);
        }

        void billboards(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { trackItem(billboardsDraw, g_state.billboards, rdram, ctx, runtime); }

        // ---- frame

        bool readLeaves(const std::string &path)
        {
            std::ifstream file(path);
            std::string line;
            while (std::getline(file, line))
            {
                std::istringstream fields(line);
                Leaf leaf;
                std::string offset, size;
                if (!(fields >> leaf.name >> offset >> size))
                    continue;
                leaf.offset = std::strtoull(offset.c_str(), nullptr, 16);
                leaf.size = static_cast<uint32_t>(std::strtoul(size.c_str(), nullptr, 16));
                if (leaf.name.rfind("elf/", 0) == 0)
                    g_state.elfFiles.push_back(leaf);
                else
                    g_state.leaves.push_back(leaf);
            }
            std::sort(g_state.leaves.begin(), g_state.leaves.end(), [](const Leaf &a, const Leaf &b) { return a.offset < b.offset; });
            return !g_state.leaves.empty();
        }
        void prepare(uint8_t *rdram, PS2Runtime *runtime)
        {
            State &s = g_state;
            if (s.rdram)
                return;
            s.rdram = rdram;
            s.scratchpad = bozo::port::scratchpad(runtime);
            for (const Leaf &file : s.elfFiles)
            {
                const packs::LoadedImages::Bound bound = s.loaded.bind(s.pack, s.rdram, file.name, static_cast<uint32_t>(file.offset), file.size, false);
                if (!bound.image.file)
                    std::fprintf(stderr, "[sc3:2d] %s: not the ELF's image (crc %#x), its draws are lost\n", file.name.c_str(), bound.crc);
            }
        }

        // The texture files inside the ELF are bound as the ELF has them, before the game relocates their pointers.
        void gameStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            prepare(rdram, runtime);
            fn::GameStart(rdram, ctx, runtime);
        }

        template <void (*Hook)(uint8_t *, R5900Context *, PS2Runtime *)>
        void hooked(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            prepare(rdram, runtime);
            Hook(rdram, ctx, runtime);
        }

        void report()
        {
            State &s = g_state;
            if (++s.frames % 250u != 0u)
                return;
            std::string misses;
            char item[96];
            for (const auto &[tex0, n] : s.textureMisses)
            {
                std::snprintf(item, sizeof(item), " tbp %#x psm %#x cbp %#x x%llu", static_cast<unsigned>(tex0 & 0x3FFFu),
                              static_cast<unsigned>((tex0 >> 20) & 0x3Fu), static_cast<unsigned>((tex0 >> 37) & 0x3FFFu),
                              static_cast<unsigned long long>(n));
                misses += item;
            }
            s.textureMisses.clear();
            statsLine("[sc3:2d] 250 frames: leaves bound %llu (not the pack's %llu), frame pages %llu;%s\n", static_cast<unsigned long long>(s.bound),
                      static_cast<unsigned long long>(s.boundBad), static_cast<unsigned long long>(s.frameTextures), misses.empty() ? " no texture misses" : misses.c_str());
            s.frameTextures = 0;
            const auto builder = [](const char *name, BuilderStats &b)
            {
                if (b.calls != 0u)
                    statsLine("[sc3:2d]   %s: %llu calls, %llu native, %llu sprites, %llu lost (no file %llu, no block %llu, no texture %llu), %llu pages dropped\n", name,
                              static_cast<unsigned long long>(b.calls), static_cast<unsigned long long>(b.native), static_cast<unsigned long long>(b.sprites),
                              static_cast<unsigned long long>(b.toGs), static_cast<unsigned long long>(b.noFile), static_cast<unsigned long long>(b.noBlock),
                              static_cast<unsigned long long>(b.noTexture), static_cast<unsigned long long>(b.dropped));
                b = BuilderStats{};
            };
            builder("labels 0x1388E8", s.labels);
            builder("triangles 0x124C80", s.triangles);
            builder("text 0x11EA80", s.text);
            builder("quads 0x123340", s.quads);
            builder("lines 0x1223D0", s.lines);
            builder("shaded lines 0x1220C0", s.shadedLines);
            builder("icons 0x1280F8", s.icons);
            builder("screen effects 0x12C690 / 0x12C7E0", s.effects);
            builder("strips 0x1134A0", s.strips);
            builder("screen strips 0x114B50", s.screenStrips);
            builder("objects 0x110E50", s.objects);
            builder("screen objects 0x1107E0", s.screenObjects);
            builder("screen sprites 0x110258", s.screenSprites);
            builder("billboards 0x112148", s.billboards);
        }

    }
    }

    void twoD::shutdown()
    {
        texture_dump::stopExports();
        g_owner.reset();
    }

    void twoD::contextOffset(float &dx, float &dy)
    {
        dx = dy = 0.0f;
        if (!g_state.ready || g_state.rdram == nullptr)
            return;
        const uint32_t ofx = peek16(addr::XyoffsetShadow + 0x28u), ofy = peek16(addr::XyoffsetShadow + 0x2Cu);
        if (ofx == 0u && ofy == 0u)
            return; // not written yet
        // Against the frame's origin, not the stored XYOFFSET_1: at the character select 0x12CB40 writes both to
        // (0x7600, 0x77E0).
        dx = (static_cast<float>(ofx) - static_cast<float>(0x6C00)) / 16.0f;
        dy = (static_cast<float>(ofy) - static_cast<float>(0x7200)) / 16.0f;
    }

    void twoD::state(bozo::state::Archive &a, Runtime *runtime)
    {
        State &s = g_state;
        if (a.loading() && !s.rdram)
        {
            s.rdram = runtime->memory.ram();
            s.scratchpad = bozo::port::scratchpad(runtime);
        }
        imagesState(a, s.loaded, s.pack);
        leavesState(a, s.leaves);
        bozo::state::fields(a, s.olkLbn, s.requestDest, s.requestPos, s.requestPending, s.nextKey, s.frames, s.uploadFilesSeen, s.pageCopies,
                            s.movies, s.movieDests, s.moviePages);
        if (!a.loading())
            return;
        s.effectSlot.reset();
        for (auto &[block, copy] : s.pageCopies)
            if (copy.resolved)
            {
                BuilderStats unused;
                copy.resolved = copiedBlockPage(copy, copy.resolvedPage, unused);
            }
    }

    void twoD::install(Registry &runtime)
    {
        const char *mode = std::getenv("SC3_NATIVE_2D");
        const char *path = std::getenv("SC3_2D_PACK");
        if (mode && *mode == '0')
            return;
        if (!path || !*path)
        {
            std::fprintf(stderr, "[sc3:2d] no SC3_2D_PACK (build/sc3_2d.pack): no 2D is drawn\n");
            return;
        }
        State &s = g_state;
        if (!s.pack.load(path))
        {
            std::fprintf(stderr, "[sc3:2d] %s: %s\n", path, s.pack.error().c_str());
            return;
        }
        std::string stem = path;
        const size_t dot = stem.rfind('.');
        stem = dot == std::string::npos ? stem : stem.substr(0, dot);
        const std::string leaves = stem + ".leaves";
        if (!s.textures.load(stem + "_textures.pack"))
        {
            std::fprintf(stderr, "[sc3:2d] %s_textures.pack: not a PS2XTEX1 pack\n", stem.c_str());
            return;
        }
        if (!readLeaves(leaves))
        {
            std::fprintf(stderr, "[sc3:2d] %s: no leaves\n", leaves.c_str());
            return;
        }
        texture_dump::startExport("the 2D pack", "2d", [] { exportPages(); });
        runtime.registerFunction(addr::GameStart, &gameStart);
        runtime.registerFunction(addr::Labels, &hooked<labels>);
        runtime.registerFunction(addr::Triangle, &hooked<triangle>);
        runtime.registerFunction(addr::Text, &hooked<text>);
        runtime.registerFunction(addr::Quad, &hooked<quad>);
        runtime.registerFunction(addr::Line, &hooked<line>);
        runtime.registerFunction(addr::ShadedLine, &hooked<shadedLine>);
        runtime.registerFunction(addr::Icon, &hooked<icon>);
        runtime.registerFunction(addr::EffectLayer, &hooked<screenEffectLayer>);
        runtime.registerFunction(addr::EffectInline, &hooked<screenEffectInline>);
        runtime.registerFunction(addr::DepthBuffer, &hooked<depthBuffer>);
        runtime.registerFunction(addr::Strips, &hooked<strips>);
        runtime.registerFunction(addr::ScreenStrips, &hooked<screenStrips>);
        runtime.registerFunction(addr::PageCopy, &hooked<pageCopy>);
        runtime.registerFunction(addr::PageCopyClut, &hooked<pageCopy>);
        runtime.registerFunction(addr::PageCopyCbp, &hooked<pageCopy>);
        runtime.registerFunction(addr::Objects, &hooked<objects>);
        runtime.registerFunction(addr::ScreenObjects, &hooked<screenObjects>);
        runtime.registerFunction(addr::ScreenSprites, &hooked<screenSprites>);
        runtime.registerFunction(addr::Billboards, &hooked<billboards>);
        runtime.registerFunction(addr::FontUpload, &hooked<upload>);
        runtime.registerFunction(addr::LabelsUpload, &hooked<upload>);
        runtime.registerFunction(addr::IconsUpload, &hooked<upload>);
        runtime.registerFunction(addr::UploadItem, &hooked<uploadItem>);
        runtime.registerFunction(addr::MovieCopy, &hooked<movieCopy>);
        runtime.registerFunction(addr::FilePixels, &hooked<filePixels>);
        s.ready = true;
        std::fprintf(stderr, "[sc3:2d] native 2D: %s, %zu leaves with texture pages\n", path, s.pack.files().size());
    }

    void twoD::frameDone()
    {
        if (g_state.ready)
            report();
    }

    void twoD::noteRequest(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
    {
        if (!g_state.ready)
            return;
        prepare(rdram, runtime);
        fileRequest(rdram, ctx, runtime);
    }

    void twoD::noteReadBefore(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
    {
        if (!g_state.ready)
            return;
        prepare(rdram, runtime);
        cdRead(rdram, ctx, runtime);
    }

    void twoD::noteReadAfter(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
    {
        if (g_state.ready)
            cdReadAfter(rdram, ctx, runtime);
    }

    namespace
    {
        // The start-up screens (scenes 0x0, 0x1, the memory card's 0x22 and 0x23) come before the save, and the game's
        // 16:9 setting in it, is read: they take the setting the port last saw, kept in the card folder
        // (screen_wide.txt), while that card holds this game's save; with none, the console's shape the game starts in
        // (options::wideStart). Once the game is past them, its own setting, noted when it changes.
        std::filesystem::path g_cardFolder;
        bool g_bootWide = false, g_bootOver = false;
        int g_noted = -1;
        std::atomic<bool> g_shownWide{false};

        bool cardHoldsSave()
        {
            // A save's folder carries the disc's serial (BESCES-53312SC3): its first ten characters (SCES-53312; a mod's
            // serial goes on after them, SCES-53312-RAE).
            const std::string serial = std::string(region::kSerial).substr(0, 10);
            std::error_code error;
            for (const char *card : {"mc0", "mc1"})
                for (const auto &entry : std::filesystem::directory_iterator(g_cardFolder / card, error))
                    if (entry.is_directory(error) && entry.path().filename().string().find(serial) != std::string::npos)
                        return true;
            return false;
        }

        void noteSetting(bool wide)
        {
            if (g_cardFolder.empty() || g_noted == (wide ? 1 : 0))
                return;
            g_noted = wide ? 1 : 0;
            std::ofstream(g_cardFolder / "screen_wide.txt") << g_noted << '\n';
        }
    }

    void twoD::setCardFolder(const std::string &folder)
    {
        g_cardFolder = folder;
        if (!g_cardFolder.empty())
            std::ifstream(g_cardFolder / "screen_wide.txt") >> g_noted;
        g_bootWide = !g_cardFolder.empty() && cardHoldsSave() ? g_noted == 1 : options::wideStart();
        g_shownWide = g_bootWide;
    }

    void twoD::noteScreenWide() { g_shownWide = screenWide(); }

    bool twoD::shownWide() { return g_shownWide; }

    bool twoD::screenWide()
    {
        if (!g_state.ready || g_state.rdram == nullptr)
            return g_bootWide;
        const uint32_t scene = peek32(addr::Scene);
        const bool startUp = scene <= 0x1u || scene == 0x22u || scene == 0x23u;
        if (!startUp)
            g_bootOver = true;
        if (startUp && !g_bootOver)
            return g_bootWide;
        const uint32_t mode = peek32(addr::ScreenMode);
        const bool wide = mode != 0u && peek32(mode + 0x50u) != 0u;
        noteSetting(wide);
        return wide;
    }

    uint32_t twoD::scene()
    {
        if (!g_state.ready || g_state.rdram == nullptr)
            return ~0u;
        return peek32(addr::Scene);
    }

    namespace
    {
        float wideSetting(const char *name, float fallback, float low, float high)
        {
            const char *text = std::getenv(name);
            if (!text || !*text)
                return fallback;
            const float value = std::strtof(text, nullptr);
            return value >= low && value <= high ? value : fallback;
        }
    }

    namespace
    {
        std::atomic<float> g_wide2d{wideSetting("SC3_WIDE_2D", 0.0f, 0.0f, 1.0f)};
    }

    // SC3_WIDE_ZOOM's value, else on or off in the settings window (on: 1.1, the value the sun's and the lenses'
    // corrections are measured with; off: none).
    namespace
    {
        std::atomic<float> g_wideZoom{wideSetting("SC3_WIDE_ZOOM", 1.0f, 1.0f, 4.0f / 3.0f)};
    }
    float twoD::wideZoom() { return g_wideZoom.load(std::memory_order_relaxed); }
    void twoD::setWideZoomOn(bool on) { g_wideZoom.store(on ? kWideZoomOn : 1.0f, std::memory_order_relaxed); }
    float twoD::wide2d() { return g_wide2d.load(std::memory_order_relaxed); }
    void twoD::setWide2d(float amount) { g_wide2d.store(std::clamp(amount, 0.0f, 1.0f), std::memory_order_relaxed); }

    bool twoD::dump2d()
    {
        static const bool on = wideSetting("SC3_2D_DUMP", 0.0f, 0.0f, 1.0f) >= 0.5f;
        return on;
    }

    void twoD::setMoviePictures(MoviePicture pictures) { g_state.moviePictures = pictures; }

    bool twoD::drawsMovie(uint32_t handle)
    {
        const State &s = g_state;
        if (!s.ready || !s.moviePictures)
            return false;
        const auto it = s.movies.find(handle);
        return it != s.movies.end() && it->second.copied != 0u && s.frames - it->second.copied <= 60u;
    }
}
