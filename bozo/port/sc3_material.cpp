// A rewritten builder's GS draw in the Renderer's terms: the registers it computed become a Material, its sprites and lines
// triangles.
#include "sc3_draw.h"

#include "bozo/render/texture_replace.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace sc3::draw
{
    using bozo::render::Material;
    using bozo::render::Vertex;

    const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    GsPrim decodePrim(uint32_t bits)
    {
        GsPrim p;
        p.type = static_cast<GSPrimType>(bits & 7u);
        p.iip = (bits >> 3) & 1u;
        p.tme = (bits >> 4) & 1u;
        p.fge = (bits >> 5) & 1u;
        p.abe = (bits >> 6) & 1u;
        p.aa1 = (bits >> 7) & 1u;
        p.fst = (bits >> 8) & 1u;
        p.ctxt = (bits >> 9) & 1u;
        return p;
    }

    GsTex0 decodeTex0(uint64_t v)
    {
        GsTex0 t;
        t.tbp = static_cast<uint32_t>(v & 0x3FFFu);
        t.tbw = static_cast<uint32_t>((v >> 14) & 0x3Fu);
        t.psm = static_cast<uint32_t>((v >> 20) & 0x3Fu);
        t.tw = static_cast<uint32_t>((v >> 26) & 0xFu);
        t.th = static_cast<uint32_t>((v >> 30) & 0xFu);
        t.tcc = static_cast<uint32_t>((v >> 34) & 1u);
        t.tfx = static_cast<uint32_t>((v >> 35) & 3u);
        t.cbp = static_cast<uint32_t>((v >> 37) & 0x3FFFu);
        t.cpsm = static_cast<uint32_t>((v >> 51) & 0xFu);
        t.csm = static_cast<uint32_t>((v >> 55) & 1u);
        t.csa = static_cast<uint32_t>((v >> 56) & 0x1Fu);
        t.cld = static_cast<uint32_t>((v >> 61) & 7u);
        return t;
    }

    namespace
    {
        struct Mapping
        {
            float scaleU = 1.0f, scaleV = 1.0f, offsetU = 0.0f, offsetV = 0.0f;
        };

        Vertex toVertex(const GsVertex &g, const Mapping &map, uint32_t rgba, uint32_t z)
        {
            Vertex v;
            v.x = g.x;
            v.y = g.y;
            v.z = static_cast<float>(z);
            const float q = g.q != 0.0f ? g.q : 1.0f;
            v.u = g.s / q * map.scaleU - map.offsetU;
            v.v = g.t / q * map.scaleV - map.offsetV;
            v.q = q > 0.0f ? q : 1.0f;
            v.rgba = rgba;
            v.fog = g.fog;
            return v;
        }

        void corners(std::vector<Vertex> &out, Vertex a, Vertex b, Vertex c, Vertex d)
        {
            out.push_back(a);
            out.push_back(b);
            out.push_back(c);
            out.push_back(b);
            out.push_back(d);
            out.push_back(c);
        }

        // The GS fills the pixels whose integer coordinate lies in [x0, x1); the Renderer centres pixel i on it (i - 0.5 to i + 0.5).
        float coveredEdge(float edge) { return std::ceil(edge) - 0.5f; }

        void toCoveredEdges(float &a, float &b, float &ta, float &tb)
        {
            const float a1 = coveredEdge(a), b1 = coveredEdge(b);
            if (a != b)
            {
                const float slope = (tb - ta) / (b - a);
                const float ta1 = ta + (a1 - a) * slope;
                tb += (b1 - b) * slope;
                ta = ta1;
            }
            a = a1;
            b = b1;
        }

        void sprites(const GsVertex *in, uint32_t count, const Mapping &map, std::vector<Vertex> &out)
        {
            for (uint32_t i = 0; i + 1u < count; i += 2u)
            {
                const GsVertex &p = in[i], &q = in[i + 1u];
                const uint32_t rgba = q.rgba, z = q.z;
                Vertex a = toVertex(p, map, rgba, z), d = toVertex(q, map, rgba, z);
                toCoveredEdges(a.x, d.x, a.u, d.u);
                toCoveredEdges(a.y, d.y, a.v, d.v);
                Vertex b = a, c = a;
                b.x = d.x;
                b.u = d.u;
                c.y = d.y;
                c.v = d.v;
                corners(out, a, b, c, d);
            }
        }

        void line(const GsVertex &p, const GsVertex &q, bool shaded, const Mapping &map, std::vector<Vertex> &out)
        {
            Vertex a = toVertex(p, map, shaded ? p.rgba : q.rgba, p.z), d = toVertex(q, map, q.rgba, q.z);
            const float dx = d.x - a.x, dy = d.y - a.y;
            const bool wide = std::fabs(dx) >= std::fabs(dy);
            const float ox = wide ? 0.0f : 0.5f, oy = wide ? 0.5f : 0.0f;
            Vertex a0 = a, a1 = a, d0 = d, d1 = d;
            a0.x -= ox;
            a0.y -= oy;
            a1.x += ox;
            a1.y += oy;
            d0.x -= ox;
            d0.y -= oy;
            d1.x += ox;
            d1.y += oy;
            corners(out, a0, a1, d0, d1);
        }

        void triangle(const GsVertex &a, const GsVertex &b, const GsVertex &c, bool shaded, const Mapping &map, std::vector<Vertex> &out)
        {
            out.push_back(toVertex(a, map, shaded ? a.rgba : c.rgba, a.z));
            out.push_back(toVertex(b, map, shaded ? b.rgba : c.rgba, b.z));
            out.push_back(toVertex(c, map, c.rgba, c.z));
        }

        size_t outputVertices(uint32_t type, uint32_t count)
        {
            switch (type)
            {
            case GS_PRIM_SPRITE:
            case GS_PRIM_LINE: return count / 2u * 6u;
            case GS_PRIM_LINESTRIP: return count > 1u ? (count - 1u) * 6u : 0u;
            case GS_PRIM_TRISTRIP:
            case GS_PRIM_TRIFAN: return count > 2u ? (count - 2u) * 3u : 0u;
            case GS_PRIM_POINT: return 0u;
            default: return count / 3u * 3u;
            }
        }

        struct Window
        {
            uint32_t first = 0, size = 0;
            bool clamp = false;
        };

        // CLAMP's mode and fields along one axis, against the image's size: the texels the draw addresses.
        Window windowOf(uint32_t mode, uint32_t min, uint32_t max, uint32_t size)
        {
            Window w;
            w.size = size;
            if (mode == 3u) // REGION_REPEAT: (u & MIN) | MAX
            {
                w.first = std::min(max, size - 1u);
                w.size = std::min(min + 1u, size - w.first);
            }
            else if (mode == 2u) // REGION_CLAMP: MIN..MAX
            {
                w.first = std::min(min, size - 1u);
                w.size = std::min(max >= min ? max - min + 1u : 1u, size - w.first);
                w.clamp = true;
            }
            else
                w.clamp = mode == 1u;
            return w;
        }

        using TexturePtr = std::shared_ptr<const bozo::render::Texture>;

        // A window smaller than the image is an image of its own, kept for the program's life: only then does the GPU's wrap do
        // what the GS's addressing does.
        TexturePtr windowImage(const TexturePtr &image, const Window &u, const Window &v, uint64_t clamp)
        {
            static std::map<std::pair<uint64_t, uint64_t>, TexturePtr> windows;
            const std::pair<uint64_t, uint64_t> key{image->key, clamp};
            const auto it = windows.find(key);
            if (it != windows.end())
                return it->second;
            auto out = std::make_shared<bozo::render::Texture>();
            out->width = u.size;
            out->height = v.size;
            out->rgba.resize(static_cast<size_t>(u.size) * v.size);
            for (uint32_t y = 0; y < v.size; ++y)
                for (uint32_t x = 0; x < u.size; ++x)
                    out->rgba[static_cast<size_t>(y) * u.size + x] = image->rgba[static_cast<size_t>(v.first + y) * image->width + u.first + x];
            out->key = (image->key * 0x9E3779B97F4A7C15ull) ^ clamp;
            out->asset = image->asset;
            windows.emplace(key, out);
            return out;
        }

        // TEST as the Renderer has it. AFAIL RGB_ONLY with ATST NEVER is a write mask (0x3001): RGB written, not alpha or Z.
        void fromTest(uint64_t test, Material &m)
        {
            const uint32_t ate = static_cast<uint32_t>(test & 1u), atst = static_cast<uint32_t>((test >> 1) & 7u);
            const uint32_t aref = static_cast<uint32_t>((test >> 4) & 0xFFu), afail = static_cast<uint32_t>((test >> 12) & 3u);
            if (ate != 0u && atst == 0u && afail == 3u)
            {
                m.colourMask = 7u;
                m.depthWrite = false;
            }
            else if (ate != 0u && atst != 1u && afail == 0u)
            {
                m.alphaTest = true;
                m.alphaFunc = static_cast<Material::AlphaFunc>(atst);
                m.alphaRef = static_cast<uint8_t>(aref);
            }
            if ((test >> 16) & 1u)
            {
                const uint32_t ztst = static_cast<uint32_t>((test >> 17) & 3u);
                m.depthTest = ztst >= 2u;
                m.depthGreater = ztst == 3u;
            }
        }
    }

    // TEST_2 as the game's builders leave it: those that change it put this back.
    constexpr uint64_t kTest2 = 0x5002Du;

    void toRenderer(GsMaterial &gs, const GsVertex *in, uint32_t count, Material &m, std::vector<Vertex> &out)
    {
        Mapping map;
        m.textured = gs.prim.tme && (gs.texture || gs.frameSource >= 0);
        m.blend = gs.prim.abe ? Material::Blend::Alpha : Material::Blend::Opaque;
        m.alphaBlend = gs.prim.abe;
        if (gs.prim.abe)
        {
            m.gsBlend = true;
            m.blendA = static_cast<uint8_t>(gs.alpha & 3u);
            m.blendB = static_cast<uint8_t>((gs.alpha >> 2) & 3u);
            m.blendC = static_cast<uint8_t>((gs.alpha >> 4) & 3u);
            m.blendD = static_cast<uint8_t>((gs.alpha >> 6) & 3u);
            m.blendFix = static_cast<uint8_t>(gs.alpha >> 32);
        }
        m.useQ = true;
        m.fog = gs.prim.fge;
        m.depthTest = false;
        m.depthWrite = false;
        if (!gs.testFromTarget)
            fromTest(gs.test, m);
        else if (gs.prim.ctxt)
            fromTest(kTest2, m);
        if (m.textured && !gs.texture)
        {
            m.textureFunction = static_cast<Material::TextureFunction>(gs.tex0.tfx);
            m.textureAlpha = gs.tex0.tcc != 0u && gs.tex0.psm != 1u;
            m.nearest = ((gs.tex1 >> 5) & 1u) == 0u;
            m.clampU = m.clampV = true;
            m.tex0 = 0u;
            if (gs.frameSource == 0)
            {
                m.sampleTarget = true;
                map.scaleU = static_cast<float>(1u << std::min(gs.tex0.tw, 10u));
                map.scaleV = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            }
            else
            {
                m.fromFrame = 1u;
                m.source = static_cast<uint8_t>(gs.frameSource);
                m.frameWidth = gs.sourceWidth;
                m.frameHeight = gs.sourceHeight;
                map.scaleU = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)) / static_cast<float>(gs.sourceWidth);
                map.scaleV = static_cast<float>(1u << std::min(gs.tex0.th, 10u)) / static_cast<float>(gs.sourceHeight);
            }
        }
        else if (m.textured)
        {
            const TexturePtr image = gs.texture;
            const uint32_t width = image->width, height = image->height;
            const uint64_t clamp = gs.clamp;
            const Window u = windowOf(static_cast<uint32_t>(clamp & 3u), static_cast<uint32_t>((clamp >> 4) & 0x3FFu), static_cast<uint32_t>((clamp >> 14) & 0x3FFu), width);
            const Window v = windowOf(static_cast<uint32_t>((clamp >> 2) & 3u), static_cast<uint32_t>((clamp >> 24) & 0x3FFu), static_cast<uint32_t>((clamp >> 34) & 0x3FFu), height);
            m.textureFunction = static_cast<Material::TextureFunction>(gs.tex0.tfx);
            m.textureAlpha = gs.tex0.tcc != 0u;
            if (u.size != width || v.size != height)
                gs.texture = windowImage(image, u, v, clamp);
            m.tex0 = gs.texture->key;
            if (width != 0u && height != 0u)
            {
                map.scaleU = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)) / static_cast<float>(u.size);
                map.scaleV = static_cast<float>(1u << std::min(gs.tex0.th, 10u)) / static_cast<float>(v.size);
                map.offsetU = static_cast<float>(u.first) / static_cast<float>(u.size);
                map.offsetV = static_cast<float>(v.first) / static_cast<float>(v.size);
            }
            m.nearest = ((gs.tex1 >> 5) & 1u) == 0u;
            if (options::mipmaps())
                m.mipmap = bozo::render::mipmapOf(gs.tex1);
            m.clampU = u.clamp;
            m.clampV = v.clamp;
        }
        out.clear();
        out.reserve(outputVertices(gs.prim.type, count));
        const bool shaded = gs.prim.iip;
        switch (gs.prim.type)
        {
        case GS_PRIM_SPRITE:
            sprites(in, count, map, out);
            break;
        case GS_PRIM_LINE:
            for (uint32_t i = 0; i + 1u < count; i += 2u)
                line(in[i], in[i + 1u], shaded, map, out);
            break;
        case GS_PRIM_LINESTRIP:
            for (uint32_t i = 0; i + 1u < count; ++i)
                line(in[i], in[i + 1u], shaded, map, out);
            break;
        case GS_PRIM_TRISTRIP:
            for (uint32_t i = 0; i + 2u < count; ++i)
                triangle(in[i], in[i + 1u], in[i + 2u], shaded, map, out);
            break;
        case GS_PRIM_TRIFAN:
            for (uint32_t i = 1; i + 1u < count; ++i)
                triangle(in[0], in[i], in[i + 1u], shaded, map, out);
            break;
        case GS_PRIM_POINT:
            break;
        default:
            for (uint32_t i = 0; i + 2u < count; i += 3u)
                triangle(in[i], in[i + 1u], in[i + 2u], shaded, map, out);
            break;
        }
        if (m.textured)
        {
            static const char *const hide = std::getenv("SC3_HIDE_TBP");
            if (hide)
                for (const char *p = hide; *p;)
                {
                    char *end = nullptr;
                    if (std::strtoul(p, &end, 16) == gs.tex0.tbp)
                        out.clear();
                    p = *end ? end + 1 : end;
                }
        }
        // Without a texture the GS's colour is the vertex's, 0xFF being 1.0; the Renderer's is 0x80.
        if (!m.textured)
            for (Vertex &v : out)
                v.rgba = (v.rgba & 0xFF000000u) | ((((v.rgba & 0xFFu) + 1u) >> 1) & 0xFFu) | ((((((v.rgba >> 8) & 0xFFu) + 1u) >> 1) & 0xFFu) << 8) |
                         ((((((v.rgba >> 16) & 0xFFu) + 1u) >> 1) & 0xFFu) << 16);
    }

    namespace
    {
        struct KeyedBatch
        {
            Material material;
            std::vector<Vertex> vertices;
            std::shared_ptr<const bozo::render::Texture> texture;
            bool secondDepth = false;
            bool late = false; // drawn after the whole frame (drawLate)
        };
        std::map<uint64_t, std::vector<KeyedBatch>> g_keyed;
        // The late batches of the frame being drawn, met in its ordering table (the gallery's help band, see drawKeyed).
        std::vector<KeyedBatch> g_late;
        bool g_secondDepthMasked = false;

        bool writesDepth(uint64_t test)
        {
            const uint32_t ate = static_cast<uint32_t>(test & 1u), atst = static_cast<uint32_t>((test >> 1) & 7u);
            const uint32_t afail = static_cast<uint32_t>((test >> 12) & 3u), ztst = static_cast<uint32_t>((test >> 17) & 3u);
            return ((test >> 16) & 1u) != 0u && ztst != 0u && !(ate != 0u && atst == 0u && (afail & 1u) != 0u);
        }
    }

    void setSecondDepthMasked(bool masked) { g_secondDepthMasked = masked; }

    void wideFrame();
    void noteWipe(uint32_t z);
    bool dumpKeyDown(); // sc3_dump_key.cpp

    void frameStart()
    {
        g_secondDepthMasked = false;
        wideFrame();
    }

    namespace
    {
        constexpr float kCentreX = 2048.0f, kCentreY = 2048.0f;
        // The weapon select's 2D in front of the weapon (its effect icons, the icon data window, its words and scroll bar).
        constexpr uint32_t kWeaponFrontFrom = 8900000u, kWeaponFrontTo = 9600000u;
        constexpr uint32_t kFight = 0x8u, kCharacterSelect = 0xBu, kModeMenu = 0x7u, kMissionSelect = 0x2Fu, kGallery = 0x1Fu;
        constexpr uint32_t kCreation = 0x27u; // the character creation (and the Chronicles' choice of sex)
        constexpr float kHelpSize = 0.8f; // the help line's words and buttons
    }

    namespace
    {
        // The fight's zoom, eased in over half a second once the bars are on and out when they go (the arena's opening
        // flight looks up at the sky, where the zoom opened vertical streaks): 0 none, 1 SC3_WIDE_ZOOM.
        float g_zoomIn = 0.0f;
    }

    float cameraZoom()
    {
        if (!twoD::screenWide() || twoD::scene() != kFight)
            return 1.0f;
        return 1.0f + (twoD::wideZoom() - 1.0f) * g_zoomIn;
    }

    namespace
    {
        constexpr float kLeft = kCentreX - 320.0f, kRight = kCentreX + 320.0f, kTop = kCentreY - 224.0f;
        uint64_t g_frames = 0, g_sceneSince = 0;
        uint32_t g_scene = ~0u;
        bool g_dumping = false;
        // After a relevé, two seconds of the buttons' places frame by frame (as the game put them, as drawn), and of the
        // help band's: what moves when they shake.
        uint64_t g_traceUntil = 0;
        // A fight's bars (their frame and the timer's, drawn at the 2D's greatest depth) seen in this frame / the last.
        bool g_barsNow = false, g_barsBefore = false;
        // The VS screen (a fight's scene before the bars, its full-screen picture behind the fighters) seen in this frame / the last.
        bool g_versusNow = false, g_versusBefore = false;
        constexpr uint32_t kBarsDepth = 16000000u, kBarsDepthEnd = 16100000u;
        // The help band's alpha where the gallery draws it opaque (0x80 = opaque): about three quarters, as the band elsewhere looks.
        constexpr uint32_t kBandAlpha = 0x40u; // drawn twice over: about three quarters in all
        // The game's own width correction in 16:9 (ScreenSpriteAspect's), applied to all of the gallery's 2D.
        constexpr float kGameNarrow = 0.8036f;
        // The mode menu's labels (Solo, Combat VS...: in front, 16.7 M); a screen drawn far behind its bands (below 5 M).
        constexpr uint32_t kLabelDepth = 16600000u, kLowDepth = 5000000u;
        bool g_lowNow = false, g_lowBefore = false;
        // The frame each of these was last seen in: a screen's first frames draw some of its parts before the ones that
        // tell what it is, held half a second they do not jump (help band, bars, an options page, the mode menu's bands).
        uint64_t g_lowLast = 0, g_barsLast = 0, g_bandsLastFrame = 0, g_listLast = 0;
        // A fight's move list (its backdrop, 16.15 M) seen in this frame.
        bool g_listNow = false;
        constexpr uint32_t kListDepth = 16150000u, kListDepthEnd = 16160000u, kPauseDepth = 16400000u, kPauseDepthEnd = 16500000u;
        constexpr uint64_t kHold = 30u;
        // The help band at a screen's foot, as the game placed it (its strips joined): this frame's and the last's.
        struct Help
        {
            float y0 = 1e9f, y1 = -1e9f;
            uint32_t z = ~0u; // the help band's depth (its nearest piece's back): its words and buttons are drawn at it or in front
        };
        Help g_helpNow, g_helpBefore;
        // The band's words and buttons, as the game placed them: this frame's and the last's (a button's side is the side
        // of the line it belongs to).
        struct HelpItem
        {
            float x0, x1, y0, y1;
            bool textured;
            size_t count;
        };
        std::vector<HelpItem> g_helpItemsNow, g_helpItemsBefore;
        // The character select's weapon row backdrop (against a side, above the wall), per side: this frame's, the last's.
        // Only with it are the row's words held at that side (the Random, memory card and bonus panels sit there too).
        bool g_rowNow[2] = {}, g_rowBefore[2] = {};
        // The last band seen, kept half a second: a screen's first frame draws its words before its band, they jumped.
        Help g_helpLast;
        // The gallery's menu: its selection's glow (flat pieces at one depth) and the menu's words (the gallery font's page),
        // this frame's and the last; the glow is centred on the words it lights.
        struct Box
        {
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            bool any() const { return x1 > x0; }
        };
        constexpr uint64_t kGalleryFont = 0x001340efc0000900ull, kGalleryBackdrop = 0x000114c2800c4780ull;
        constexpr uint32_t kGalleryGlowDepth = 9542800u;
        constexpr uint32_t kGalleryHelpDepth = 16154771u; // the help band's depth (its words and buttons at it and nearer)
        Box g_glowNow, g_glowBefore;
        std::vector<Box> g_galleryWordsNow, g_galleryWordsBefore;
        // The menus' font and its shadow page (drawn after the words, a few pixels lower).
        constexpr uint64_t kMenuFont = 0x001340efc0000900ull, kShadowFont = 0x001340eff0000900ull;
        // The words' shadows (as the game placed them, with their depth): this frame's and the last's.
        struct Shadow
        {
            float x0, x1, y0, y1;
            uint32_t z;
        };
        std::vector<Shadow> g_shadowsNow, g_shadowsBefore;
        constexpr uint32_t kLogos = 0x1Du, kTournament = 0x16u;
        // The tournament's brackets, and its frame's right side (this frame's, the last's).
        constexpr uint64_t kBrackets = 0x0000ebc2d0000ac0ull;
        float g_bracketsRightNow = 0.0f, g_bracketsRightBefore = 0.0f;
        // The character creation's preview (its arch's top piece seen, drawn): this frame's, the last's, and its middle.
        bool g_previewNow = false, g_previewBefore = false;
        float g_previewMid = 0.0f;
        constexpr uint32_t kColours = 0x28u;
        // A fight's won-rounds medal, the fight result's stats diamond, the fights' portrait page.
        constexpr uint64_t kMedal = 0x00001eb530001450ull, kDiamond = 0x00001faf60001300ull, kPortraits = 0x00001faf500012c0ull;
        // A QTE's bar seen (this frame, the last); the stats diamond.
        bool g_qteNow = false, g_qteBefore = false;
        Box g_diamondNow, g_diamondBefore;
        constexpr uint32_t kChronicleMap = 0x2Cu;
        // The Chronicles' panels (the dialogue's or the unit's box, its name plate, its portrait's round frame), laid out
        // by the game for 16:9.
        // The dialogue's box narrower at its left (its lines used little more than half of it), its name plate shorter.
        constexpr float kDialogueNarrower = 150.0f, kPlateShorter = 100.0f;
        // Its lines and name against its right side, this far from it (the portrait's frame overlaps the box's end).
        constexpr float kLineMargin = 40.0f, kPlateMargin = 36.0f;
        // The right ends of the dialogue's lines and of its name, this frame's and the last's (0: none).
        float g_lineEndsNow = 0.0f, g_lineEndsBefore = 0.0f, g_plateWordsNow = 0.0f, g_plateWordsBefore = 0.0f;
        constexpr uint64_t kPanelBox = 0x001315b8a0008990ull, kPanelPlate = 0x001315b390008950ull, kPanelFrame = 0x001315b200008910ull;
        // An episode's map frame: its top and foot (bars), its left and right sides.
        constexpr uint64_t kMapTop = 0x000242b280000780ull, kMapFoot = 0x000242b4040007c0ull, kMapLeft = 0x000242b608000800ull,
                           kMapRight = 0x000242b818000840ull;
        // An episode's map seen (this frame, the last).
        bool g_episodeNow = false, g_episodeBefore = false;
        Box g_miniNow, g_miniBefore, g_panelNow, g_panelBefore, g_plateNow, g_plateBefore, g_frameNow, g_frameBefore;
        // A small box under a story's text (Commencer combat, Suivant, Faites votre choix: its dark ground), with its depth.
        struct SmallBox
        {
            Box box;
            uint32_t z = 0;
        };
        SmallBox g_smallNow, g_smallBefore;
        uint64_t g_helpLastFrame = 0;
        // The menus' dark bands that run out of the screen at a side (the mode menu's, under Solo, Combat VS...): this
        // frame's and the last's, as the game placed them, with the side they are held against.
        struct Band
        {
            float x0, x1, y0, y1, side;
        };
        std::vector<Band> g_bandsNow, g_bandsBefore, g_bandsLast;
        // The depths of the flat frames touching a side: this frame's, the last's.
        std::vector<uint32_t> g_edgeNow, g_edgeBefore;
        // The mode menu's description box (its picture) and the lines of text in it, as the game placed them: this frame's
        // and the last's (the lines sit at the box's top whatever their count).
        Help g_descBoxNow, g_descBoxBefore, g_descTextNow, g_descTextBefore;
        // A screen wipe's depth (its lines'), this frame's and the last's (0: none).
        uint32_t g_wipeNow = 0, g_wipeBefore = 0;
        // The VS screen's picture last seen (its wipe and black bars follow it).
        uint64_t g_versusLast = 0;
        float g_descBoxX0 = 0.0f, g_descBoxX1 = 0.0f;
    }

    bool versusScreen() { return (g_versusNow || g_versusBefore) && !g_barsNow && !g_barsBefore && twoD::screenWide() && twoD::scene() == kFight; }

    namespace
    {
        void wideRules(GsVertex *vertices, size_t count, bool textured, uint64_t texture);
    }

    // The controller's buttons (their texture page: circle, cross, triangle, square, R1...), wherever drawn: after their
    // rule, made as high as wide on the screen (the PS2's pixels are taller than wide: they were ovals).
    constexpr uint64_t kButtonsPage = 0x001341d718000180ull;
    // A 4:3 pixel's height against its width, once brought in (across): 448 lines over 640 columns, on 16:9.
    constexpr float kSquare = 448.0f / 640.0f * 16.0f / 9.0f;
    // The bars' block drawn this much wider than its height says (its round won markers, drawn a little tall, round).
    constexpr float kHudRound = 1.13f;
    // And this much flatter, about the top of the timer's background (y 2, kept where it was): its won markers, round
    // in the texture pack, were 10 % taller than wide.
    constexpr float kHudFlatter = 0.911f, kHudTimerTop = 2.0f;

    void wide2d(GsVertex *vertices, size_t count, bool textured, uint64_t texture)
    {
        float r0 = count ? vertices[0].y : 0.0f, r1 = r0, rx = count ? vertices[0].x : 0.0f;
        for (size_t i = 1; i < count; ++i)
            r0 = std::min(r0, vertices[i].y), r1 = std::max(r1, vertices[i].y), rx = std::min(rx, vertices[i].x);
        wideRules(vertices, count, textured, texture);
        if (g_frames <= g_traceUntil && texture == kButtonsPage && count)
        {
            float f0 = vertices[0].y, f1 = f0;
            for (size_t i = 1; i < count; ++i)
                f0 = std::min(f0, vertices[i].y), f1 = std::max(f1, vertices[i].y);
            std::fprintf(stderr, "[sc3:trace]   button x %.1f y %.1f..%.1f -> %.1f..%.1f\n", rx - kLeft, r0 - kTop, r1 - kTop,
                         f0 - kTop, f1 - kTop);
        }
        if (texture != kButtonsPage || count == 0u || twoD::wide2d() <= 0.0f || !twoD::screenWide())
            return;
        float y0 = vertices[0].y, y1 = y0;
        for (size_t i = 1; i < count; ++i)
            y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
        float x0 = vertices[0].x, x1 = x0;
        for (size_t i = 1; i < count; ++i)
            x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x);
        // A tenth larger: the texture pack's buttons are drawn smaller in their cells (a margin round each, so that
        // none is cut nor shows its neighbour's edge).
        constexpr float kLarger = 1.1f;
        const float middle = (y0 + y1) * 0.5f, centre = (x0 + x1) * 0.5f, square = std::pow(0.75f, twoD::wide2d()) * kSquare;
        for (size_t i = 0; i < count; ++i)
        {
            vertices[i].x = centre + (vertices[i].x - centre) * kLarger;
            vertices[i].y = middle + (vertices[i].y - middle) * square * kLarger;
        }
    }

    namespace
    {
    void wideRules(GsVertex *vertices, size_t count, bool textured, uint64_t texture)
    {
        const float amount = twoD::wide2d();
        if (amount <= 0.0f || count == 0u || !twoD::screenWide())
            return;
        float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
        uint32_t zBack = vertices[0].z, zFront = vertices[0].z;
        for (size_t i = 1; i < count; ++i)
        {
            x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            zBack = std::min(zBack, vertices[i].z), zFront = std::max(zFront, vertices[i].z);
        }
        const uint32_t scene = twoD::scene();
        if (!textured && zFront != 0u && (zFront == g_wipeNow || zFront == g_wipeBefore))
            return;
        // The character select's fog a fighter comes out of (puffs of one texture, far back): the game places them by the
        // fighter as projected, which the 16:9 already narrows: as placed (brought in again, they stood off towards the
        // middle), moved out to the fighter's side with it.
        constexpr uint64_t kSelectFog = 0x000027ef800c9eb0ull;
        if (scene == kCharacterSelect && textured && texture == kSelectFog)
        {
            const float shift = meshes::selectShift((x0 + x1) * 0.5f, true);
            for (size_t i = 0; i < count; ++i)
                vertices[i].x += shift;
            return;
        }
        // The gallery's selection glow, centred across on the words it lights (the game put it a few pixels left of
        // them): by last frame's glow and words, the words being drawn after it.
        if (scene == kGallery)
        {
            // Its backdrop (the wall and its two pillars, a picture the game lays 798 pixels wide for 16:9, narrowed by
            // its factor): across the whole screen, its proportions kept (as on a square pixel screen: the PS2's pixels
            // are 14/15 as wide as tall), about the screen's middle, its top and foot cut by what it is taller.
            if (textured && texture == kGalleryBackdrop && x1 - x0 >= 400.0f && y1 - y0 >= 400.0f)
            {
                const float art = 640.0f * 1.24437f * (448.0f * 4.0f / 3.0f / 640.0f) / 448.0f; // its width over its height
                const float tall = 448.0f * (16.0f / 9.0f) / art;                               // its height, in lines
                const float midY = (y0 + y1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = kLeft + (vertices[i].x - x0) / (x1 - x0) * 640.0f;
                    vertices[i].y = kCentreY + (vertices[i].y - midY) / (y1 - y0) * tall;
                }
                return;
            }
            if (textured && texture == kGalleryFont)
                g_galleryWordsNow.push_back({x0, x1, y0, y1});
            else if (!textured && zBack == kGalleryGlowDepth && zFront == kGalleryGlowDepth)
            {
                g_glowNow.x0 = std::min(g_glowNow.x0, x0), g_glowNow.x1 = std::max(g_glowNow.x1, x1);
                g_glowNow.y0 = std::min(g_glowNow.y0, y0), g_glowNow.y1 = std::max(g_glowNow.y1, y1);
                const Box &glow = g_glowBefore.any() ? g_glowBefore : g_glowNow;
                float best = 0.0f, words0 = 0.0f, words1 = 0.0f;
                for (const Box &w : g_galleryWordsBefore)
                {
                    const float overlap = std::min(w.y1, glow.y1) - std::max(w.y0, glow.y0);
                    if (overlap > best + 0.5f)
                        best = overlap, words0 = w.x0, words1 = w.x1;
                    else if (overlap > best - 0.5f && overlap > 0.0f)
                        words0 = std::min(words0, w.x0), words1 = std::max(words1, w.x1); // the words and their shadow
                }
                if (best >= (glow.y1 - glow.y0) * 0.5f && glow.any())
                {
                    const float shift = (words0 + words1 - glow.x0 - glow.x1) * 0.5f;
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x += shift;
                    x0 += shift, x1 += shift;
                }
            }
        }
        // The VS screen's picture (the fight itself draws none): the screen's size, within it (the character viewer, the
        // fight's scene too, draws a larger backdrop that turns with the camera: not the VS screen).
        if (scene == kFight && textured && x1 - x0 >= 600.0f && y1 - y0 >= 400.0f && x0 >= kLeft - 8.0f && x1 <= kRight + 8.0f &&
            y0 >= kTop - 8.0f && y1 <= kTop + 456.0f)
            g_versusNow = true;
        // A flat frame touching a side of the 4:3 screen (or running out of it), by its depth: its pieces near that side
        // follow the side (below).
        if (!textured && (x0 <= kLeft + 1.0f || x1 >= kRight - 1.0f))
            g_edgeNow.push_back(zFront);
        // A screen drawn far behind the mode menu's bands (an options page, a mode's book): the bands' rule is off.
        if (zBack > 0u && zFront < kLowDepth)
            g_lowNow = true;
        // The stretch is 4/3 across: `amount` of it taken back across.
        // The gallery's 2D comes narrowed by the game's own 16:9 factor (0.8036, kGameNarrow): only the rest of the way taken.
        const float across = std::pow(0.75f, amount) / (scene == kGallery ? std::pow(kGameNarrow, amount) : 1.0f), square = across * kSquare;
        const auto aboutCentre = [&]() {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * across;
        };
        // The start-up logos' picture (Sofdec and ADX, scene 0x1D): brought in about the centre as the rest of the 2D, and
        // 2% more (so brought in, the ADX box came out 498 by 487 at 2560 by 1440: wider than tall).
        constexpr uint64_t kLogosPicture = 0x00002ec280000150ull;
        if (scene == 0x1Du && textured && texture == kLogosPicture)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * across * (487.0f / 498.0f);
            return;
        }
        // The character select's name plate (a weapon's or a fighter's name, its arrows: at 15.5 M, on the plate's line,
        // from the left): with the plate, held to the left (brought in about the centre, a long name, "Digamma Sword &
        // Nemea Shield", ran out of its plate to the right). Its line's letters run far below the screen unseen.
        // Only while the plate is drawn (at 7.4 M, from y 216; drawn after its words: the last frames'): the bonus
        // fighter's window has its last line there too, at that depth (taken for the name, it went off to the left).
        constexpr uint32_t kNameDepth = 15516832u, kNamePlateDepth = 7422148u;
        static uint64_t plateFrame = 0;
        if (scene == kCharacterSelect && textured && zBack == kNamePlateDepth && zFront == kNamePlateDepth && y0 - kTop >= 200.0f)
            plateFrame = g_frames;
        if (scene == kCharacterSelect && zBack == kNameDepth && zFront == kNameDepth && y0 - kTop >= 230.0f && y0 - kTop <= 275.0f &&
            x1 - kLeft <= 300.0f && plateFrame != 0 && g_frames <= plateFrame + 2u)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kLeft + (vertices[i].x - kLeft) * across;
            return;
        }
        // The weapon select's effect icons (64 by 64, at 8.9 M, in a row from x 32): square on the 16:9 screen. Its pixels
        // are taller than wide by 0.8036 (640 by 448 across 16:9): the row narrowed by that from its start, the start
        // brought in as the rest (narrowed by 0.75 as the rest, each was taller than wide; kept, wider).
        constexpr uint32_t kEffectIcons = 8906605u;
        // Only the row's (y 162: the icon data window's scroll bar, at that depth too, was taken for one and moved out).
        if (scene == kCharacterSelect && textured && zBack == kEffectIcons && zFront == kEffectIcons && y1 - y0 >= 48.0f &&
            y1 - y0 <= 80.0f && x1 - x0 <= 80.0f && y0 - kTop >= 150.0f && y0 - kTop <= 175.0f)
        {
            const float start = kLeft + 32.0f, startNow = kCentreX + (start - kCentreX) * across;
            const float squareUp = std::pow(kGameNarrow, amount);
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = startNow + (vertices[i].x - start) * squareUp;
            return;
        }
        // The gallery's picture (opened, at every zoom: larger than the screen when zoomed in), and its 2D besides the
        // backdrop and the help band: brought in about the centre alike, whatever its size (as it reached the screen's
        // sides, another rule took it and its shape jumped). Not the help band's lines of words (their unseen letters run
        // far below the screen: as large, they were moved off their buttons).
        if (scene == kGallery && textured && texture != kGalleryBackdrop && x1 - x0 >= 300.0f && y1 - y0 >= 300.0f && y0 - kTop < 360.0f)
        {
            aboutCentre();
            return;
        }
        const bool fullWidth = x0 <= kLeft + 2.0f && x1 >= kRight - 2.0f;

        // The help band at the foot of a screen (a flat band across the screen, near its bottom: its strips joined), and
        // everything on it (the description on one or two lines, the buttons, Confirmer, Retour): the band put on the
        // screen's bottom edge, its words and buttons a fifth smaller about the band's middle, each side held at its end
        // of the line (a line across the middle at the middle), then brought in like the rest of the 2D.
        const bool bandPiece = !textured && fullWidth && y0 - kTop >= 360.0f && y1 - kTop <= 448.5f && y1 - y0 <= 80.0f;
        if (bandPiece)
        {
            g_helpNow.y0 = std::min(g_helpNow.y0, y0);
            g_helpNow.y1 = std::max(g_helpNow.y1, y1);
            g_helpNow.z = std::min(g_helpNow.z, zBack);
        }
        const Help &help = g_helpBefore.y1 > g_helpBefore.y0 ? g_helpBefore
                           : g_helpNow.y1 > g_helpNow.y0 ? g_helpNow
                           : g_frames <= g_helpLastFrame + 30u ? g_helpLast : g_helpNow;
        if (help.y1 > help.y0)
        {
            const float down = kTop + 448.0f - help.y1;
            if (bandPiece)
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y += down;
                return;
            }
            // Not what passes behind the band (a fight's sparks and dust near the screen's foot, under the slow motion's
            // bars: taken for its words, they moved the line about).
            // Outside a fight, a word or button drawn behind its band is still the band's (the character creation draws its
            // band in front of them: left where they were, they sat high on it once it was put at the screen's foot).
            if (!fullWidth && y0 >= help.y0 - 6.0f && y0 <= help.y1 && x1 - x0 < 600.0f && (zBack >= help.z || (textured && scene != kFight && y1 - y0 <= 26.0f)))
            {
                const float middle = (help.y0 + help.y1) * 0.5f;
                g_helpItemsNow.push_back({x0, x1, y0, y1, textured, count});
                // Its side: the screen's side its line reaches (a word or button against it, or joined to one by others
                // at most 16 pixels apart on the same line: the X and O before Confirmer), else the middle.
                constexpr float kReach = 64.0f, kGap = 16.0f;
                // On its line: overlapping it by 6 pixels or more (a word's outline, a pixel or two off, touches the
                // line above: joined to it, the outline went to that line's side and its word to another).
                const auto sameLine = [&](const HelpItem &h) { return std::min(h.y1, y1) - std::max(h.y0, y0) >= 6.0f; };
                const auto reaches = [&](bool right) {
                    float edge = right ? x1 : x0;
                    for (int pass = 0; pass < 8; ++pass)
                    {
                        if (right ? edge >= kRight - kReach : edge <= kLeft + kReach)
                            return true;
                        bool grown = false;
                        for (const std::vector<HelpItem> *list : {&g_helpItemsBefore, &g_helpItemsNow})
                            for (const HelpItem &h : *list)
                                if (sameLine(h) &&
                                    (right ? h.x0 <= edge + kGap && h.x1 > edge : h.x1 >= edge - kGap && h.x0 < edge))
                                    edge = right ? h.x1 : h.x0, grown = true;
                        if (!grown)
                            return false;
                    }
                    return false;
                };
                // A line that reaches no side, its left end under (or over) one that reaches the right side: held there too
                // (Lancer match over Quitter, their buttons one above the other: the two lines stay one above the other).
                const auto underRight = [&]() {
                    float left = x0;
                    for (int pass = 0; pass < 8; ++pass)
                    {
                        bool grown = false;
                        for (const std::vector<HelpItem> *list : {&g_helpItemsBefore, &g_helpItemsNow})
                            for (const HelpItem &h : *list)
                                if (sameLine(h) && h.x1 >= left - kGap && h.x0 < left)
                                    left = h.x0, grown = true;
                        if (!grown)
                            break;
                    }
                    for (const std::vector<HelpItem> *list : {&g_helpItemsBefore, &g_helpItemsNow})
                        for (const HelpItem &h : *list)
                            if (!sameLine(h) && std::fabs(h.x0 - left) < 3.0f && std::fabs(h.y0 - y0) < 30.0f)
                            {
                                float edge = h.x1;
                                for (int pass = 0; pass < 8; ++pass)
                                {
                                    if (edge >= kRight - kReach)
                                        return true;
                                    bool grown = false;
                                    for (const std::vector<HelpItem> *other : {&g_helpItemsBefore, &g_helpItemsNow})
                                        for (const HelpItem &o : *other)
                                            if (std::min(o.y1, h.y1) - std::max(o.y0, h.y0) >= 6.0f && o.x0 <= edge + kGap && o.x1 > edge)
                                                edge = o.x1, grown = true;
                                    if (!grown)
                                        break;
                                }
                            }
                    return false;
                };
                const float end = x0 <= kLeft + kReach && x1 >= kRight - kReach ? kCentreX // a line across (Appuyez sur START)
                                  : x1 >= kRight - kReach ? kRight - 8.0f
                                  : x0 <= kLeft + kReach ? kLeft + 8.0f
                                  : reaches(true)        ? kRight - 8.0f
                                  : reaches(false)       ? kLeft + 8.0f
                                  : underRight()         ? kRight - 8.0f
                                                         : kCentreX;
                // Its lines (one or two) centred on the band as a block: the game put them a few pixels high on some
                // bands, centred on others. A button (22 high, its top on the line's) centred on its line's words (20).
                // By the lines' tops (a line of words carries unseen letters far below the screen: its foot says
                // nothing), a line 22 high.
                constexpr float kLine = 22.0f;
                float top = y0, last = y0;
                const std::vector<HelpItem> &items = g_helpItemsBefore.empty() ? g_helpItemsNow : g_helpItemsBefore;
                // Words and buttons only: a cell 18 to 26 high, or a line of letters (4 or more sprites: its unseen
                // letters run its foot anywhere below); not a spark or a flash (a quad, any size) when a fighter appears.
                for (const HelpItem &h : items)
                    if (h.textured && h.y1 - h.y0 >= 18.0f && (h.y1 - h.y0 <= 26.0f || h.count >= 8u))
                        top = std::min(top, h.y0), last = std::max(last, h.y0);
                const float foot = last + kLine;
                const float centring = middle - (top + foot) * 0.5f - (texture == kButtonsPage ? 1.0f : 0.0f);
                for (size_t i = 0; i < count; ++i)
                {
                    if (textured)
                    {
                        vertices[i].x = end + (vertices[i].x - end) * kHelpSize;
                        vertices[i].y = middle + (vertices[i].y + centring - middle) * kHelpSize;
                    }
                    vertices[i].y += down;
                }
                // The gallery's band: its words and buttons come from the game unnarrowed (its own 16:9 factor is on the
                // screen's other 2D only): brought in the whole way, as on every other screen (they were a third too wide).
                const float bandAcross = std::pow(0.75f, amount);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * (scene == kGallery ? bandAcross : across);
                return;
            }
        }
        // A picture across the whole screen (a background, a fade, a band) stays stretched: brought in, it would leave
        // bands at the sides.
        // The gallery's picture zoomed in past the screen's sides (its backdrop is placed above): narrowed as at every
        // other size (left stretched as a full-width picture, it jumped wider as it reached the sides).
        if (fullWidth && scene == kGallery && textured)
        {
            aboutCentre();
            return;
        }
        // The logos at start-up (one picture across the screen): brought in like the rest, as on a 4:3 screen (left
        // stretched, ADX's square came out wide).
        if (scene == kLogos && textured)
        {
            aboutCentre();
            return;
        }
        // A fight's won-rounds medal (by the bars, and on the result screen) and its count: the game narrows the medal for
        // 16:9 (26 wide where it is 32): its width back (its right side, by its count, kept), round on the screen like the
        // bars' markers; both then held at the screen's left side and 40 lines higher (Appuyez sur START ran over it, the
        // help band under the menu after a fight hid it).
        const bool medal = textured && texture == kMedal;
        const bool medalCount = scene == kFight && textured && (texture >> 32) == 0x001340efull && x0 - kLeft >= 50.0f &&
                                x0 - kLeft <= 70.0f && y0 - kTop >= 400.0f && y0 - kTop <= 415.0f && x1 - x0 <= 30.0f;
        if (medal || medalCount)
        {
            const float middle = (y0 + y1) * 0.5f;
            if (medal)
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = x1 + (vertices[i].x - x1) / kGameNarrow;
                    vertices[i].y = middle + (vertices[i].y - middle) * square;
                }
            aboutCentre();
            // The medal's left side (x 27 less its width back) at the screen's side, 8 pixels in.
            const float medalLeft = kCentreX + (kLeft + 53.0f - 26.0f / kGameNarrow - kCentreX) * across;
            const float shift = kLeft + 8.0f - medalLeft;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x += shift, vertices[i].y -= 40.0f;
            return;
        }
        // The Chronicles' panels (the dialogue's box, a unit's box, their name plate, the round frame and its portrait or
        // emblem), the game laying them out for 16:9: as it laid them, across the screen (brought in, the box left a wide
        // empty space at its left, the portrait an upright oval). Their lines of words in place, their letters brought in
        // (as the 2D's: the game does not narrow its letters) from the line's start, or its middle on the name plate.
        if (scene == kChronicleMap && textured && (texture == kPanelBox || texture == kPanelPlate || texture == kPanelFrame))
        {
            Box &box = texture == kPanelBox ? g_panelNow : texture == kPanelPlate ? g_plateNow : g_frameNow;
            box.x0 = std::min(box.x0, x0), box.x1 = std::max(box.x1, x1), box.y0 = std::min(box.y0, y0), box.y1 = std::max(box.y1, y1);
            // A box running out of the screen at a side: to that side; the dialogue's (out at the left) narrower there, its
            // name plate shorter at its left.
            const Box &panelBox = g_panelNow.any() ? g_panelNow : g_panelBefore;
            const bool dialogue = texture == kPanelBox && x0 < kLeft;
            const bool plateOfDialogue = texture == kPanelPlate && panelBox.any() && panelBox.x0 < kLeft;
            for (size_t i = 0; i < count; ++i)
            {
                const bool leftSide = vertices[i].x < (x0 + x1) * 0.5f;
                vertices[i].x = std::clamp(vertices[i].x, kLeft - 1.0f, kRight + 1.0f);
                if (dialogue && leftSide)
                    vertices[i].x = kLeft - 1.0f + kDialogueNarrower;
                if (plateOfDialogue && leftSide)
                    vertices[i].x += kPlateShorter;
            }
            return;
        }
        if (scene == kChronicleMap)
        {
            const auto within = [&](const Box &now, const Box &before, float margin) {
                const Box &b = now.any() ? now : before;
                return b.any() && x0 >= b.x0 - margin && x1 <= b.x1 + margin && y0 >= b.y0 - margin && y1 <= b.y1 + margin;
            };
            const bool words = textured && ((texture >> 32) == 0x001340efull || (texture >> 32) == 0x000020dfull);
            if (textured && !words && within(g_frameNow, g_frameBefore, 0.0f))
                return; // the portrait or the emblem in its round frame, as laid out
            const bool onPlate = within(g_plateNow, g_plateBefore, 2.0f), inBox = within(g_panelNow, g_panelBefore, 2.0f);
            // The dialogue's box (running out at the screen's left) 60 narrower at its left side (a wide empty space was
            // left of its lines): its lines with it.
            const Box &panel = g_panelNow.any() ? g_panelNow : g_panelBefore;
            const float narrower = inBox && panel.x0 < kLeft ? kDialogueNarrower : 0.0f;
            const Box &plate = g_plateNow.any() ? g_plateNow : g_plateBefore;
            if (words && (onPlate || inBox))
            {
                const float from = onPlate ? (x0 + x1) * 0.5f : x0;
                float shift = onPlate ? 0.0f : narrower;
                const float right = from + (x1 - from) * across + shift; // its right end, brought in
                // The dialogue's (its portrait at the right): its lines as a block and its name against the right side,
                // near the portrait (they sat at the left, a wide empty space at their right): by last frame's ends.
                if (panel.x0 < kLeft)
                {
                    if (onPlate)
                    {
                        g_plateWordsNow = std::max(g_plateWordsNow, right);
                        const float before = g_plateWordsBefore > 0.0f ? g_plateWordsBefore : right;
                        shift += std::max(0.0f, std::min(plate.x1, kRight) - kPlateMargin - before);
                    }
                    else
                    {
                        // Each letter by its own place, not by the line typed so far: the end of the widest line the game
                        // lays out (x 480) against the right side, the letters brought in from there (by the ends of the
                        // lines typed so far, the block slid left letter by letter as the message was written).
                        constexpr float kLinesEnd = 480.0f;
                        const float anchor = kLeft + kLinesEnd, to = std::min(panel.x1, kRight) - kLineMargin;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = to + (vertices[i].x - anchor) * across;
                        return;
                    }
                }
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = from + (vertices[i].x - from) * across + shift;
                return;
            }
            // Its buttons and arrows (L1, R1, the arrows at its ends): at their place, their size brought in.
            if (textured && inBox && x1 - x0 <= 40.0f && y1 - y0 <= 40.0f)
            {
                const float middle = (x0 + x1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * across + narrower;
                return;
            }
            // The selector on the map (its four corners): the game puts it narrowed towards the screen's middle for 16:9
            // (its units' labels it does not): each corner's place back, its size as it was (it sat off its fortress, by as
            // much as it was from the screen's middle).
            if (textured && ((texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d40ull || (texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d00ull) &&
                x1 - x0 <= 40.0f && y1 - y0 <= 40.0f)
            {
                const float middle = (x0 + x1) * 0.5f, dx = (middle - kCentreX) / kGameNarrow - (middle - kCentreX);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x += dx;
                aboutCentre();
                return;
            }
            // The map's mini-map (its picture, at the lower right) and its marks: the game narrows it for 16:9: its width
            // back about its middle.
            if (textured && (texture & 0xFFFFFFFFull) == 0x40000180ull && x1 - x0 >= 80.0f && x1 - x0 <= 200.0f &&
                y1 - y0 >= 80.0f && y1 - y0 <= 200.0f && x0 - kLeft >= 300.0f)
                g_miniNow = {x0, x1, y0, y1};
            if (within(g_miniNow, g_miniBefore, 4.0f) && (!textured || (texture & 0xFFFFFFFFull) == 0x40000180ull))
            {
                // Then against the screen's right side, as far from it as from the screen's foot (8 lines).
                const Box &m = g_miniNow.any() ? g_miniNow : g_miniBefore;
                const float middle = (m.x0 + m.x1) * 0.5f, right = middle + (m.x1 - middle) / kGameNarrow;
                const float edge = kRight - 8.0f * square;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = edge + (middle + (vertices[i].x - middle) / kGameNarrow - right) * across;
                return;
            }
            // The mini-maps' marks (squares and triangles, flat, small): the game narrows them for 16:9 (8 wide where 10
            // high): their width back about their own middle.
            if (!textured && x1 - x0 <= 20.0f && y1 - y0 <= 20.0f)
            {
                const float middle = (x0 + x1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) / kGameNarrow;
                aboutCentre();
                return;
            }
        }
        // An episode's screen (Chronicles): its map in its frame. The game draws a black ground the frame's size that
        // the 2D's rules do not reach (it stays as wide as the stretched screen): the frame left as wide (closed over
        // it), the map as wide too and made as much taller (its shape kept, the same part of it across), about the
        // frame's middle, cut at the frame's outer edge (its sides and bars are drawn over it); the marks on it (the
        // towns, the hero) moved with it, their shape kept, hidden off it. Its title and text where the game has them.
        constexpr float kFrameX0 = 128.0f, kFrameX1 = 512.0f, kFrameY0 = 36.0f, kFrameY1 = 236.0f;
        const float frameMiddle = kTop + (kFrameY0 + kFrameY1) * 0.5f;
        const bool episodeMap = scene == kFight && textured && (texture & 0xFFFF0000FFFFFFFFull) == 0x0002000000000180ull &&
                                zBack >= 3920000u && zFront <= 3940000u;
        if (scene == kFight && textured && (texture == kMapTop || texture == kMapFoot || texture == kMapLeft || texture == kMapRight))
            return;
        if (episodeMap && count >= 3u)
        {
            g_episodeNow = true;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y = frameMiddle + (vertices[i].y - frameMiddle) / across;
            // Its texture across and down as the quad maps it (a rectangle, its coordinates along x and y).
            size_t a = 0, b = 0, c = 0, d = 0;
            for (size_t i = 1; i < count; ++i)
            {
                if (vertices[i].x < vertices[a].x) a = i;
                if (vertices[i].x > vertices[b].x) b = i;
                if (vertices[i].y < vertices[c].y) c = i;
                if (vertices[i].y > vertices[d].y) d = i;
            }
            const float dsdx = vertices[b].x > vertices[a].x ? (vertices[b].s - vertices[a].s) / (vertices[b].x - vertices[a].x) : 0.0f;
            const float dtdy = vertices[d].y > vertices[c].y ? (vertices[d].t - vertices[c].t) / (vertices[d].y - vertices[c].y) : 0.0f;
            for (size_t i = 0; i < count; ++i)
            {
                const float nx = std::clamp(vertices[i].x, kLeft + kFrameX0, kLeft + kFrameX1);
                const float ny = std::clamp(vertices[i].y, kTop + kFrameY0, kTop + kFrameY1);
                vertices[i].s += (nx - vertices[i].x) * dsdx;
                vertices[i].t += (ny - vertices[i].y) * dtdy;
                vertices[i].x = nx, vertices[i].y = ny;
            }
            return;
        }
        if (scene == kFight && (g_episodeNow || g_episodeBefore) && textured && zBack >= 3900000u && zFront < 4600000u &&
            y0 >= kTop + kFrameY0 - 40.0f && y1 <= kTop + kFrameY1 + 40.0f)
        {
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, ny = frameMiddle + (cy - frameMiddle) / across;
            const bool off = cx < kLeft + kFrameX0 || cx > kLeft + kFrameX1 || ny < kTop + kFrameY0 || ny > kTop + kFrameY1;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = off ? cx : cx + (vertices[i].x - cx) * across;
                vertices[i].y = off ? ny : vertices[i].y + (ny - cy);
            }
            return;
        }
        // On an episode's screen (any episode: by its map), its text box (and the choices' box, its glow and words) near
        // the screen's foot, 20 lines above it: it ran over the map. Not its title.
        if (scene == kFight && (g_episodeNow || g_episodeBefore) && zBack >= 5800000u && zFront < 6200000u &&
            y0 - kTop >= 205.0f && y1 - kTop <= 410.0f && x0 - kLeft >= 80.0f && x1 - kLeft <= 560.0f)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += 26.0f;
            aboutCentre();
            return;
        }
        // The small box under a story's text (Commencer combat, Suivant, Faites votre choix): 8 lines lower, off the box
        // above it, its words and buttons 3 lower again, in its middle.
        if (scene == kFight && !textured && (vertices[0].rgba >> 24) == 0x56u && y0 - kTop >= 355.0f && y1 - y0 <= 60.0f && !fullWidth)
            g_smallNow = {{x0, x1, y0, y1}, zBack};
        {
            const SmallBox &small = g_smallNow.box.any() ? g_smallNow : g_smallBefore;
            if (scene == kFight && small.box.any() && zBack >= small.z && zFront <= small.z + 200000u && x0 >= small.box.x0 - 14.0f &&
                x1 <= small.box.x1 + 14.0f && y0 >= small.box.y0 - 8.0f && y1 <= small.box.y1 + 8.0f)
            {
                const bool inside = textured && y0 >= small.box.y0 + 4.0f && y1 <= small.box.y1 - 4.0f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y += inside ? 11.0f : 8.0f;
                aboutCentre();
                return;
            }
        }
        // The fight result's stats diamond (a square turned on its corner), its coloured inside and its four words: the
        // game narrows them for 16:9 (173 wide where 216 high): their width back about the diamond's middle, and the
        // diamond square on the screen.
        if (scene == kFight && textured && texture == kDiamond)
            g_diamondNow = {x0, x1, y0, y1};
        {
            const Box &d = g_diamondNow.any() ? g_diamondNow : g_diamondBefore;
            if (scene == kFight && d.any() && x0 >= d.x0 - 50.0f && x1 <= d.x1 + 50.0f && y0 >= d.y0 - 30.0f && y1 <= d.y1 + 30.0f &&
                (texture == kDiamond || (!textured && x1 - x0 < d.x1 - d.x0) || (textured && (texture >> 32) == 0x001340efull)))
            {
                const float cx = (d.x0 + d.x1) * 0.5f, cy = (d.y0 + d.y1) * 0.5f;
                if (textured && texture != kDiamond)
                {
                    // A word: moved with the diamond's corner it names, its letters as they were.
                    const float wx = (x0 + x1) * 0.5f, wy = (y0 + y1) * 0.5f;
                    const float dx = cx + (wx - cx) / kGameNarrow - wx, dy = cy + (wy - cy) * square - wy;
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x += dx, vertices[i].y += dy;
                }
                else
                    for (size_t i = 0; i < count; ++i)
                    {
                        vertices[i].x = cx + (vertices[i].x - cx) / kGameNarrow;
                        vertices[i].y = cy + (vertices[i].y - cy) * square;
                    }
                aboutCentre();
                return;
            }
        }
        // The tournament's brackets: the winner's line ran past the frame's right side (606, or 568 on a smaller group):
        // stopped at it. The frame's right side: its tall line, right of the middle.
        if (scene == kTournament && !textured && x1 - x0 <= 2.0f && y1 - y0 >= 250.0f && x0 - kLeft >= 400.0f)
            g_bracketsRightNow = x0;
        if (scene == kTournament && textured && texture == kBrackets)
        {
            const float right = g_bracketsRightNow > 0.0f ? g_bracketsRightNow : g_bracketsRightBefore > 0.0f ? g_bracketsRightBefore : kLeft + 606.0f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = std::min(vertices[i].x, right - 2.0f);
        }
        // The tournament's page arrows (left and right of the frame, the game draws them at different heights): both at
        // the frame's middle (y 213).
        if (scene == kTournament && textured && (texture >> 32) == 0x001340efull && x1 - x0 <= 26.0f && y1 - y0 <= 26.0f &&
            (x0 - kLeft <= 40.0f || x0 - kLeft >= 600.0f) && y0 - kTop >= 150.0f && y1 - kTop <= 240.0f)
        {
            const float dy = kTop + 213.0f - (y0 + y1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += dy;
        }
        // A book's title in a larger font (Création de personnages, 56 high where Solo's is 32): ran out of its band over
        // the ornament below. Made the size of the others, on the band's middle (y 40).
        if (scene == kModeMenu && textured && texture == kMenuFont && y0 - kTop < 30.0f && y1 - y0 >= 44.0f && y1 - y0 <= 70.0f)
        {
            const float scale = 32.0f / (y1 - y0), cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = cx + (vertices[i].x - cx) * scale;
                vertices[i].y = kTop + 40.0f + (vertices[i].y - cy) * scale;
            }
            aboutCentre();
            return;
        }
        // The character creation's preview (its arch, pillars, backdrop, gauge and name, left of the lists): the 3D
        // character in it is drawn where the stretched screen has it, a third further out than the 2D brought in: the
        // preview brought in about its own middle (x 134), there.
        // Only while the arch is drawn (a menu over the creation keeps it, unseen: its pieces were taken for the preview's),
        // and only what is drawn as far back as the preview (not a box over it: Terminer, Quitter, the memory card).
        // The colours' page (scene 0x28) has the same preview, its arch 10..266.
        constexpr uint32_t kPreviewDepth = 2850000u;
        if ((scene == kCreation || scene == kColours) && textured && (vertices[0].rgba >> 24) != 0u && x0 <= kLeft + 12.0f &&
            x1 >= kLeft + 255.0f && x1 <= kLeft + 268.0f && y0 - kTop <= 12.0f && y1 - y0 >= 100.0f)
            g_previewNow = true, g_previewMid = (x0 + x1) * 0.5f;
        if ((scene == kCreation || scene == kColours) && (g_previewNow || g_previewBefore) && zFront < kPreviewDepth &&
            x0 <= kLeft + 235.0f && x1 <= kLeft + 268.0f)
        {
            const float middle = g_previewMid;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = middle + (vertices[i].x - middle) * across;
            return;
        }
        // A QTE's bar (at the bars' depth, running out of the screen at the right) and its buttons: held against the
        // screen's right side, brought in from there (its part within the screen was brought in about the middle, its
        // part beyond left stretched: the bar came out twice; taken for the bars, its buttons were stretched).
        if (scene == kFight && zBack >= kBarsDepth && zFront < kBarsDepthEnd && y1 - kTop <= 90.0f && x1 > kRight + 1.0f && x0 - kLeft >= 300.0f)
            g_qteNow = true;
        if (scene == kFight && (g_qteNow || g_qteBefore) && x0 - kLeft >= 380.0f && y0 - kTop >= 30.0f && y1 - kTop <= 85.0f &&
            zFront < kBarsDepthEnd)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kRight + (vertices[i].x - kRight) * across;
            return;
        }
        if (fullWidth)
            return;
        {
            // A fight's bars and the timer (their frame and the timer's at the 2D's greatest depth, 16.09 M: the pause
            // menus and the move list drawn before them at 16.1 M and more are not), and the names, the timer's digits and
            // the bars' fill by their place, while the bars are on (the practice's info box is not moved).
            // Also the options' copy of them (the screen position and interface pages show the bars at the top). Their frame
            // by its depth, at the screen's top only (the copy's bottom bar has its icons at that depth).
            // Not a band running out of the screen at that depth (a QTE's bar, from the right side: taken for the bars, its
            // buttons were drawn as the bars' block, stretched).
            const bool frame = zBack >= kBarsDepth && zFront < kBarsDepthEnd && y1 - kTop <= 90.0f && x0 >= kLeft - 1.0f && x1 <= kRight + 1.0f;
            if (frame)
                g_barsNow = true;
            if (frame || ((g_barsNow || g_frames <= g_barsLast + kHold) && y1 - kTop <= 72.0f && zFront < kBarsDepthEnd))
            {
                // The whole bars' block made larger, its proportions kept: half way between its 4:3 size and the screen's
                // full width (7/8 of the stretch across, as much taller), about the screen's top; and 12 pixels higher, the
                // ornaments at the top of the timer's background cut by the screen's edge. Its height as on a square
                // pixel screen (round: the PS2's pixels are taller than wide, its round won markers were ovals).
                const float size = (1.0f + across) * 0.5f, taller = size / across * square;
                const float wider = std::min(1.0f, size * kHudRound);
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * wider;
                    vertices[i].y = kTop + (kHudTimerTop - 5.0f) * taller - 12.0f + (vertices[i].y - kTop - kHudTimerTop) * taller * kHudFlatter;
                }
                // The timer's digits (words, in front of the bars, within the timer's background): smaller about their
                // middle, they filled their ring and ran out of it at the top.
                if (textured && zFront < kBarsDepth && x0 >= kLeft + 280.0f && x1 <= kLeft + 360.0f && y0 >= kTop + 5.0f &&
                    y1 <= kTop + 55.0f)
                {
                    // And higher: half the gap above them (15 pixels of 1440) taken off, clear of the ring's inner horns.
                    constexpr float kTimerDigits = 0.65f, kTimerRaise = 3.1f;
                    float cx = 0.0f, cy = 0.0f;
                    for (size_t i = 0; i < count; ++i)
                        cx += vertices[i].x, cy += vertices[i].y;
                    cx /= static_cast<float>(count), cy /= static_cast<float>(count);
                    for (size_t i = 0; i < count; ++i)
                    {
                        vertices[i].x = cx + (vertices[i].x - cx) * kTimerDigits;
                        vertices[i].y = cy + (vertices[i].y - cy) * kTimerDigits - kTimerRaise;
                    }
                }
                return;
            }
            // Before the bars (the VS screen and its wipe to black, the arena's opening): flat colour stays stretched, the
            // wipe's black bars brought in left the screen half uncovered.
            if (scene == kFight && !textured && !g_barsBefore && !g_barsNow && (g_versusNow || g_frames <= g_versusLast + kHold) &&
                (x0 <= kLeft + 1.0f || x1 >= kRight - 1.0f))
                return;
            if (scene == kFight)
            {
                // The move list (a backdrop near the screen's height, 16.15 M, its frame and tabs in front of it up to
                // 16.5 M): brought in, then made smaller about its foot until its top (the tabs) clears the bars.
                // By its depth alone (its backdrop is not drawn every frame: going by it, the list jumped between its two
                // sizes). The pause menu's help band and words at 16.15 M are placed above, as every help band.
                // Pause J1 / J2's words are at 16.44 M; the list's top corners and ornament (16.41 M) are the list's.
                constexpr uint32_t kPauseWords = 16430000u;
                // Not on the Chronicles' fight result (its title's box and corners are drawn at these depths: taken for the
                // move list they were made smaller and lower, over the stats diamond, the corners for Pause J1's, apart).
                const bool result = g_diamondNow.any() || g_diamondBefore.any();
                // The list's backdrop (near the screen's height, at 16.15 M), seen in the last 2 s.
                if (zBack >= kListDepth && zFront < kListDepthEnd && x1 - x0 >= 300.0f && y1 - y0 >= 300.0f)
                    g_listNow = true;
                const bool listShown = g_listNow || (g_listLast != 0u && g_frames <= g_listLast + 120u);
                // Not the practice's attack info box (its frame, ground and words at 16.47 M, at the screen's top, with no
                // list shown): taken for the list it was made smaller and lower, its top edge (above 30, left out of the
                // list's rule) floating above it.
                constexpr uint32_t kPracticeBox = 16470748u;
                const bool practiceBox = !listShown && zBack == kPracticeBox && zFront == kPracticeBox && y1 - kTop <= 120.0f;
                if (!result && !practiceBox && zBack >= kListDepth + 1000u && zFront < kPauseDepthEnd && !(zBack >= kPauseWords && y1 - kTop <= 30.0f))
                {
                    // The black strip under the rows (a flat bar the list's width, 14 high: it hides what scrolls past
                    // the last row, on a backdrop that is not black): not drawn.
                    if (!textured && x1 - x0 >= 400.0f && y1 - y0 <= 16.0f && y0 - kTop >= 340.0f && y1 - kTop <= 400.0f)
                    {
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                        return;
                    }
                    constexpr float kFoot = 432.0f, kHead = 24.0f, kClear = 80.0f;
                    const float smaller = (kFoot - kClear) / (kFoot - kHead), foot = kTop + kFoot;
                    for (size_t i = 0; i < count; ++i)
                    {
                        const float x = kCentreX + (vertices[i].x - kCentreX) * across;
                        vertices[i].x = kCentreX + (x - kCentreX) * smaller;
                        vertices[i].y = foot + (vertices[i].y - foot) * smaller;
                    }
                    return;
                }
                // Pause J1 / J2 (at the screen's top, 16.4 M): it sat behind the bars, put under the fighter's name.
                if (!result && textured && zBack >= kPauseWords && zFront < kPauseDepthEnd && y1 - kTop <= 30.0f)
                {
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].y += 54.0f;
                    aboutCentre();
                    return;
                }
            }
        }
        // The mode menu's dark bands under Solo, Combat VS... (long, thin, drawn far behind the text): one running out at a
        // side held against that side (as much of it off the screen as the game had), the others about the centre; the
        // label on a band (in front of everything, 16.7 M) brought in with it, 30 % lower (its capitals stood out of the
        // band). A label lies within its band (2 pixels either way): a book's line over a band (VS CPU) is not one; an
        // options page's frames and lines, drawn at other depths, are neither bands nor labels.
        if (scene == kModeMenu)
        {
            // The description box under the books (a picture 480 x 98 behind everything, 5.1 M) and its lines: the lines
            // centred in it as a block, one, two or three of them alike.
            if (textured && zBack < kLowDepth + 200000u && zBack > kLowDepth && x1 - x0 >= 400.0f && y1 - y0 >= 80.0f && y1 - y0 <= 120.0f)
            {
                g_descBoxNow = {y0, y1};
                g_descBoxX0 = x0, g_descBoxX1 = x1;
            }
            const Help &box = g_descBoxBefore.y1 > g_descBoxBefore.y0 ? g_descBoxBefore : g_descBoxNow;
            if (textured && box.y1 > box.y0 && x0 >= g_descBoxX0 && x1 <= g_descBoxX1 && y0 >= box.y0 + 10.0f && y1 <= box.y1 - 2.0f)
            {
                g_descTextNow.y0 = std::min(g_descTextNow.y0, y0);
                g_descTextNow.y1 = std::max(g_descTextNow.y1, y1);
                const Help &text = g_descTextBefore.y1 > g_descTextBefore.y0 ? g_descTextBefore : g_descTextNow;
                // The box's inside sits a little below its picture's middle (its crystal top is thicker), the letters' ink
                // a little above their cells' middle.
                const float down = (box.y0 + box.y1) * 0.5f + 3.0f - (text.y0 + text.y1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y += down;
                aboutCentre();
                return;
            }
            constexpr float kOut = 1.0f;
            // The bands one under the other (30 or 31 apart): Solo's 0, Combat VS's 1, Magasin's 2, Options' 3. Each
            // band's highlight (the chosen mode's, a band drawn 3 lower) and its label a little higher, as measured
            // against the band (16:9, 1440 lines: the highlight sat 1, 1.5, 0.5 and 2 pixels low; the label centred on it).
            constexpr float kRaise[4] = {0.3f, 0.47f, 0.16f, 0.62f};
            const auto bandRow = [&](float top) {
                float first = top;
                for (const std::vector<Band> *all : {&g_bandsNow, &g_bandsBefore, &g_bandsLast})
                    for (const Band &o : *all)
                        first = std::min(first, o.y0);
                return std::clamp(static_cast<int>((top - first) / 30.67f + 0.5f), 0, 3);
            };
            if (textured && y1 - y0 <= 40.0f && x1 - x0 >= 240.0f && zFront < 10000000u)
            {
                const float side = x0 < kLeft - kOut ? kLeft : x1 > kRight + kOut ? kRight : kCentreX;
                float raise = 0.0f;
                for (const Band &o : g_bandsNow)
                    if (std::fabs(o.x0 - x0) < 1.0f && y0 - o.y0 >= 2.0f && y0 - o.y0 <= 4.0f)
                        raise = kRaise[bandRow(o.y0)];
                g_bandsNow.push_back({x0, x1, y0, y1, side});
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = side + (vertices[i].x - side) * across;
                    vertices[i].y -= raise;
                }
                return;
            }
            if (textured && zBack >= kLabelDepth)
                for (const std::vector<Band> *list : {&g_bandsNow, g_frames <= g_bandsLastFrame + kHold ? &g_bandsLast : &g_bandsBefore})
                    for (const Band &b : *list)
                        if (y0 >= b.y0 - 2.0f && y1 <= b.y1 + 2.0f && x0 >= b.x0 && x1 <= b.x1)
                        {
                            // Its middle on the band's visible part (its picture's upper two thirds; the labels sat at their
                            // bands' tops, each a little apart).
                            // Raised with its band's highlight (above).
                            const float centre = b.y0 + (b.y1 - b.y0) * 0.41f + 0.5f - kRaise[bandRow(b.y0)], own = (y0 + y1) * 0.5f;
                            for (size_t i = 0; i < count; ++i)
                            {
                                vertices[i].x = b.side + (vertices[i].x - b.side) * across;
                                vertices[i].y = centre + (vertices[i].y - own) * 0.7f;
                            }
                            return;
                        }
        }
        if (textured && zBack >= 16110000u && zFront < kListDepth && x0 >= kLeft + 176.0f && x0 <= kLeft + 190.0f &&
            x1 - x0 >= 18.0f && x1 - x0 <= 24.0f && y1 - y0 >= 18.0f && y1 - y0 <= 24.0f)
        {
            // The controller page's button column (O, X, triangle, square, R1...: 22 high, 19 apart, they overlapped):
            // each a little smaller about its own middle.
            constexpr float kButton = 0.85f;
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = cx + (vertices[i].x - cx) * kButton;
                vertices[i].y = cy + (vertices[i].y - cy) * kButton;
            }
            aboutCentre();
            return;
        }
        if (scene == kCharacterSelect && y1 - kTop >= 270.0f && y0 - kTop < 420.0f && y1 - y0 <= 200.0f &&
            x1 - x0 >= 300.0f && (x0 <= kLeft + 4.0f || x1 >= kRight - 4.0f))
        {
            // The character (and arena) select's wall (two halves, each against a side): kept across the whole width and
            // made as much taller, its top where the game had it (y 274), its foot below the screen; the portraits, the
            // cursor and the names on it take the 2D's rule below (their shape back, smaller), the panels above it show.
            constexpr float kWallTop = kTop + 274.0f;
            const float taller = 1.0f / across;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y = kWallTop + (vertices[i].y - kWallTop) * taller;
            return;
        }
        if (scene == kMissionSelect && y0 - kTop >= 200.0f && x1 - x0 >= 300.0f && (x0 <= kLeft + 4.0f || x1 >= kRight - 4.0f))
        {
            // The mission select's wall (two halves, each against a side), as the character select's: across the whole
            // width, as much taller, its top where the game had it, its foot below the screen.
            const float taller = 1.0f / across;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y = y0 + (vertices[i].y - y0) * taller;
            return;
        }
        if (scene == kCharacterSelect && textured && y0 - kTop >= 210.0f && y1 - kTop <= 285.0f && x1 - x0 >= 250.0f &&
            x1 - x0 < 300.0f && y1 - y0 >= 50.0f && (x0 <= kLeft + 1.0f || x1 >= kRight - 1.0f))
            g_rowNow[x0 <= kLeft + 1.0f ? 0 : 1] = true;
        const bool rowSide[2] = {g_rowNow[0] || g_rowBefore[0], g_rowNow[1] || g_rowBefore[1]};
        if (scene == kCharacterSelect && y0 - kTop >= 210.0f && y1 - kTop <= 285.0f && x1 - x0 < 300.0f &&
            ((x1 <= kCentreX - 20.0f && rowSide[0]) || (x0 >= kCentreX + 20.0f && rowSide[1])))
        {
            // A player's row above the wall (the weapon's name panel, its dots and arrows, the fighter's name): held against
            // that player's side of the screen, the left one's at the left edge, the right one's at the right.
            const float side = x1 <= kCentreX ? kLeft : kRight;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = side + (vertices[i].x - side) * across;
            // Its dots (one per weapon, square sprites 16 or 24 wide): as high as wide on the screen (the PS2's pixels are
            // taller than wide: they were ovals).
            if (textured && std::fabs((x1 - x0) - (y1 - y0)) < 1.0f && x1 - x0 <= 26.0f)
            {
                const float middle = (y0 + y1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y = middle + (vertices[i].y - middle) * square;
            }
            return;
        }
        // A flat draw at a side of the 4:3 screen (within 8 pixels of it, part of a frame that touches or runs out of it: a title bar and its ends,
        // the masks either side of a frame that hide what scrolls under its edges, the screen position page's bars): its
        // corners at the screen's sides kept there, the others brought in like the rest; what the game put off the screen
        // stays off it, a mask still reaches the frame it borders. A picture running out of the screen (a page's
        // background) left stretched.
        const auto atSide = [&](uint32_t z) {
            return std::find(g_edgeNow.begin(), g_edgeNow.end(), z) != g_edgeNow.end() ||
                   std::find(g_edgeBefore.begin(), g_edgeBefore.end(), z) != g_edgeBefore.end();
        };
        if (!textured && y1 - y0 < 200.0f && (x0 <= kLeft + 8.0f || x1 >= kRight - 8.0f) && atSide(zFront))
        {
            for (size_t i = 0; i < count; ++i)
                if (vertices[i].x > kLeft + 8.0f && vertices[i].x < kRight - 8.0f)
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * across;
            return;
        }
        if (x0 < kLeft - 1.0f || x1 > kRight + 1.0f)
            return;
        // About the screen's centre, so that a frame and its corners, a box and its text stay together (menus, a fight's
        // bars, its pause menus); a tall draw against a side (within 8 pixels: the pillars) held against it.
        constexpr float kSide = 8.0f, kTall = 200.0f;
        const bool tall = y1 - y0 >= kTall;
        // Not the character creation's: its lists' parchment (against the right side) and its preview's pillar (the left)
        // belong with what is on them.
        const bool held = tall && scene != kCreation && scene != kColours;
        const float about = held && x0 <= kLeft + kSide ? kLeft : held && x1 >= kRight - kSide ? kRight : kCentreX;
        for (size_t i = 0; i < count; ++i)
            vertices[i].x = about + (vertices[i].x - about) * across;
    }

    } // namespace

    bool dumping2d() { return g_dumping; }

    void noteWipe(uint32_t z) { g_wipeNow = z; }

    void wideFrame()
    {
        ++g_frames;
        g_barsBefore = g_barsNow;
        g_barsNow = false;
        if (g_versusNow)
            g_versusLast = g_frames;
        g_versusBefore = g_versusNow;
        g_versusNow = false;
        g_wipeBefore = g_wipeNow;
        g_wipeNow = 0;
        g_zoomIn = g_barsBefore && twoD::scene() == kFight ? std::min(1.0f, g_zoomIn + 1.0f / 30.0f) : std::max(0.0f, g_zoomIn - 1.0f / 30.0f);
        if (g_barsBefore)
            g_barsLast = g_frames;
        if (g_lowNow)
            g_lowLast = g_frames;
        if (g_listNow)
            g_listLast = g_frames;
        g_listNow = false;
        if (!g_bandsNow.empty())
            g_bandsLast = g_bandsNow, g_bandsLastFrame = g_frames;
        g_descBoxBefore = g_descBoxNow, g_descBoxNow = Help{};
        g_descTextBefore = g_descTextNow, g_descTextNow = Help{};
        g_edgeBefore.swap(g_edgeNow);
        g_edgeNow.clear();
        g_bandsBefore.swap(g_bandsNow);
        g_bandsNow.clear();
        g_lowBefore = g_lowNow;
        g_lowNow = false;
        g_rowBefore[0] = g_rowNow[0], g_rowBefore[1] = g_rowNow[1];
        g_rowNow[0] = g_rowNow[1] = false;
        g_helpBefore = g_helpNow;
        g_glowBefore = g_glowNow, g_glowNow = Box{};
        g_galleryWordsBefore.swap(g_galleryWordsNow);
        g_galleryWordsNow.clear();
        g_shadowsBefore.swap(g_shadowsNow);
        g_shadowsNow.clear();
        g_previewBefore = g_previewNow, g_previewNow = false;
        g_panelBefore = g_panelNow, g_panelNow = Box{};
        g_miniBefore = g_miniNow, g_miniNow = Box{};
        g_lineEndsBefore = g_lineEndsNow, g_lineEndsNow = 0.0f;
        g_plateWordsBefore = g_plateWordsNow, g_plateWordsNow = 0.0f;
        g_episodeBefore = g_episodeNow, g_episodeNow = false;
        g_qteBefore = g_qteNow, g_qteNow = false;
        g_bracketsRightBefore = g_bracketsRightNow, g_bracketsRightNow = 0.0f;
        g_plateBefore = g_plateNow, g_plateNow = Box{};
        g_frameBefore = g_frameNow, g_frameNow = Box{};
        g_diamondBefore = g_diamondNow, g_diamondNow = Box{};
        g_smallBefore = g_smallNow, g_smallNow = SmallBox{};
        g_helpItemsBefore.swap(g_helpItemsNow);
        g_helpItemsNow.clear();
        if (g_helpNow.y1 > g_helpNow.y0)
            g_helpLast = g_helpNow, g_helpLastFrame = g_frames;
        g_helpNow = Help{};
        const uint32_t scene = twoD::scene();
        if (scene != g_scene)
        {
            g_scene = scene;
            g_sceneSince = g_frames;
        }
        // SC3_2D_DUMP: one frame's 2D (and meshes) on demand, when a file named releve.txt appears in the current folder
        // (looked for every 15 frames; its first line names the dump, the file is removed) or when F10 is pressed. No
        // dump otherwise.
        g_dumping = false;
        std::string tag;
        static bool keyBefore = false;
        const bool key = twoD::dump2d() && dumpKeyDown();
        if (key && !keyBefore)
        {
            tag = "F10";
            g_dumping = true;
            g_traceUntil = g_frames + 120u;
        }
        if (g_frames <= g_traceUntil)
            std::fprintf(stderr, "[sc3:trace] frame %llu help %.1f..%.1f before %.1f..%.1f items %zu\n",
                         static_cast<unsigned long long>(g_frames), g_helpBefore.y0 - kTop, g_helpBefore.y1 - kTop,
                         g_helpLast.y0 - kTop, g_helpLast.y1 - kTop, g_helpItemsBefore.size());
        keyBefore = key;
        if (!g_dumping && twoD::dump2d() && g_frames % 15u == 0u)
        {
            std::error_code error;
            const std::filesystem::path request("releve.txt");
            if (std::filesystem::exists(request, error))
            {
                std::ifstream(request) >> tag;
                std::filesystem::remove(request, error);
                g_dumping = true;
            }
        }
        if (g_dumping)
            std::fprintf(stderr, "[sc3:2ddump] %s scene 0x%x, frame %llu (16:9 %d)\n", tag.c_str(), scene,
                         static_cast<unsigned long long>(g_frames), twoD::screenWide() ? 1 : 0);
    }

    namespace
    {
        // SC3_2D_DUMP: one 2D draw as the game placed it (screen pixels, 0..640 x 0..448), before any 16:9 rule.
        void dumpDraw(const GsMaterial &material, const GsVertex *vertices, uint32_t count)
        {
            if (!g_dumping || count == 0u)
                return;
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0, q0 = vertices[0].q, q1 = q0;
            uint32_t z0 = vertices[0].z, z1 = z0;
            for (uint32_t i = 1; i < count; ++i)
            {
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
                q0 = std::min(q0, vertices[i].q), q1 = std::max(q1, vertices[i].q), z0 = std::min(z0, vertices[i].z), z1 = std::max(z1, vertices[i].z);
            }
            // id: the texture's identity, its file's name in the texture pack and the dump folder.
            std::fprintf(stderr, "[sc3:2ddump] x %.0f..%.0f y %.0f..%.0f z %u..%u q %.4f..%.4f prim %u n %u tex %016llx id %016llx%s%s\n", x0 - kLeft, x1 - kLeft,
                         y0 - kTop, y1 - kTop, z0, z1, q0, q1, static_cast<unsigned>(material.prim.type), count,
                         static_cast<unsigned long long>(material.texture ? material.texture->key : 0u),
                         static_cast<unsigned long long>(material.texture ? bozo::render::textureIdentity(*material.texture) : 0u),
                         material.sceneSpace ? " scene" : "", material.frameSource >= 0 ? " frame" : "");
        }
    }

    void drawKeyed(uint64_t key, const GsMaterial &material, const GsVertex *vertices, uint32_t count)
    {
        if (material.dropped)
        {
            g_keyed[key];
            return;
        }
        KeyedBatch batch;
        GsMaterial gs = material;
        // The character select's 2D in context 1 where the game moved the origin (ScreenOffset with 0x4000: the weapon
        // select, its weapon moved left): moved with it, as the GS would (a weapon's effects, its feathers, sparks and
        // trails, stayed in the middle, away from their weapon).
        if (!material.prim.ctxt && !material.sceneSpace && material.frameSource < 0 && twoD::scene() == 0xBu)
        {
            float ox = 0.0f, oy = 0.0f;
            meshes::gifOffset(ox, oy);
            static std::vector<GsVertex> moved;
            if (ox != 0.0f || oy != 0.0f)
            {
                moved.assign(vertices, vertices + count);
                for (GsVertex &v : moved)
                    v.x += ox, v.y += oy;
                vertices = moved.data();
            }
        }
        dumpDraw(material, vertices, count);
        // The gallery's help band: drawn opaque there, see-through on every other screen (the screen under it shows dimmed).
        static std::vector<GsVertex> seeThrough;
        bool late = false;
        if (twoD::scene() == kGallery && !material.texture && material.frameSource < 0 && count > 0u)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (x0 <= kLeft + 2.0f && x1 >= kRight - 2.0f && y0 - kTop >= 360.0f && y1 - kTop <= 448.5f && y1 - y0 <= 80.0f)
            {
                gs.prim.abe = true;
                gs.alpha = 0x44u; // (source - frame) x source alpha + frame
                // The band is drawn before the wall and the picture, its depth written: they fail the depth test under it
                // (the band came out black at any alpha). Drawn last instead (drawLate), its depth not written, a step
                // behind its buttons and words: it dims the wall and the picture, not them.
                seeThrough.assign(vertices, vertices + count);
                for (GsVertex &v : seeThrough)
                {
                    v.rgba = (v.rgba & 0x00FFFFFFu) | (kBandAlpha << 24);
                    v.z = v.z > 2u ? v.z - 2u : 0u;
                }
                vertices = seeThrough.data();
                late = true;
            }
        }
        // A menu's underline and its shadow (flat, two pixels high): drawn after the words' shadows (drawLate). The words'
        // shadows are drawn after it at its depth, a few pixels below the words: over the line (the texture pack's shadows
        // reach further down than the PS2's).
        if (material.frameSource < 0 && count > 0u)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (material.texture && material.texture->key == kShadowFont)
                g_shadowsNow.push_back({x0, x1, y0, y1, vertices[0].z});
            else if (!material.texture && y1 - y0 <= 3.0f && x1 - x0 >= 60.0f && x1 - x0 <= 500.0f)
                for (const Shadow &o : g_shadowsBefore)
                    if (o.z == vertices[0].z && o.x0 < x1 && o.x1 > x0 && o.y0 < y1 && o.y1 > y0)
                    {
                        late = true;
                        break;
                    }
        }
        // The band's words and buttons (the gallery's 2D at the band's depth and nearer): drawn after it (drawLate), as
        // its depth did not keep them in front (they came out dimmed under it).
        if (twoD::scene() == kGallery && material.texture && material.frameSource < 0 && count > 0u && vertices[0].z >= kGalleryHelpDepth)
            late = true;
        static std::vector<GsVertex> wide;
        if (twoD::screenWide() && material.frameSource < 0)
        {
            wide.assign(vertices, vertices + count);
            // Placed in the 3D scene (an effect, or a draw the projection left a depth on: the water's reflections, the
            // streaks near the horizon): left as the game projected it; else the 2D's rules.
            bool depth = material.sceneSpace;
            for (uint32_t i = 0; i < count && !depth; ++i)
                depth = wide[i].q < 0.999f || wide[i].q > 1.001f;
            if (depth)
            {
                // The game's camera zooms them (cameraZoom): as projected. On the character select, moved out with the
                // fighter they belong to (the fog a fighter comes out of).
                float x0 = wide[0].x, x1 = x0;
                for (const GsVertex &v : wide)
                    x0 = std::min(x0, v.x), x1 = std::max(x1, v.x);
                if (const float shift = meshes::selectShift((x0 + x1) * 0.5f); shift != 0.0f)
                    for (GsVertex &v : wide)
                        v.x += shift;
            }
            else
            {
                // A screen wipe (black bands whose ragged edge is drawn as lines): all of it left stretched, as a full
                // screen picture; its lines say which depth it is drawn at. Black lines only: a frame or a table drawn
                // in coloured lines (the tournament's brackets, the league's table) is 2D like its words (taken for a
                // wipe, it stayed stretched, its boxes wider than their names).
                bool black = true;
                for (uint32_t i = 0; i < count && black; ++i)
                    black = (wide[i].rgba & 0x00FFFFFFu) == 0u;
                if (!material.texture && (material.prim.type == GS_PRIM_LINE || material.prim.type == GS_PRIM_LINESTRIP) && black)
                    noteWipe(wide[0].z);
                else
                    wide2d(wide.data(), wide.size(), material.texture != nullptr, material.texture ? material.texture->key : 0u);
                // The timer's background, two sprites meeting at the screen's centre: the edge each has there put exactly on
                // it and sampled a texel and a half inside (the HD art's lighter edge columns: a seam, even in 4:3).
                // The mode menu's bands (Combat VS, Options): their top row sampled a texel and a half inside, its light
                // edge showed as a thin line along the band's top.
                if (count == 2u && material.texture && material.prim.type == GS_PRIM_SPRITE && twoD::scene() == kModeMenu &&
                    wide[0].z < 10000000u && std::fabs(wide[1].y - wide[0].y) <= 40.0f && std::fabs(wide[1].x - wide[0].x) >= 180.0f)
                {
                    const int top = wide[0].y < wide[1].y ? 0 : 1;
                    const float texel = 1.5f / static_cast<float>(1u << std::min(material.tex0.th, 10u));
                    wide[top].t += wide[top].t > wide[1 - top].t ? -texel : texel;
                }
                // A controller button (its page holds them side by side and in rows): sampled half a texel inside its
                // cell at its sides and foot, the HD art's neighbours bled in (a line under the triangle, a ring's edge
                // doubled); its top as it is.
                if (count == 2u && material.texture && material.texture->key == kButtonsPage && material.prim.type == GS_PRIM_SPRITE)
                {
                    const float ds = 0.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                    const float dt = 0.5f / static_cast<float>(1u << std::min(material.tex0.th, 10u));
                    const int left = wide[0].s < wide[1].s ? 0 : 1, high = wide[0].t < wide[1].t ? 0 : 1;
                    wide[left].s += ds, wide[1 - left].s -= ds;
                    wide[1 - high].t -= dt; // not at its top: its ring reaches it, it was cut flat
                }
                // A fight's portraits by the bars (their page holds them side by side): sampled a texel and a half inside
                // their cell on every side (the HD art's neighbours bled in, a thin line either side of each), and 4 lines
                // lower (they ran over the life bars).
                if (count == 2u && material.texture && material.texture->key == kPortraits && material.prim.type == GS_PRIM_SPRITE &&
                    twoD::scene() == kFight)
                {
                    const float ds = 1.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                    const float dt = 1.5f / static_cast<float>(1u << std::min(material.tex0.th, 10u));
                    const int left = wide[0].s < wide[1].s ? 0 : 1, high = wide[0].t < wide[1].t ? 0 : 1;
                    wide[left].s += ds, wide[1 - left].s -= ds;
                    wide[high].t += dt, wide[1 - high].t -= dt;
                    wide[0].y += 4.0f, wide[1].y += 4.0f;
                }
                if (count == 2u && material.texture && material.prim.type == GS_PRIM_SPRITE && wide[0].z >= kBarsDepth && wide[0].z < kBarsDepthEnd &&
                    twoD::scene() == kFight)
                    for (int i = 0; i < 2; ++i)
                        if (std::fabs(wide[i].x - kCentreX) < 1.5f && std::fabs(wide[1 - i].x - kCentreX) > 4.0f)
                        {
                            wide[i].x = kCentreX; // within a pixel of the centre: on it (no gap between the halves)
                            const float texel = 1.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                            wide[i].s += wide[i].s > wide[1 - i].s ? -texel : texel;
                        }
            }
            vertices = wide.data();
        }
        toRenderer(gs, vertices, count, batch.material, batch.vertices);
        batch.texture = gs.texture;
        batch.secondDepth = gs.prim.ctxt && writesDepth(gs.testFromTarget ? kTest2 : gs.test);
        // The weapon select's 2D in front of the weapon (its effect icons, the icon data window, its words and scroll bar):
        // drawn after the frame (drawLate), over the weapon, as on the PS2. Made before the weapon and played before it,
        // the weapon's nearer pieces (Yoshimitsu's banners, Cheng Ying's blade) covered them, their depth written or not.
        // Only with the weapon shown (the bonus fighters' list, at those depths too, came over its portraits).
        if (twoD::scene() == kCharacterSelect && material.frameSource < 0 && count > 0u && vertices[0].z >= kWeaponFrontFrom &&
            vertices[0].z < kWeaponFrontTo && meshes::weaponShown())
            late = true;
        if (late)
            batch.secondDepth = false, batch.late = true;
        g_keyed[key].push_back(std::move(batch));
    }

    void drawLate(bozo::render::Renderer &renderer)
    {
        // The band first, then its words and buttons over it; with no depth test.
        for (const bool textured : {false, true})
            for (KeyedBatch &b : g_late)
                if (!b.vertices.empty() && (b.texture != nullptr) == textured)
                {
                    b.material.depthTest = false;
                    b.material.depthWrite = false;
                    if (b.texture)
                        renderer.draw(b.material, kIdentity, b.vertices.data(), static_cast<uint32_t>(b.vertices.size()), b.texture);
                    else
                        renderer.draw(b.material, kIdentity, b.vertices.data(), static_cast<uint32_t>(b.vertices.size()));
                }
        g_late.clear();
    }

    void discard(uint64_t key) { g_keyed.erase(key); }

    void releaseKeyed() { g_keyed.clear(); g_late.clear(); }

    ot::Draw takeKeyed(uint64_t key)
    {
        const auto it = g_keyed.find(key);
        if (it == g_keyed.end())
            return {};
        auto batches = std::make_shared<std::vector<KeyedBatch>>(std::move(it->second));
        g_keyed.erase(it);
        return [batches](bozo::render::Renderer &renderer)
        {
            for (KeyedBatch &b : *batches)
                if (b.late)
                    g_late.push_back(b);
                else if (!b.vertices.empty())
                {
                    if (b.secondDepth)
                        b.material.depthWrite = !g_secondDepthMasked;
                    if (b.texture)
                        renderer.draw(b.material, kIdentity, b.vertices.data(), static_cast<uint32_t>(b.vertices.size()), b.texture);
                    else
                        renderer.draw(b.material, kIdentity, b.vertices.data(), static_cast<uint32_t>(b.vertices.size()));
                }
        };
    }
}

namespace sc3
{
    RecompiledFunction guestFunction(uint32_t address)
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
}

namespace sc3::fp
{
    int32_t ps2FpuCvtWS(float v)
    {
        uint32_t f = 0;
        return static_cast<int32_t>(bozo::ps2f::toInt(bits(v)));
    }
}
