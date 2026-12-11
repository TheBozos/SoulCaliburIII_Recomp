// The 16:9 2D of SC3's screens (twoD::screenWide), the draws' place in their key's batches (drawKeyed, sc3_material.cpp)
// and the frame's late draws. The Game tab's Interface (SC3_WIDE_2D, sc3.ini's wide_2d): Standard, the 2D as the game
// draws it, stretched; Modern (an alpha, twoD::wide2d on: modernUi), the 2D at its own proportions screen by screen and
// the port's retouches: help bands all alike (the mode select's, at the screen's foot, see-through), the Chronicles'
// screens, the title screen's band, the move list, the mode menu's bands and description box, the buttons' exact edges,
// and the "Modern fonts" option (sc3_fonts.cpp, sc3_markers.cpp). Also the camera's zoom (SC3_WIDE_ZOOM) and SC3_2D_DUMP's
// dump of one frame's 2D. Nothing here changes a draw while the game is in 4:3.
#include "sc3_wide.h"
#include "sc3_fonts.h"
#include "sc3_markers.h"
#include "sc3_port.h"

#include "bozo/render/texture_replace.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sc3::draw::wide
{
    using bozo::render::Material;
    using bozo::render::Vertex;
    namespace log
    {
        // The 2D's notes (its dumps, traces and the fonts' draw list): on stderr, with SC3_2D_DUMP only.
        inline void printf(const char *format, ...)
        {
            if (!twoD::dump2d())
                return;
            va_list args;
            va_start(args, format);
            std::vfprintf(stderr, format, args);
            va_end(args);
        }
    }
    // The interface's two modes (F2, Game tab: Interface): Modern, the port's retouches (the 2D at its own proportions and
    // every placement, size and look the port changes); Standard, the game as it draws itself. A retouch belongs to one
    // mode only: the Modern ones all ask modernUi().
    inline bool modernUi() { return twoD::wide2d() > 0.0f; }

    namespace
    {
        // A film playing (the last frame drawn showed one), and the last frame one did (in g_frames).
        bool g_film = false;
        uint64_t g_filmLast = 0;
        float g_screenFadeNow = 0.0f; // the display's fade to black (setScreenFade: 1 black, 0 none)
        float g_screenShown = 1.0f;   // how much of the picture shows (setScreenShown: 0 black, 1 all)
        constexpr uint64_t kAfterFilm = 75u; // the title's PRESS START held this long after a film (1.25 s)
        uint64_t g_fadeSeen = 0; // the last frame the screen was fading (setScreenFade)
    }

    namespace
    {
        constexpr float kCentreX = 2048.0f, kCentreY = 2048.0f;
        // The weapon select's 2D in front of the weapon (its effect icons, the icon data window, its words and scroll bar).
        constexpr uint32_t kWeaponFrontFrom = 8900000u, kWeaponFrontTo = 9600000u;
        constexpr uint32_t kTitleScreen = 0x6u;
        constexpr uint32_t kFight = 0x8u, kCharacterSelect = 0xBu, kModeMenu = 0x7u, kMissionSelect = 0x2Fu, kGallery = 0x1Fu, kGlossary = 0x30u;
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
        // After a draw list, two seconds of the buttons' places frame by frame (as the game put them, as drawn), and of the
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
        // Any of the move list's own flat parts (its rows' grounds, its frame's thin lines) seen in this frame / the last.
        bool g_listPartNow = false, g_listPartBefore = false;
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
            bool button = false; // a button (kButtonsPage): 22 high, its top on its line's
        };
        std::vector<HelpItem> g_helpItemsNow, g_helpItemsBefore;
        // The buttons' font page (circled letters H, A, M, B..., the long ones AP, SP..., the buttons' squares): on the 4:3
        // screen's pixels (a little taller than wide) its round ones came out a little oval: in the move list's cards and the
        // move demonstration's box, each one widened about its middle (60 x 64 pixels measured: 1.07).
        constexpr uint64_t kButtonFont = 0x001340efc0000900ull;
        constexpr float kButtonRound = 1.07f;
        // The move list's cards: the y of each card's letter icon (at its right, on its name's line) this frame and the last.
        std::vector<float> g_cardIconsNow, g_cardIconsBefore;
        // The character select's weapon row backdrop (against a side, above the wall), per side: this frame's, the last's.
        // Only with it are the row's words held at that side (the Random, memory card and bonus panels sit there too).
        bool g_rowNow[2] = {}, g_rowBefore[2] = {};
        // The last band seen, kept half a second: a screen's first frame draws its words before its band, they jumped.
        Help g_helpLast;
        // Modern: a help band's quick fade in (kBandFadeFrames) when it comes or changes height (one line to two): the frame
        // it started (bandSince), its height then and the last frame it was drawn.
        constexpr float kBandFadeFrames = 6.0f;
        uint64_t g_bandSince = 0, g_bandSeen = 0;
        float g_bandHighLast = 0.0f;
        float bandWantedOf(float high) { return high <= 24.0f ? high : high <= 32.0f ? 24.0f : 40.0f; }
        float bandShown()
        {
            if (!(twoD::wide2d() > 0.0f) || g_bandSince == 0u)
                return 1.0f;
            return std::clamp(static_cast<float>(g_frames - g_bandSince) / kBandFadeFrames, 0.0f, 1.0f);
        }
        // A colour brought down to `k` of itself (0xAABBGGRR, its alpha kept): words over a band fading in.
        uint32_t dimmed(uint32_t c, float k)
        {
            const uint32_t r = static_cast<uint32_t>((c & 0xFFu) * k), g = static_cast<uint32_t>(((c >> 8) & 0xFFu) * k),
                           b = static_cast<uint32_t>(((c >> 16) & 0xFFu) * k);
            return (c & 0xFF000000u) | (b << 16) | (g << 8) | r;
        }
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
        // The menus' font, its shadow page (drawn after the words, a few pixels lower), a fight's won-rounds medal.
        constexpr uint64_t kMenuFont = 0x001340efc0000900ull, kShadowFont = 0x001340eff0000900ull, kMedal = 0x00001eb530001450ull;
        // The words' shadows (as the game placed them, with their depth): this frame's and the last's.
        struct Shadow
        {
            float x0, x1, y0, y1;
            uint32_t z;
        };
        std::vector<Shadow> g_shadowsNow, g_shadowsBefore;
        // Flat boxes (a dialogue's ground, 100 by 30 or more) of this frame and the last: a menu's underline behind one
        // stays behind it.
        std::vector<Shadow> g_coversNow, g_coversBefore;
        // A slider's line (the Overdrive setting's: flat, 2 high, 200 to 300 long), this frame's and the last's.
        Shadow g_sliderNow{}, g_sliderBefore{};
        // The character creation's preview (its arch's top piece seen, drawn): this frame's, the last's, and its middle.
        bool g_previewNow = false, g_previewBefore = false;
        float g_previewMid = 0.0f;
        constexpr uint32_t kColours = 0x28u, kLogos = 0x1Du, kChronicleMap = 0x2Cu, kChronicleData = 0x29u, kTournament = 0x16u;
        // The Chronicles' panels (the dialogue's or the unit's box, its name plate, its portrait's round frame), laid out
        // by the game for 16:9.
        // The dialogue's box narrower at its left (its lines used little more than half of it), its name plate shorter.
        // 90 narrower (150 at first: made wider twice); its lines from its left side, kDialogueIndent in.
        constexpr float kDialogueNarrower = 90.0f, kPlateShorter = 100.0f, kDialogueIndent = 28.0f;
        // Its lines and name against its right side, this far from it (the portrait's frame overlaps the box's end).
        constexpr float kPlateMargin = 36.0f;
        // The right ends of the dialogue's lines and of its name, this frame's and the last's (0: none).
        float g_lineEndsNow = 0.0f, g_lineEndsBefore = 0.0f, g_plateWordsNow = 0.0f, g_plateWordsBefore = 0.0f;
        constexpr uint64_t kPanelBox = 0x001315b8a0008990ull, kPanelPlate = 0x001315b390008950ull, kPanelFrame = 0x001315b200008910ull;
        // The round frame (and its portrait or emblem) 7% wider about its middle: round (the PS2's pixels taller than wide,
        // it came out an upright oval: 267 wide, 288 tall).
        constexpr float kFrameRound = 1.07f;
        // A unit's panel (its box in the screen) 20% narrower from the frame's right side: its plate, its box, its lines'
        // places (their letters as they are), its buttons and arrows. Its L1 and R1 their width back, round (kButtonRound).
        constexpr float kUnitNarrow = 0.8f;
        constexpr uint64_t kShoulderPage = 0x001341d7ull;
        // An episode's map (Chronicles), the fight result's stats diamond, the fights' portrait page, the tournament's brackets.
        constexpr uint64_t kEpisodeMap = 0x000243cd00000180ull, kDiamond = 0x00001faf60001300ull, kPortraits = 0x00001faf500012c0ull;
        constexpr uint64_t kBrackets = 0x0000ebc2d0000ac0ull;
        // An episode's map frame: its top and foot (bars), its left and right sides.
        constexpr uint64_t kMapTop = 0x000242b280000780ull, kMapFoot = 0x000242b4040007c0ull, kMapLeft = 0x000242b608000800ull,
                           kMapRight = 0x000242b818000840ull;
        // An episode's map seen (this frame, the last); the tournament frame's right side; a QTE's bar seen.
        // The VS screen's SOULCALIBUR III word's middle (its main layer), this frame's and the last's (0: none).
        float g_logoWordNow = 0.0f, g_logoWordBefore = 0.0f;
        bool g_episodeNow = false, g_episodeBefore = false, g_qteNow = false, g_qteBefore = false;
        float g_bracketsRightNow = 0.0f, g_bracketsRightBefore = 0.0f;
        Box g_popupNow, g_popupBefore;
        uint32_t g_popupDepthNow = 0, g_popupDepthBefore = 0;
        Box g_miniNow, g_miniBefore, g_panelNow, g_panelBefore, g_plateNow, g_plateBefore, g_frameNow, g_frameBefore, g_diamondNow, g_diamondBefore;
        // A small box under a story's text (Commencer combat, Suivant, Faites votre choix: its dark ground), with its depth.
        struct SmallBox
        {
            Box box;
            uint32_t z = 0;
        };
        SmallBox g_smallNow, g_smallBefore;
        Box g_glowNow, g_glowBefore;
        std::vector<Box> g_galleryWordsNow, g_galleryWordsBefore;
        uint64_t g_helpLastFrame = 0;
        uint64_t g_helpChanged = 0; // the frame the help band last changed height (one line to two)
        // The last frame the help band's words were seen: a frame or two without them (the character select loading a
        // fighter: no 2D drawn that frame) is no change of band (its words were hidden a frame: they jumped).
        uint64_t g_helpItemsSeen = 0;
        // Modern: the font's words at the foot of a fight's screen with no help band (APPUYEZ SUR LA TOUCHE START POUR
        // PASSER, under the victory pose): given the reference's band (drawLate), held a second and a half after they
        // were last seen (they blink).
        bool g_pressThis = false;
        bool g_medalThis = false; // a won-rounds medal or its count placed (wideRules): drawn late, over the help band
        uint64_t g_pressSeen = 0;
        // START pressed (startPressed): its words, while still drawn (going), give no band; the next ones (a second
        // APPUYEZ after a first, the frame after they went) do.
        bool g_pressWait = false, g_pressWordsNow = false;
        // Modern: the move demo's help line (Désactiver les infos, Retour: no band under it), given the same band, while seen.
        bool g_demoThis = false;
        uint64_t g_demoSeen = 0;
        // Modern: the title's APPUYEZ last seen (their band kept after START, into the mode menu, until its own help
        // band comes: the band stays on the screen; 0 none).
        uint64_t g_titleBandSeen = 0;
        // The bars' block as the game placed it: its timer's background (the left half of its two pieces, 46 x 64, at
        // 274, 2 in a fight with the interface (top) at 0) seen this frame, and the move it gave the block, kept from the
        // last frame it was seen (the interface (top) setting: the whole block moved by it).
        float g_timerX0Now = 1e9f, g_timerY0Now = 0.0f;
        float g_hudMoveX = 0.0f, g_hudMoveY = 0.0f;
        // The won-rounds medal (the first player's) as the game placed it, its right side and top, kept from the last frame
        // it was seen (its count beside it: the interface (bottom) setting moves both).
        // The character select's handicap panel (its frame, 288 x 64, and what is in it: its bar, its 100 %), by side,
        // as the game placed it (this frame, the last).
        constexpr uint64_t kHandicapFrame = 0x000027baf01606d0ull;
        Box g_handicapNow[2], g_handicapBefore[2];
        Box g_sideEmblemNow[2]; // a Chronicle fight's sides' emblems, as last seen (wideRules)
        uint64_t g_sideEmblemFrame[2] = {};
        std::vector<Box> g_creationBoxesNow, g_creationBoxesBefore; // the creation's boxes (wideRules), this frame, the last
        // Quick saves: a memory card message that only tells (cardMessage) on screen: its box (flat, at 16.19 M) and what
        // is in it (its words, nearer) hidden, as long as the box is drawn (its place this frame, the last).
        bool g_cardTelling = false;
        uint64_t g_cardBoxSeen = 0, g_cardSince = 0;
        Box g_cardBoxNow, g_cardBoxBefore;
        float g_medalScale = 1.0f; // the medals' shrinking (to 18 lines high), their counts' with them
        Box g_medalRaw[2], g_medalShown[2]; // the players' won-rounds medals as the game placed them, as shown
        constexpr float kMedalPageLower = 12.0f; // the interface (bottom) page draws them 12 lower than a fight
        constexpr uint32_t kMedalPageBar = 1335877u; // that page's bottom bar's depth
        uint64_t g_medalFrame[2] = {}; // the frame each was last seen in (a count goes by one seen in the last half second)
        const KeyedBatch *g_pressBand = nullptr;
        // The menus' dark bands that run out of the screen at a side (the mode menu's, under Solo, Combat VS...): this
        // frame's and the last's, as the game placed them, with the side they are held against.
        struct Band
        {
            float x0, x1, y0, y1, side;
        };
        std::vector<Band> g_bandsNow, g_bandsBefore, g_bandsLast;
        // The mode menu's labels (Solo, Combat VS...: in front of everything, 16.7 M) as placed, this frame's and the last.
        struct Label
        {
            float x0, x1, y0, y1;
            bool seen = true; // drawn with some alpha (a left menu's lines are drawn unseen)
        };
        std::vector<Label> g_labelsNow, g_labelsBefore;
        // The mode menu's bands as drawn this frame (their dark texture, then the chosen one's highlight over one of them):
        // their top and foot and the texture rows there.
        constexpr uint64_t kMenuBand = 0x000022b920000700ull, kMenuHighlight = 0x000022ba30000740ull;
        // The mode menu's bands, Modern: cut at row 20.75 of their 32 (their navy to row 20 sampled whole, their last,
        // darker row 21 left out; see drawKeyed).
        constexpr float kBandCut = 20.75f / 32.0f;
        constexpr uint64_t kFontPage = 0x001340efc0000900ull; // the menus' font (its letters, its d-pads)
        struct MenuBand
        {
            uint64_t frame;
            float x0, yTop;
            GsVertex corners[2]; // as drawn
            std::shared_ptr<const bozo::render::Texture> texture;
            uint64_t tex1; // its sampling (nearest or bilinear), the highlight's then
        };
        std::vector<MenuBand> g_menuBands;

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
        // A description line placed this draw (its move, descDown): told to its batch.
        bool g_descThis = false;
        float g_descApplied = 0.0f;
        // The lines' move for this frame's whole block (drawn: all its lines placed), else the one applied.
        float descShift(float applied)
        {
            const Help &box = g_descBoxNow.y1 > g_descBoxNow.y0 ? g_descBoxNow : g_descBoxBefore;
            if (box.y1 <= box.y0 || g_descTextNow.y1 <= g_descTextNow.y0)
                return applied;
            return (box.y0 + box.y1) * 0.5f + 3.0f - (g_descTextNow.y0 + g_descTextNow.y1) * 0.5f;
        }
    }

    bool versusScreen() { return (g_versusNow || g_versusBefore) && !g_barsNow && !g_barsBefore && twoD::screenWide() && twoD::scene() == kFight; }

    namespace
    {
        void wideRules(GsVertex *vertices, size_t count, bool textured, uint64_t texture);
        void fourThree(GsVertex *vertices, size_t count, bool textured, uint64_t texture, float rx0, float rx1, float ry0, float ry1);
        int g_ruleLine = 0; // the line of the 2D rule that placed the last draw (the 2D dump)
        // An episode's map picture (320 x 224, a 4:3 picture: the unit panel's, the loading screen's) and the field's
        // mini-map (the same picture, 140 x 120): the game narrows them for 16:9 (the mini-map's texture narrower still):
        // made 4:3 by their height. Where the game drew it (raw), where the rules put it (from) and where it went (to):
        // the marks on it (units, towns, numbers) moved with it, their shape kept. This frame's, the last's.
        struct MapFit
        {
            float rx0 = 0, rx1 = 0, ry0 = 0, ry1 = 0, from0 = 0, from1 = 0, to0 = 0, to1 = 0;
            bool any() const { return rx1 > rx0; }
            float place(float x) const { return to0 + (x - from0) * (to1 - to0) / std::max(from1 - from0, 1.0f); }
        };
        MapFit g_mapNow, g_mapBefore, g_miniFitNow, g_miniFitBefore;
        // The map's selector (its four corners, the field's) as the game drew it, this frame's and the last's.
        float g_selX0Now = 1e9f, g_selX1Now = -1e9f, g_selX0Before = 1e9f, g_selX1Before = -1e9f;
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
        g_ruleLine = 0;
        float gx0 = count ? vertices[0].x : 0.0f, gx1 = gx0;
        for (size_t i = 1; i < count; ++i)
            gx0 = std::min(gx0, vertices[i].x), gx1 = std::max(gx1, vertices[i].x);
        wideRules(vertices, count, textured, texture);
        fourThree(vertices, count, textured, texture, gx0, gx1, r0, r1);
        // Jumps (SC3_2D_DUMP): in a screen's first 5 s, a draw the game placed as on the frame before (its texture, its
        // place) that the rules placed 1.5 pixels or more away from where they did then: written, with the rule.
        if (twoD::dump2d() && count && texture != 0u)
        {
            static uint32_t lastScene = ~0u;
            static uint64_t sceneFrom = 0;
            if (twoD::scene() != lastScene)
                lastScene = twoD::scene(), sceneFrom = g_frames;
            struct Placed
            {
                uint64_t frame;
                float x0, x1, y0, y1;
                int rule;
            };
            static std::map<std::tuple<uint64_t, int, int, int, int>, Placed> placed;
            if (g_frames <= sceneFrom + 300u)
            {
                float f0 = vertices[0].y, f1 = f0, e0 = vertices[0].x, e1 = e0;
                for (size_t i = 1; i < count; ++i)
                    f0 = std::min(f0, vertices[i].y), f1 = std::max(f1, vertices[i].y), e0 = std::min(e0, vertices[i].x), e1 = std::max(e1, vertices[i].x);
                const auto id = std::make_tuple(texture, static_cast<int>(std::lround(gx0)), static_cast<int>(std::lround(gx1)),
                                                static_cast<int>(std::lround(r0)), static_cast<int>(std::lround(r1)));
                auto it = placed.find(id);
                if (it != placed.end() && it->second.frame + 1u == g_frames &&
                    (std::fabs(it->second.x0 - e0) >= 1.5f || std::fabs(it->second.x1 - e1) >= 1.5f || std::fabs(it->second.y0 - f0) >= 1.5f ||
                     std::fabs(it->second.y1 - f1) >= 1.5f))
                {
                    log::printf("[sc3:jump] frame %llu (scene 0x%x, %llu in) tex %016llx game x %.0f..%.0f y %.0f..%.0f: x %.0f..%.0f y %.0f..%.0f (rule %d) -> x %.0f..%.0f y %.0f..%.0f (rule %d)\n",
                                 static_cast<unsigned long long>(g_frames), lastScene, static_cast<unsigned long long>(g_frames - sceneFrom),
                                 static_cast<unsigned long long>(texture), gx0 - kLeft, gx1 - kLeft, r0 - kTop, r1 - kTop, it->second.x0 - kLeft,
                                 it->second.x1 - kLeft, it->second.y0 - kTop, it->second.y1 - kTop, it->second.rule, e0 - kLeft, e1 - kLeft, f0 - kTop,
                                 f1 - kTop, g_ruleLine);
                }
                placed[id] = {g_frames, e0, e1, f0, f1, g_ruleLine};
                if (placed.size() > 20000u)
                    placed.clear();
            }
        }
        // The mode menu's labels, as placed (their bands are put under them, see wideRules).
        if (twoD::screenWide() && twoD::scene() == kModeMenu && textured && (texture >> 32) == 0x001340efull && count &&
            vertices[0].z >= kLabelDepth)
        {
            Label l{vertices[0].x, vertices[0].x, vertices[0].y, vertices[0].y, (vertices[0].rgba >> 24) != 0u};
            for (size_t i = 1; i < count; ++i)
                l.x0 = std::min(l.x0, vertices[i].x), l.x1 = std::max(l.x1, vertices[i].x), l.y0 = std::min(l.y0, vertices[i].y), l.y1 = std::max(l.y1, vertices[i].y);
            if (l.y1 - l.y0 <= 30.0f)
            {
                g_labelsNow.push_back(l);
                // Each letter (a sprite: its two corners) a game pixel taller at its top, its texture's rows with it: the
                // texture pack's outline runs past the top of its cell, it was cut flat (O, t, the i's dot). Recorded
                // above as the game placed it: its band goes by that.
                constexpr float kTaller = 1.0f;
                for (size_t i = 0; i + 1 < count; i += 2)
                {
                    GsVertex &a = vertices[i].y <= vertices[i + 1].y ? vertices[i] : vertices[i + 1];
                    const GsVertex &b = &a == &vertices[i] ? vertices[i + 1] : vertices[i];
                    if (b.y - a.y < 1.0f)
                        continue;
                    const float perUnit = (b.t / b.q - a.t / a.q) / (b.y - a.y);
                    a.y -= kTaller;
                    a.t -= perUnit * kTaller * a.q;
                }
            }
        }
        // The move list, once placed: its foot (Retour and its buttons, the frame's bottom and its ornaments, the backdrop's
        // and the sides' lower ends: all below its rows' end, y 380) raised by 20, the frame shorter. Retour sat far
        // below the rows.
        // Only while the list is shown (its backdrop, its rows or its frame's lines seen in this frame or the last): held
        // after it closed (2 s, then 6 frames), the pause menu's help band (its words at these depths too) was raised with
        // it, then dropped back.
        if (twoD::screenWide() && twoD::scene() == kFight && count && vertices[0].z >= kListDepth && vertices[0].z < kPauseDepthEnd &&
            (g_listNow || g_listPartNow || g_listPartBefore || (g_listLast != 0u && g_frames <= g_listLast + 1u)))
        {
            constexpr float kRowsEnd = 380.0f, kRaise = 20.0f;
            for (size_t i = 0; i < count; ++i)
                if (vertices[i].y > kTop + kRowsEnd)
                    vertices[i].y -= kRaise;
        }
        if (dumping2d() && count)
        {
            float f0 = vertices[0].y, f1 = f0, e0 = vertices[0].x, e1 = e0;
            for (size_t i = 1; i < count; ++i)
                f0 = std::min(f0, vertices[i].y), f1 = std::max(f1, vertices[i].y), e0 = std::min(e0, vertices[i].x), e1 = std::max(e1, vertices[i].x);
            log::printf("[sc3:2ddump]   rule %d -> x %.0f..%.0f y %.0f..%.0f\n", g_ruleLine, e0 - kLeft, e1 - kLeft, f0 - kTop, f1 - kTop);
        }
        if (g_frames <= g_traceUntil && texture == kButtonsPage && count)
        {
            float f0 = vertices[0].y, f1 = f0;
            for (size_t i = 1; i < count; ++i)
                f0 = std::min(f0, vertices[i].y), f1 = std::max(f1, vertices[i].y);
            log::printf("[sc3:trace]   button x %.1f y %.1f..%.1f -> %.1f..%.1f\n", rx - kLeft, r0 - kTop, r1 - kTop,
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
        // At the game's size: a replacement (the HD buttons, a texture pack's page) fills its cell as the game's does, 1:1;
        // then a little smaller about their middle, both ways (kButtonShown: at their full size they looked heavy).
        constexpr float kButtonShown = 0.92f;
        const float middle = (y0 + y1) * 0.5f, centre = (x0 + x1) * 0.5f, square = std::pow(0.75f, twoD::wide2d()) * kSquare;
        for (size_t i = 0; i < count; ++i)
        {
            vertices[i].y = middle + (vertices[i].y - middle) * square * kButtonShown;
            vertices[i].x = centre + (vertices[i].x - centre) * kButtonShown;
        }
    }

    namespace
    {
    // After the rules: the Chronicles' map pictures made 4:3 (and what is drawn on them moved with them), the loading
    // screen's banners out by as much, the unit list's icons square, the field's selector square.
    void fourThree(GsVertex *vertices, size_t count, bool textured, uint64_t texture, float rx0, float rx1, float ry0, float ry1)
    {
        const float amount = twoD::wide2d();
        if (count == 0u || !twoD::screenWide() || amount <= 0.0f)
            return;
        const uint32_t scene = twoD::scene();
        if (scene != kChronicleMap && scene != kFight && scene != kCreation)
            return;
        const float across = std::pow(0.75f, amount);
        // A width as high as this many lines, square on the screen (the 4:3 picture's columns brought in, on 16:9).
        const float squareWide = 640.0f / 448.0f * 0.75f * across;
        float ox0 = vertices[0].x, ox1 = ox0;
        for (size_t i = 1; i < count; ++i)
            ox0 = std::min(ox0, vertices[i].x), ox1 = std::max(ox1, vertices[i].x);
        const float rw = rx1 - rx0, rh = ry1 - ry0;
        const uint64_t low = texture & 0xFFFFFFFFull;
        if (scene == kCreation)
        {
            // The creation's arrows and its L1 and R1 (the game put them on its parts panel's left side and inside its
            // right one): inside the panel as the game laid it (x 248 to 636, stretched), clear of its frame; the arrows
            // brought in, L1 and R1 their width back, round (kButtonRound).
            const bool arrow = textured && texture == kButtonFont && rw <= 24.0f && rh >= 30.0f && rh <= 48.0f;
            const bool shoulder = textured && (texture >> 32) == 0x001341d7ull && rw <= 24.0f && rh <= 28.0f;
            if ((arrow || shoulder) && ry0 - kTop >= 180.0f && ry1 - kTop <= 260.0f &&
                (std::abs((rx0 + rx1) * 0.5f - (kLeft + 247.0f)) <= 8.0f || std::abs((rx0 + rx1) * 0.5f - (kLeft + 624.0f)) <= 8.0f))
            {
                const bool left = (rx0 + rx1) * 0.5f < kCentreX;
                const float to = left ? kLeft + 263.0f : kLeft + 617.0f;
                const float width = shoulder ? rw * kButtonRound : rw * across;
                const float middle = (ox0 + ox1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = to + (vertices[i].x - middle) * width / std::max(ox1 - ox0, 1.0f);
            }
            return;
        }
        const auto fit = [&](MapFit &f, float to0, float to1) {
            f = MapFit{rx0, rx1, ry0, ry1, ox0, ox1, to0, to1};
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = f.place(vertices[i].x);
        };
        const float wide43 = rh * squareWide * 4.0f / 3.0f;
        // The unit panel's map (left side kept: the unit list is at its left), the loading screen's (about its middle).
        if (textured && low == 0x00000180ull && rh >= 180.0f && rh <= 240.0f &&
            ((scene == kChronicleMap && rw >= 200.0f && rw <= 280.0f && rx0 - kLeft >= 250.0f) ||
             (scene == kFight && rw >= 250.0f && rw <= 300.0f && ry0 - kTop >= 60.0f && ry0 - kTop <= 100.0f)))
        {
            if (scene == kChronicleMap)
                fit(g_mapNow, ox0, ox0 + wide43);
            else
                fit(g_mapNow, (ox0 + ox1 - wide43) * 0.5f, (ox0 + ox1 + wide43) * 0.5f);
            return;
        }
        // The field's mini-map (right side kept, against the screen's).
        if (scene == kChronicleMap && textured && low == 0x40000180ull && rw >= 80.0f && rw <= 200.0f && rh >= 80.0f && rh <= 200.0f &&
            rx0 - kLeft >= 300.0f)
        {
            fit(g_miniFitNow, ox1 - wide43, ox1);
            return;
        }
        // What is drawn on them: moved with them (by its middle), its shape kept. Not the field's selector and route dots
        // passing over the mini-map's place (drawn on the field: the route broke where it crossed it).
        const bool fieldMark = textured && ((texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d40ull ||
                                            (texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d00ull ||
                                            (texture & 0xFFFFFFFF00000FFFull) == 0x001315c100000e40ull);
        for (const MapFit *f : {g_mapNow.any() ? &g_mapNow : &g_mapBefore, g_miniFitNow.any() ? &g_miniFitNow : &g_miniFitBefore})
            // (Also the font's marks reaching above its top: the arrow over a start point, its foot on the map, its top above
            // it: left behind, it sat off its point, and jumped as it bobbed in and out.)
            if (!fieldMark && f->any() && rx0 >= f->rx0 - 2.0f && rx1 <= f->rx1 + 2.0f &&
                ry0 >= f->ry0 - (textured && (texture >> 32) == 0x001340efull && rh <= 30.0f ? 30.0f : 2.0f) && ry1 <= f->ry1 + 2.0f &&
                (rw < f->rx1 - f->rx0 - 4.0f || rh < f->ry1 - f->ry0 - 4.0f))
            {
                const float middle = (ox0 + ox1) * 0.5f, shift = f->place(middle) - middle;
                // The loading screen's marks (squares, triangles): the game narrows them for 16:9: their width back.
                const float widen = scene == kFight && !textured && rw <= 20.0f && rh <= 20.0f ? 1.0f / kGameNarrow : 1.0f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + shift + (vertices[i].x - middle) * widen;
                return;
            }
        // The loading screen's banners (red at the map's left, blue at its right): out by as much as the map grew.
        const MapFit &map = g_mapNow.any() ? g_mapNow : g_mapBefore;
        // Its two names under the map, at its left and right sides: with them.
        if (scene == kFight && textured && map.any() && (texture >> 32) == 0x001340efull && ry0 >= map.ry1 && ry0 - map.ry1 <= 30.0f &&
            (std::abs(rx0 - map.rx0) <= 6.0f || std::abs(rx1 - map.rx1) <= 6.0f))
        {
            const float shift = std::abs(rx0 - map.rx0) <= 6.0f ? map.to0 - map.from0 : map.to1 - map.from1;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x += shift;
            return;
        }
        // Its LOADING word (blinking, the game's font, at its lower right, under the right banner): against the screen's
        // lower right corner, as far from its right side as from its foot (8 lines). By its place (any language).
        if (scene == kFight && textured && map.any() && (texture >> 32) == 0x001340efull && ry0 - kTop >= 385.0f && ry1 - kTop <= 430.0f &&
            rx0 - kLeft >= 400.0f && rh <= 36.0f)
        {
            const float right = kLeft + 640.0f - 8.0f * squareWide, foot = kTop + 448.0f - 8.0f;
            float oy1 = vertices[0].y;
            for (size_t i = 1; i < count; ++i)
                oy1 = std::max(oy1, vertices[i].y);
            const float dx = right - ox1, dy = foot - oy1;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x += dx, vertices[i].y += dy;
            return;
        }
        if (scene == kFight && textured && map.any() && rh >= 240.0f && rh <= 270.0f && rw >= 50.0f && rw <= 80.0f &&
            ry0 - kTop >= 60.0f && ry0 - kTop <= 85.0f)
        {
            const float grown = ((map.to1 - map.to0) - (map.from1 - map.from0)) * 0.5f;
            const float shift = (rx0 + rx1) * 0.5f < (map.rx0 + map.rx1) * 0.5f ? -grown : grown;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x += shift;
            return;
        }
        if (scene != kChronicleMap || !textured)
            return;
        // The unit list's icons (the weapon, the number, at each name's left): square, as high as their bar, their
        // right side kept against it.
        if (((texture >> 32) == 0x001315bcull || (texture >> 32) == 0x001315bdull) && rw >= 18.0f && rw <= 32.0f && rh >= 24.0f &&
            rh <= 36.0f)
        {
            const float left = ox1 - rh * squareWide;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = left + (vertices[i].x - ox0) * (ox1 - left) / std::max(ox1 - ox0, 1.0f);
            return;
        }
        // The field's selector (its four corners): each corner square about its middle, the two columns as far apart as
        // the two rows on the screen (they were wider apart: the selector a little wider than high).
        if (((texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d40ull || (texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d00ull) &&
            rw <= 40.0f && rh <= 40.0f)
        {
            g_selX0Now = std::min(g_selX0Now, rx0), g_selX1Now = std::max(g_selX1Now, rx1);
            const float s0 = g_selX1Before > g_selX0Before ? g_selX0Before : g_selX0Now;
            const float s1 = g_selX1Before > g_selX0Before ? g_selX1Before : g_selX1Now;
            const float half = std::max(0.0f, (s1 - s0 - rw) * 0.5f), side = (rx0 + rx1) * 0.5f < (s0 + s1) * 0.5f ? -1.0f : 1.0f;
            const float middle = (ox0 + ox1) * 0.5f;
            const float to = middle - side * half * (across / kGameNarrow - squareWide);
            const float width = rh * squareWide / std::max(ox1 - ox0, 1.0f);
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = to + (vertices[i].x - middle) * width;
            return;
        }
    }

    void wideRules(GsVertex *vertices, size_t count, bool textured, uint64_t texture)
    {
#define return for (g_ruleLine = __LINE__;;) return
        const float amount = twoD::wide2d();
        if (count == 0u || !twoD::screenWide())
            return;
        float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
        uint32_t zBack = vertices[0].z, zFront = vertices[0].z;
        for (size_t i = 1; i < count; ++i)
        {
            x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            zBack = std::min(zBack, vertices[i].z), zFront = std::max(zFront, vertices[i].z);
        }
        const uint32_t scene = twoD::scene();
        // The timer's background (the bars' block's left half of it): where the game put the block (see g_hudMoveX).
        if (zBack >= kBarsDepth && zFront < kBarsDepthEnd && texture == 0x00001eb32c001350ull && x1 - x0 >= 44.0f && x1 - x0 <= 48.0f &&
            y1 - y0 >= 60.0f && y1 - y0 <= 68.0f && x0 < g_timerX0Now)
            g_timerX0Now = x0, g_timerY0Now = y0;
        if (scene == kFight && zBack >= kBarsDepth && zFront < kBarsDepthEnd && y1 - g_hudMoveY - kTop <= 90.0f && x0 - g_hudMoveX >= kLeft - 1.0f &&
            x1 - g_hudMoveX <= kRight + 1.0f)
            g_barsNow = true;
        if (amount <= 0.0f)
            return;
        // The arena select's map (the world map, 560 x 240 where the game draws it) stretched across as before the 2D was
        // brought back to its own proportions: the map as the stretched 16:9 screen had it. Its arenas' marks (the title
        // font's big dot) at their places on it, each one narrowed about its own centre only: round (stretched with the map
        // they came out a third wider than high; the texture pack's dot, upscaled into an uneven octagon, made them look
        // taller than wide: redrawn round in the pack, see the dictionary of textures).
        constexpr uint64_t kArenaMap = 0x000027c4400877d0ull, kArenaMark = 0x001340efdc000900ull;
        if (scene == kCharacterSelect && textured && texture == kArenaMap)
            return;
        if (scene == kCharacterSelect && textured && texture == kArenaMark && y0 - kTop >= 30.0f && y1 - kTop <= 290.0f && x1 - x0 <= 80.0f)
        {
            // The game maps the dot's cell a little narrower than high (the round dot came out 40 x 45 pixels on a 2560 x
            // 1440 screen, as measured): widened by that much (1.11), round.
            constexpr float kMarkRound = 1.11f;
            const float middle = (x0 + x1) * 0.5f, across = std::pow(0.75f, amount) * kMarkRound;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = middle + (vertices[i].x - middle) * across;
            return;
        }
        // The ornament on the select's wall (its wings and the red gem in the middle, drawn across the whole screen): its
        // own shape back, about the screen's middle (left across the screen, it came out stretched).
        constexpr uint64_t kWallOrnament = 0x000027b790087710ull;
        if (scene == kCharacterSelect && textured && texture == kWallOrnament)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * std::pow(0.75f, amount);
            return;
        }
        // The menus' two pillars (left and right, the screen's height): as the game draws them, at the screen's sides, their
        // width kept (narrowed as the rest of the 2D, a quarter narrower, the texture pack's art came out thin).
        constexpr uint64_t kPillarLeft = 0x000022b480000680ull, kPillarRight = 0x000022b8100006c0ull;
        if (textured && (texture == kPillarLeft || texture == kPillarRight))
            return;
        // The mission select's backdrop (the whole screen, laid a 16:9 width wide by the game: 797, past the screen's sides):
        // its own proportions back, across the screen exactly, its height as the game draws it (as the walls, below).
        constexpr uint64_t kMissionBackdrop = 0x0000f3d980000180ull;
        if (twoD::scene() == 0x2Fu && textured && texture == kMissionBackdrop)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * kGameNarrow;
            return;
        }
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
            // its factor): its own proportions back, as on the PS2's 4:3 screen: across the whole screen (the game's
            // narrowing taken back about the centre), its height as the game draws it (zoomed to keep a square pixel's
            // shape, its top and foot were cut).
            if (textured && texture == kGalleryBackdrop && x1 - x0 >= 400.0f && y1 - y0 >= 400.0f)
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) / kGameNarrow;
                // Modern: the wall's foot (its gold ledge, the picture's last 14 lines of 448) left out, the wall reaching
                // the screen's foot: the help band at the foot as everywhere (over the ledge, bright under it, the band
                // looked cut in two; above it, a strip under the band).
                if (modernUi())
                {
                    constexpr float kWall = 434.0f / 448.0f;
                    float top = vertices[0].t;
                    for (size_t i = 1; i < count; ++i)
                        top = std::min(top, vertices[i].t);
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].t = top + (vertices[i].t - top) * kWall;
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
        // Modern, the Chronicle's instructions: the class tiles at the left of the unit names (a number or a class's sign, its
        // texture one per class, 25 by 30): taller
        // than the name's frame (its gold lines 27 high), they stood out of it. Made as tall, their shape kept, centred on
        // it, against it at their right; then placed as before.
        if (modernUi() && scene == kChronicleMap && textured && (texture >> 32) >= 0x001315b8ull && (texture >> 32) <= 0x001315beull && x1 - x0 >= 20.0f &&
            x1 - x0 <= 30.0f && y1 - y0 >= 28.0f && y1 - y0 <= 32.0f)
        {
            const float scale = 27.0f / 30.0f, middle = y0 + 15.0f;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = x1 - (x1 - vertices[i].x) * scale;
                vertices[i].y = middle + (vertices[i].y - middle) * scale;
            }
            x0 = x1 - (x1 - x0) * scale;
            y0 = middle + (y0 - middle) * scale, y1 = middle + (y1 - middle) * scale;
        }
        // The Chronicle's field: the effects the game draws as sprites at the 3D's depth (a fortress being repaired, Hill's
        // sparks: at 27 000, near the field's own): placed by the game on the 3D, as Standard shows (right on the tower).
        // Left there (brought in as the 2D, they slid towards the screen's middle as the camera moved: 58 pixels off at
        // the left).
        if (scene == kChronicleMap && zFront < 100000u && x1 - x0 <= 64.0f && y1 - y0 <= 64.0f)
            return;
        // Modern, the Chronicle's loading screens (black, scene 0x2C): its LOADING word (the font, at the lower right, in front
        // of all at 16.7 M, late) against the screen's lower right corner, as far from its right side as from its foot (8
        // lines; by its place, any language).
        // The same on a fight's black loading screen (scene 0x8, between the fights of a chronicle), same place, same depth.
        // Its shadow (the same word in black, 2 lower): moved as the word, 2 lower still (moved by its own foot, it came
        // up onto the word). 8 lines across: in columns as the chapter's loading (squareWide), the same place.
        if (modernUi() && (scene == kChronicleMap || scene == kFight) && textured && (texture >> 32) == 0x001340efull &&
            zFront >= 16690000u && y0 - kTop >= 390.0f && y1 - kTop <= 430.0f && x0 - kLeft >= 440.0f && y1 - y0 <= 30.0f)
        {
            const bool shadow = (vertices[0].rgba & 0x00FFFFFFu) == 0u;
            const float right = kRight - 8.0f * (640.0f / 448.0f * 0.75f * across), foot = kTop + 448.0f - 8.0f;
            const float wordFoot = shadow ? y1 - 2.0f : y1;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = right - (x1 - vertices[i].x) * across;
                vertices[i].y += foot - wordFoot;
            }
            return;
        }
        // The fighters' names on the character select (under the fighters, 13.36 M) and on the VS screen (at their feet):
        // each one centred on its side's quarter of the screen (the game puts the left one against the middle, the right
        // one from it). Its letters brought in about its middle; its shadows (the same words, a few pixels off, after it)
        // moved as it was, so they stay under it. A long name kept on the screen.
        {
            constexpr uint64_t kNameWords = 0x001340eff8000900ull, kNameShadow = 0x001340eff0000900ull;
            const bool nameTexture = textured && (texture == kNameWords || texture == kNameShadow);
            const bool selectName = scene == kCharacterSelect && nameTexture && zBack == 13359974u && zFront == 13359974u &&
                                    y0 - kTop >= 225.0f && y1 - kTop <= 290.0f;
            const bool versusName = scene == kFight && nameTexture && versusScreen() && y0 - kTop >= 355.0f && y1 - kTop <= 410.0f &&
                                    y1 - y0 >= 24.0f && y1 - y0 <= 36.0f;
            if (selectName || versusName)
            {
                static float centre[2][2] = {}, shift[2][2] = {};
                static uint64_t seen[2][2] = {};
                const int screen = selectName ? 0 : 1, side = (x0 + x1) * 0.5f < kCentreX ? 0 : 1;
                const float middle = (x0 + x1) * 0.5f, target = kLeft + (side == 0 ? 160.0f : 480.0f);
                const bool words = (vertices[0].rgba >> 24) >= 0x7Fu && texture == kNameWords;
                if (words || seen[screen][side] != g_frames)
                {
                    centre[screen][side] = middle;
                    const float half = (x1 - x0) * 0.5f * across;
                    shift[screen][side] = std::max(0.0f, kLeft + 4.0f - (target - half)) - std::max(0.0f, target + half - (kRight - 4.0f));
                    seen[screen][side] = g_frames;
                }
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = target + shift[screen][side] + (vertices[i].x - centre[screen][side]) * across;
                return;
            }
        }
        // The move demonstration's info box (the practice's move list, a move played: its name, buttons and inputs at the
        // screen's top, 16.15 M, in a box drawn at 15.70 M): as the 2D, in its box (taken for the move list, it was made
        // smaller about the list's foot: below its box). Not while the list itself is shown (its rows or its frame).
        constexpr uint32_t kDemoInfo = 16153014u, kDemoHelp = 15990420u;
        // By its top: the move's name carries unseen letters far below (y 26 to 208), the box's other words do not.
        // Its top line (the name, the letter icons H H B) 2 lower and its inputs (A A B, at y 70) 2 higher, the inputs from
        // where the name starts (12 further right): they sat against the box's top, its foot and its left side.
        if (scene == kFight && zBack == kDemoInfo && zFront == kDemoInfo && y0 - kTop <= 120.0f && !g_listPartNow && !g_listPartBefore &&
            !g_barsNow && !g_barsBefore)
        {
            const bool inputs = y0 - kTop >= 60.0f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += inputs ? -2.0f : 2.0f, vertices[i].x += inputs ? 12.0f : 0.0f;
            aboutCentre();
            if (textured && texture == kButtonFont && count == 2u)
            {
                const float middle = (vertices[0].x + vertices[1].x) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * kButtonRound;
            }
            return;
        }
        // Its help line (Activer les infos, Retour: a line at y 380, no band under it): down at the help band's height.
        if (scene == kFight && zBack == kDemoHelp && zFront == kDemoHelp && y0 - kTop >= 370.0f && y1 - kTop <= 405.0f && !g_barsNow &&
            !g_barsBefore && !g_listPartNow && !g_listPartBefore)
        {
            if (modernUi() && textured)
            {
                // Modern: placed as a one-line help band's (the game's 32 high, its line 5.5 under its top: here 372 to
                // 404, its words and buttons at 378), at the screen's right, on the reference's band (24 high, drawLate).
                constexpr float kBandTop = 372.0f, kBandFoot = 404.0f, kLineTop = 378.0f, kLine = 22.0f;
                const float middle = kTop + (kBandTop + kBandFoot) * 0.5f, down = kTop + 448.0f - (kTop + kBandFoot);
                const float lineTop = kTop + kLineTop;
                const float end = kRight - 8.0f;
                const bool page = texture == kButtonsPage;
                const float centring = middle - (lineTop + lineTop + kLine) * 0.5f - (page ? 1.0f : 0.0f);
                const bool fontWords = texture == 0x001340efc0000900ull && x1 - x0 > 40.0f && y1 - y0 <= 26.0f;
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = end + (vertices[i].x - end) * kHelpSize;
                    vertices[i].y = middle + (vertices[i].y + centring - middle) * kHelpSize + down;
                }
                // Each letter at the reference's size about its own middle (the line's words and Retour are one draw:
                // grown about the line's middle, Désactiver ran over the buttons before it).
                if (fontWords)
                {
                    constexpr float kAsReference = 17.0f / 16.0f;
                    for (size_t g = 0; g + 1 < count; g += 2)
                    {
                        const float mx = (vertices[g].x + vertices[g + 1].x) * 0.5f, my = (vertices[g].y + vertices[g + 1].y) * 0.5f;
                        for (size_t i = g; i < g + 2; ++i)
                            vertices[i].x = mx + (vertices[i].x - mx) * kAsReference, vertices[i].y = my + (vertices[i].y - my) * kAsReference;
                    }
                }
                // The help rule's offsets for a one-line band (32 high made 24: its middle 4 lower, and 1.3 x 8 / 28).
                const float high = kBandFoot - kBandTop, grown = std::clamp((high - 24.0f) / 28.0f, 0.0f, 1.0f);
                const float lower = (page ? 1.6f : fontWords ? 1.25f : texture == 0x001340efc0000900ull ? 0.5f : 0.8f) + (high - 24.0f) * 0.5f +
                                    1.3f * grown;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y += lower;
                aboutCentre();
                g_demoThis = true;
                return;
            }
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += 44.0f;
            aboutCentre();
            return;
        }
        // The World Competition's scrolling band (its rounds and arenas, a line at y 92 running right to left): each word at
        // its place across the whole screen (as its band, stretched), its letters brought in about its middle. Brought in
        // about the screen's middle while in it and left stretched as it crossed a side, a word jumped as it came in and
        // went out, and they ran at different speeds.
        if (scene == kTournament && textured && (texture >> 32) == 0x001340efull && y0 - kTop >= 86.0f && y1 - kTop <= 116.0f &&
            y1 - y0 <= 24.0f && x1 - x0 >= 30.0f)
        {
            const float middle = (x0 + x1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = middle + (vertices[i].x - middle) * across;
            return;
        }
        // A slider (the Overdrive setting): its line, its ends' words (OFF, MAX: the game centres them above its ends)
        // and its cursor. The words level with the line, OFF before its left end and MAX after its right end, by their
        // own width (any language); the cursor on the line. All then brought in about the centre, as the rest (the help
        // band's rule took the words and the cursor some frames, they jumped down and back).
        if (!textured && y1 - y0 <= 2.5f && x1 - x0 >= 200.0f && x1 - x0 <= 300.0f && (vertices[0].rgba >> 24) == 0x80u)
            g_sliderNow = {x0, x1, y0, y1, zBack};
        {
            const Shadow &slider = g_sliderNow.x1 > g_sliderNow.x0 ? g_sliderNow : g_sliderBefore;
            if (slider.x1 > slider.x0)
            {
                const float line = (slider.y0 + slider.y1) * 0.5f, cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
                constexpr float kGap = 8.0f;
                const bool atLeft = std::fabs(cx - slider.x0) <= 4.0f, atRight = std::fabs(cx - slider.x1) <= 4.0f;
                if (textured && (atLeft || atRight) && y1 - y0 >= 16.0f && y1 - y0 <= 24.0f && x1 - x0 <= 160.0f &&
                    y1 <= slider.y0 + 1.0f && y1 >= slider.y0 - 20.0f)
                {
                    const float dx = atLeft ? slider.x0 - kGap - x1 : slider.x1 + kGap - x0, dy = line - cy;
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x += dx, vertices[i].y += dy;
                    aboutCentre();
                    return;
                }
                if (!textured && x1 - x0 <= 20.0f && y1 - y0 <= 20.0f && std::fabs(cy - line) <= 3.0f && cx >= slider.x0 - 12.0f &&
                    cx <= slider.x1 + 12.0f)
                {
                    aboutCentre();
                    return;
                }
            }
        }
        // The start-up logos' picture (Sofdec and ADX, scene 0x1D): brought in about the centre as the rest of the 2D, and
        // 2% more (so brought in, the ADX box came out 498 by 487 at 2560 by 1440: wider than tall).
        constexpr uint64_t kLogosPicture = 0x00002ec280000150ull;
        if (scene == 0x1Du && textured && texture == kLogosPicture)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * across * (487.0f / 498.0f);
            return;
        }
        // The sun's flare (its glow, its glare and the lens's rings): the game places it by the sun through
        // the view's matrix (+0x448), which has the 3D's 16:9 width in it (the sky's matrix and it scale alike: 509.6 across,
        // 617.7 down): left where the game puts it, as the 3D's effects are (brought in about the centre as 2D when small,
        // left when large, it sat off the sun and jumped as its glow changed size). Each piece's size: the game narrows it by
        // its own 16:9 factor (0.8036, kGameNarrow), the rest of the way taken about its own middle (narrowed by 0.75 as the
        // rest of the 2D, the rings came out taller than wide).
        // Known by its depths (its glow at 13346759, its glare and rings at 13214612): its texture page is the arena's.
        constexpr uint32_t kFlareGlow = 13346759u, kFlareRings = 13214612u;
        // The arena select's preview draws the same flare at its own depths (its camera's: 4497768 and 4453236, the same 1.01
        // apart): the same rule there; the fight's is unchanged by it.
        constexpr uint32_t kPreviewGlow = 4497768u, kPreviewRings = 4453236u;
        const bool fightFlare = scene == kFight && (zBack == kFlareGlow || zBack == kFlareRings);
        const bool previewFlare = scene == kCharacterSelect && (zBack == kPreviewGlow || zBack == kPreviewRings) && meshes::arenaPreview();
        if ((fightFlare || previewFlare) && textured && zBack == zFront)
        {
            // The preview's pieces come at the 4:3 size (its rings 24 by 22, 67 by 61: round once brought in by 0.75): only
            // the fight's are narrowed by the game first.
            const float middle = (x0 + x1) * 0.5f, size = previewFlare ? across : across / std::pow(kGameNarrow, amount);
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = middle + (vertices[i].x - middle) * size;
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
        // A fight's won-rounds medals (by the bars, and on the result screen; the interface (bottom) page's copy) and their
        // counts, as a pair, one line: the first player's medal held at the screen's left side (8 pixels in), its count
        // just right of it; the second player's the same way round at the right side (its count just left of it). The
        // game narrows the medal for 16:9 (26 wide where it is 32): its width back, round on the screen like the bars'
        // markers. In a fight 40 lines higher (Appuyez sur START ran over them, the help band under the menu after a
        // fight hid them); on the page, in its bottom bar. The interface (bottom) setting's move (the first player's medal
        // from 27 across, 400 down in a fight, 412 on the page) given to all four. A count is the font's words against its
        // medal's inner side, from its top to 16 lines below it (each medal as last drawn: the counts come first).
        // The character select's handicap panel, all of it (its frame, its bar, its 100 %): narrowed as the rest, then
        // against its player's side of the screen (the left one's frame at the screen's left, the right one's at its
        // right), as the fights' bars. Told by its frame (drawn after the rest: as last seen, or this frame's).
        if (scene == kCharacterSelect)
        {
            const bool frame = textured && texture == kHandicapFrame && y1 - y0 >= 56.0f && y1 - y0 <= 72.0f;
            if (frame)
                g_handicapNow[(x0 + x1) * 0.5f < kCentreX ? 0 : 1] = {x0, x1, y0, y1};
            for (int side = 0; side < 2; ++side)
            {
                const Box &f = g_handicapNow[side].any() ? g_handicapNow[side] : g_handicapBefore[side];
                // Its own pieces (at its depth, 8.9 M, its 100 % nearer): not the effects round a fighter coming in (0.5 M).
                if (!f.any() || zFront < 8000000u || x0 < f.x0 - 2.0f || x1 > f.x1 + 2.0f || y0 < f.y0 - 2.0f || y1 > f.y1 + 2.0f)
                    continue;
                const float shift = side == 0 ? kLeft - (kCentreX + (f.x0 - kCentreX) * across)
                                              : kRight - (kCentreX + (f.x1 - kCentreX) * across);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * across + shift;
                // Its ∞ (no handicap: the font's two halves, one sprite each, 40 wide): at its place and size, the half drawn
                // second (over the first) its texels taken from past its outline on its inner side (9 % of its width): its
                // stroke, opaque, comes over the first half's outline there; no black line between them. The first half
                // as the game has it (both cut, the ∞ looked squeezed).
                if (textured && (texture >> 32) == 0x001340efull && count == 4u && x1 - x0 >= 34.0f && x1 - x0 <= 46.0f &&
                    y1 - y0 >= 18.0f && y1 - y0 <= 30.0f)
                {
                    constexpr float kInfinityOutline = 0.09f;
                    const float middle = (vertices[0].x + vertices[1].x + vertices[2].x + vertices[3].x) * 0.25f;
                    const bool firstInner = std::fabs(vertices[2].x - middle) < std::fabs(vertices[3].x - middle);
                    GsVertex &inner = vertices[firstInner ? 2 : 3], &outer = vertices[firstInner ? 3 : 2];
                    inner.s += (outer.s - inner.s) * kInfinityOutline;
                }
                return;
            }
        }
        // Modern: the title's copyright line (™&©1995..., the font, y 359 to 377, 15.70 M): down above the help band (its top
        // at 424), 4 lines over it; brought in as the 2D.
        if (modernUi() && scene == kTitleScreen && textured && texture == 0x001340efc0000900ull && zBack == 15699171u &&
            zFront == 15699171u && y0 - kTop >= 350.0f && y1 - kTop <= 385.0f)
        {
            const float down = kTop + 424.0f - 4.0f - y1;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += down;
            aboutCentre();
            return;
        }
        // Modern: the title's red namco logo (y 384, its own palette of the font's page, 15.70 M) under PRESS START: not
        // shown (drawn as a point). Its copyright line (y 359) shown.
        if (modernUi() && scene == kTitleScreen && textured && texture == 0x001340efe4000900ull && zBack == 15699171u &&
            zFront == 15699171u && y0 - kTop >= 350.0f && y1 - kTop <= 420.0f)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
            return;
        }
        // The title's PRESS START (the font's, 24 to 30 high, about the middle; its copyright lines 18 and 20): not shown
        // in the title's first second, while the screen fades in nor half a second after (after the intro, skipped by a press, it blinked over it as
        // the screen came up). Drawn as a point (see-through, it showed all the same: the font's drawing does not take the
        // vertices' alpha), the rules after it as before.
        // Modern: shown from the screen's start, under its fade (its colour brought down with it, below): part of the
        // screen; held only while a film still shows (the intro skipped: its last pictures).
        // (Also by its place: the R-AE's line is 20 high, y 324, above the copyright at 359: by its height alone it was
        // not held, and came over the intro film's last pictures.)
        if (scene == kTitleScreen && textured && (texture >> 32) == 0x001340efull &&
            ((y1 - y0 >= 24.0f && y1 - y0 <= 30.0f) || (y0 - kTop >= 300.0f && y0 - kTop <= 350.0f && x1 - x0 >= 150.0f)) &&
            std::fabs((x0 + x1) * 0.5f - kCentreX) <= 16.0f &&
            (modernUi() ? (g_film || (g_filmLast != 0u && g_frames <= g_filmLast + 1u))
                        : (g_frames < g_fadeSeen + 30u || g_frames < g_sceneSince + 60u || (g_filmLast != 0u && g_frames < g_filmLast + kAfterFilm))))
        {
            static uint64_t noted = ~0ull;
            if (noted != g_sceneSince)
                noted = g_sceneSince, log::printf("[sc3:title] frame %llu: PRESS START held (scene since %llu, fading until %llu)\n",
                                                   static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(g_sceneSince),
                                                   static_cast<unsigned long long>(g_fadeSeen));
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
        }
        const bool medal = textured && texture == kMedal && x1 - x0 >= 20.0f && x1 - x0 <= 32.0f && y1 - y0 >= 26.0f && y1 - y0 <= 40.0f;
        // The interface (bottom) page's bar (far behind, 1.3 M, around its medals), where the game puts it. Across, as at offset 0 whatever the interface (bottom) setting: its corners
        // at the screen's sides kept there, the rest brought in; then moved as its medals (the game's move, narrowed).
        // Left to the rules below, moved it lost a side's corners and its half was narrowed apart.
        {
            const bool p1 = g_medalRaw[0].any() && g_frames <= g_medalFrame[0] + 30u;
            const bool p2 = g_medalRaw[1].any() && g_frames <= g_medalFrame[1] + 30u;
            const Box &m = p1 ? g_medalRaw[0] : g_medalRaw[1];
            if (scene != kFight && !textured && zBack == kMedalPageBar && zFront == kMedalPageBar && (p1 || p2) &&
                y0 >= m.y0 - 16.0f && y0 <= m.y1 + 4.0f)
            {
                const float move = p1 ? m.x0 - (kLeft + 27.0f) : m.x0 - (kLeft + 587.0f);
                for (size_t i = 0; i < count; ++i)
                {
                    float x = vertices[i].x - move;
                    // Its ends' inner corners 8 in (some a hair more: 12, nothing else of it closer than 300).
                    if (x > kLeft + 12.0f && x < kRight - 12.0f)
                        x = kCentreX + (x - kCentreX) * across;
                    vertices[i].x = x + move * across;
                }
                return;
            }
        }
        if (medal)
        {
            const int side = x0 - kLeft < 320.0f ? 0 : 1;
            g_medalRaw[side] = {x0, x1, y0, y1};
            g_medalFrame[side] = g_frames;
        }
        const auto recent = [&](int side) { return g_medalRaw[side].any() && g_frames <= g_medalFrame[side] + 30u; };
        int countSide = -1;
        if (!medal && textured && (texture >> 32) == 0x001340efull && x1 - x0 <= 50.0f && y1 - y0 <= 30.0f)
        {
            if (recent(0) && std::fabs(x0 - g_medalRaw[0].x1) <= 4.0f && y0 - g_medalRaw[0].y0 >= 0.0f && y0 - g_medalRaw[0].y0 <= 16.0f)
                countSide = 0;
            else if (recent(1) && std::fabs(x1 + 1.0f - g_medalRaw[1].x0) <= 4.0f && y0 - g_medalRaw[1].y0 >= 0.0f &&
                     y0 - g_medalRaw[1].y0 <= 16.0f)
                countSide = 1;
        }
        if (medal || countSide >= 0)
        {
            constexpr float kGap = 2.0f;
            g_medalThis = true;
            // Their middle on a one-line help band's (24 high at the screen's foot: 12 above it), in a fight as on the page
            // (the page's copy is 12 lower than a fight's), the medal 18 high in it (3 from its edges), its count with it.
            constexpr float kBandMiddle = 12.0f, kMedalHigh = 18.0f;
            const float raise = (scene == kFight ? -kMedalPageLower : 0.0f) - 8.0f;
            const float moveX = recent(0) ? (g_medalRaw[0].x0 - (kLeft + 27.0f)) * across : 0.0f;
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
            if (medal)
            {
                const int side = x0 - kLeft < 320.0f ? 0 : 1;
                const float scale = kMedalHigh / ((y1 - y0) * square);
                const float w = (x1 - x0) / kGameNarrow * across * scale, h = kMedalHigh;
                g_medalScale = scale;
                // From the screen's side as far as from its foot by default, seen alike: across in its own width's
                // measure (w for h).
                const float kIn = std::max(kBandMiddle - h * 0.5f, 0.0f) * (w / h);
                const float left = side == 0 ? kLeft + kIn + moveX : kRight - kIn + moveX - w, top = cy - raise - h * 0.5f;
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = left + (vertices[i].x - x0) / (x1 - x0) * w;
                    vertices[i].y = top + (vertices[i].y - y0) / (y1 - y0) * h;
                }
                g_medalShown[side] = {left, left + w, top, top + h};
                return;
            }
            // Its count: narrowed about its middle as the 2D's words and shrunk as its medal, then against it (as last
            // drawn), on its middle.
            const Box &m = g_medalShown[countSide];
            const float k = g_medalScale;
            const float w = (x1 - x0) * across * k;
            const float left = !m.any() ? cx - w * 0.5f : countSide == 0 ? m.x1 + kGap * k : m.x0 - kGap * k - w;
            // Its figures' ink 2.5 lines above its cell's middle: put on the medal's middle by their ink.
            constexpr float kInkHigh = 2.5f;
            const float down = (m.any() ? (m.y0 + m.y1) * 0.5f - cy : -raise) + kInkHigh * k;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = left + (vertices[i].x - x0) * across * k;
                vertices[i].y = cy + (vertices[i].y - cy) * k + down;
            }
            return;
        }
        // Modern: the slow motion's RALENTI (the font's words at the top right, x 460 to 600, y 80): narrowed as the rest,
        // held at the screen's right side (its margin the game's, 40, narrowed) instead of brought in towards the middle.
        // Only it: its right end at the game's margin (600), not the pause's move list (its rows' badges, at 16.15 M and
        // nearer) nor the result screen's PV (x 444 to 473, y 108).
        if (modernUi() && scene == kFight && textured && texture == 0x001340efc0000900ull && zBack < kListDepth &&
            x1 - kLeft >= 590.0f && x1 - kLeft <= 610.0f && x1 - x0 >= 40.0f && x1 - x0 <= 360.0f &&
            y0 - kTop >= 70.0f && y0 - kTop <= 90.0f && y1 - y0 <= 32.0f)
        {
            const float right = kRight - 40.0f * across;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = right - (x1 - vertices[i].x) * across;
            // Its letters spaced by their ink, not their cells (the I, thin, sat far from the T): each letter's ink found
            // in its cell (the font's columns with ink, below, by the font's rows of capitals), the gaps between letters
            // brought to the word's usual one, its right end held; a space between words kept. The draw list (SC3_2D_DUMP) lists
            // each letter.
            struct InkRow { int top; int runs[23][2]; };
            static constexpr InkRow kInk[] = {
{440, {{16, 36}, {70, 83}, {118, 132}, {168, 182}}},
{462, {{2, 22}, {25, 42}, {46, 65}, {68, 87}, {91, 108}, {114, 130}, {134, 154}, {156, 175}, {184, 192}, {202, 217}, {223, 242}, {246, 262}, {266, 287}, {288, 308}, {310, 330}, {334, 350}, {354, 374}, {377, 395}, {400, 416}, {421, 439}, {443, 462}, {465, 484}, {486, 506}}},
{488, {{2, 22}, {25, 44}, {48, 65}, {68, 89}, {95, 106}, {113, 130}, {135, 152}, {158, 175}, {180, 197}, {202, 218}, {225, 240}, {246, 263}, {268, 284}, {290, 306}, {317, 324}, {335, 349}, {361, 367}, {384, 392}, {402, 411}, {428, 434}, {450, 457}, {474, 481}, {486, 506}}},
{514, {{6, 19}, {30, 44}, {46, 60}, {68, 110}, {112, 132}, {135, 154}, {156, 176}, {178, 198}, {200, 220}, {222, 242}, {244, 264}, {266, 286}, {288, 308}, {310, 330}, {334, 352}, {354, 372}, {376, 394}, {400, 418}, {423, 437}, {444, 460}, {464, 484}, {486, 506}}},
{540, {{2, 22}, {24, 44}, {48, 66}, {68, 86}, {90, 108}, {114, 132}, {137, 151}, {159, 174}, {180, 195}, {202, 218}, {225, 239}, {249, 260}, {268, 284}, {291, 306}, {316, 324}, {335, 347}, {357, 372}, {382, 390}, {399, 418}, {422, 437}, {445, 459}, {467, 482}, {489, 504}}}
            };
            struct Glyph { size_t first; float x0, x1, inkL, inkR; };
            std::vector<Glyph> glyphs;
            if (count % 2u == 0u)
                for (size_t i = 0; i + 1u < count; i += 2u)
                {
                    const GsVertex &p = vertices[i], &q = vertices[i + 1u];
                    const float gx0 = std::min(p.x, q.x), gx1 = std::max(p.x, q.x);
                    // The sprite's texture coordinates (Q left 0 by a sprite: taken as 1, as the renderer does).
                    const float pq = p.q != 0.0f ? p.q : 1.0f, qq = q.q != 0.0f ? q.q : 1.0f;
                    const float u0 = std::min(p.s / pq, q.s / qq) * 512.0f, u1 = std::max(p.s / pq, q.s / qq) * 512.0f;
                    const float row = (p.t / pq + q.t / qq) * 0.5f * 1024.0f; // the font's rows in its 1024-line page
                    float a = u1, b = u0;
                    for (const InkRow &r : kInk)
                        if (row >= static_cast<float>(r.top) && row < static_cast<float>(r.top + 20))
                            for (const auto &run : r.runs)
                                if (run[1] > run[0] && static_cast<float>(run[1]) > u0 && static_cast<float>(run[0]) < u1)
                                    a = std::min(a, std::max(u0, static_cast<float>(run[0]))), b = std::max(b, std::min(u1, static_cast<float>(run[1])));
                    if (b <= a || u1 <= u0)
                        a = u0, b = u1;
                    const float scale = (gx1 - gx0) / (u1 - u0);
                    glyphs.push_back({i, gx0, gx1, gx0 + (a - u0) * scale, gx0 + (b - u0) * scale});
                }
            if (glyphs.size() >= 2u)
            {
                std::sort(glyphs.begin(), glyphs.end(), [](const Glyph &l, const Glyph &r) { return l.x0 < r.x0; });
                // The gaps between the letters' ink, each brought to the word's usual one (the median); a gap far
                // larger (a space between two words, a cell or more) kept as it is.
                std::vector<float> gaps;
                for (size_t k = 0; k + 1u < glyphs.size(); ++k)
                    gaps.push_back(glyphs[k + 1u].inkL - glyphs[k].inkR);
                std::vector<float> sorted = gaps;
                std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
                const float usual = std::max(sorted[sorted.size() / 2], 0.0f);
                float shift = 0.0f;
                for (size_t k = glyphs.size() - 1u; k-- > 0u;)
                {
                    const float gap = gaps[k];
                    if (gap > usual && gap < usual * 2.5f + 4.0f)
                        shift += gap - usual;
                    vertices[glyphs[k].first].x += shift, vertices[glyphs[k].first + 1u].x += shift;
                }
                if (dumping2d())
                    for (const Glyph &g : glyphs)
                    {
                        const GsVertex &p = vertices[g.first], &q = vertices[g.first + 1u];
                        log::printf("[sc3:2ddump]   letter x %.1f..%.1f ink %.1f..%.1f u %.2f..%.2f t %.4f..%.4f q %.3f %.3f (usual gap %.2f)\n",
                                     g.x0 - kLeft, g.x1 - kLeft, g.inkL - kLeft, g.inkR - kLeft, p.s, q.s, p.t, q.t, p.q, q.q, usual);
                    }
            }
            // As high from the screen's top as its ink is from the right side (the band above it gone, it sat low).
            float inkRight = vertices[0].x;
            for (const Glyph &g : glyphs)
                inkRight = std::max(inkRight, g.inkR);
            if (glyphs.empty())
                for (size_t i = 0; i < count; ++i)
                    inkRight = std::max(inkRight, vertices[i].x);
            const float pixel = (twoD::screenWide() ? 16.0f / 9.0f : 4.0f / 3.0f) / (640.0f / 448.0f);
            const float top = kTop + (kRight - inkRight) * pixel - 2.0f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += top - y0;
            return;
        }
        // Modern: the title's APPUYEZ SUR LA TOUCHE START (the font, centred, y 324) and the demo's words (DEMONSTRATION,
        // APPUYEZ SUR LA TOUCHE START: centred, y 390, no help band): placed as the words on a one-line help band at the
        // screen's foot (as under the victory pose: the reference's line, 0.6 across about the middle). The title's on
        // the reference's band (drawn behind, drawLate); the demo's with no band.
        {
            const bool centred = std::fabs((x0 + x1) * 0.5f - kCentreX) <= 12.0f && x1 - x0 >= 150.0f && y1 - y0 <= 26.0f;
            const bool title = scene == kTitleScreen && y0 - kTop >= 300.0f && y0 - kTop <= 350.0f;
            const bool demo = scene == kFight && y0 - kTop >= 380.0f && y0 - kTop < 400.0f && g_helpNow.y1 <= g_helpNow.y0 &&
                              g_helpBefore.y1 <= g_helpBefore.y0;
            if (modernUi() && textured && texture == 0x001340efc0000900ull && zBack == 15516832u && zFront == 15516832u && centred &&
                (title || demo))
            {
                constexpr float kAcross = 0.6f * 17.0f / 16.0f, kDown = 17.0f / 20.0f, kMiddle = 436.75f;
                const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
                // Held as a point (the title's fade, above): left so, no band.
                const bool held = vertices[0].x == vertices[count - 1].x && vertices[0].y == vertices[count - 1].y;
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = kCentreX + (vertices[i].x - mx) * kAcross;
                    vertices[i].y = kTop + kMiddle + (vertices[i].y - my) * kDown;
                }
                if (title && !held)
                    g_pressThis = true;
                // START pressed (startPressed): the title's words go with their band at once (the game blinks them on a
                // while, the band already gone): drawn as a point for the rest of this title screen (their blink's off
                // frames end g_pressWait: kept by the screen's start).
                static uint64_t pressedOn = ~0ull;
                if (title && g_pressWait)
                    pressedOn = g_sceneSince;
                if (title && !held)
                    g_titleBandSeen = g_frames;
                // Under the screen's fade as the picture (drawn late, over its band, the display's fade left them out:
                // they showed at once over the black): their colour brought down with it (the font's drawing does not
                // take the vertices' alpha), their band's alpha too (drawLate).
                if (title && g_screenShown < 1.0f)
                {
                    const float keep = g_screenShown;
                    for (size_t i = 0; i < count; ++i)
                    {
                        uint32_t c = vertices[i].rgba;
                        const uint32_t r = static_cast<uint32_t>((c & 0xFFu) * keep), g = static_cast<uint32_t>(((c >> 8) & 0xFFu) * keep),
                                       b = static_cast<uint32_t>(((c >> 16) & 0xFFu) * keep);
                        vertices[i].rgba = (c & 0xFF000000u) | (b << 16) | (g << 8) | r;
                    }
                }
                if (title && pressedOn == g_sceneSince)
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                return;
            }
        }
        // Modern: the font's words at a fight screen's foot with no help band (APPUYEZ SUR LA TOUCHE START POUR PASSER
        // under the victory pose and on the Chronicles' fight result, x 46 to 594, y 410 to 420): as on the slow motion's
        // band, the reference's line (the font's 20 lines shown 17 high, 0.6 across about the middle as the band's words),
        // on the reference's band at the screen's foot (drawn behind them, drawLate). Not the pause's move list (its
        // foot's words, 16.15 M).
        if (modernUi() && scene == kFight && textured && texture == 0x001340efc0000900ull && zBack < kListDepth &&
            g_helpNow.y1 <= g_helpNow.y0 && g_helpBefore.y1 <= g_helpBefore.y0 && x1 - x0 >= 300.0f &&
            y0 - kTop >= 400.0f && y0 - kTop <= 425.0f && y1 - y0 <= 26.0f)
        {
            constexpr float kAcross = 0.6f * 17.0f / 16.0f, kDown = 17.0f / 20.0f, kMiddle = 436.75f;
            const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
            {
                vertices[i].x = kCentreX + (vertices[i].x - mx) * kAcross;
                vertices[i].y = kTop + kMiddle + (vertices[i].y - my) * kDown;
            }
            g_pressThis = true;
            return;
        }
        // Modern: a Chronicle fight's sides, each one's emblem, level and name (the emblems at 7.5 M, 33 x 40 at x 19 and 587,
        // y 392; the font's words at 15.5 M beside them, y 392 and 416, the right one's against its emblem): each block
        // 18 lines high in its screen's bottom corner, within the help band's height, as far from the side as from the foot (seen alike), drawn over the
        // help band (late, as the medals). Told by its emblem (as last seen), during the pause as in the fight (the help
        // band's words, at the foot too, not beside an emblem). Not the fight result's stats (its stats diamond).
        if (modernUi() && scene == kFight && textured && !g_diamondNow.any() && !g_diamondBefore.any())
        {
            const bool emblem = (texture >> 32) == 0x00001fafull && zBack == 7505545u && zFront == 7505545u && y1 - y0 >= 30.0f &&
                                y1 - y0 <= 50.0f && x1 - x0 <= 40.0f && y0 - kTop >= 380.0f;
            if (emblem)
            {
                const int side = (x0 + x1) * 0.5f < kCentreX ? 0 : 1;
                g_sideEmblemNow[side] = {x0, x1, y0, y1};
                g_sideEmblemFrame[side] = g_frames;
            }
            int side = emblem ? ((x0 + x1) * 0.5f < kCentreX ? 0 : 1) : -1;
            if (!emblem && texture == 0x001340efc0000900ull && zBack == 15516832u && zFront == 15516832u && y1 - y0 <= 26.0f)
                for (int s = 0; s < 2 && side < 0; ++s)
                {
                    const Box &e = g_sideEmblemNow[s];
                    if (!e.any() || g_frames > g_sideEmblemFrame[s] + 2u || y0 < e.y0 - 4.0f || y1 > e.y0 + 52.0f)
                        continue;
                    if ((s == 0 && x0 >= e.x1 - 2.0f && x0 <= e.x1 + 20.0f) || (s == 1 && x1 <= e.x0 + 2.0f && x1 >= e.x0 - 20.0f))
                        side = s;
                }
            if (side >= 0)
            {
                const Box &e = g_sideEmblemNow[side];
                // 18 high (its 48 lines), its middle on a one-line help band's (12 above the foot), as the medals.
                constexpr float kScale = 18.0f / 48.0f, kFootMargin = 12.0f - 9.0f;
                // The block's corner: its emblem's outer side, its foot (the name's, 48 below the emblem's top).
                const float cornerX = kCentreX + ((side == 0 ? e.x0 : e.x1) - kCentreX) * across, cornerY = e.y0 + 48.0f;
                const float toX = side == 0 ? kLeft + kFootMargin * kGameNarrow : kRight - kFootMargin * kGameNarrow;
                const float toY = kTop + 448.0f - kFootMargin;
                for (size_t i = 0; i < count; ++i)
                {
                    const float x = kCentreX + (vertices[i].x - kCentreX) * across;
                    vertices[i].x = toX + (x - cornerX) * kScale;
                    vertices[i].y = toY + (vertices[i].y - cornerY) * kScale;
                }
                g_medalThis = true; // drawn late, over the help band
                return;
            }
        }
        // Modern: the fight's slow-motion band at the screen's top (flat black, 30 high from its top edge) not drawn: only
        // its band at the foot (its words) left.
        if (modernUi() && scene == kFight && !textured && fullWidth && y0 - kTop <= 0.5f && y1 - y0 >= 20.0f && y1 - y0 <= 40.0f)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
            return;
        }

        // The help band at the foot of a screen (a flat band across the screen, near its bottom: its strips joined), and
        // everything on it (the description on one or two lines, the buttons, Confirmer, Retour): the band put on the
        // screen's bottom edge, its words and buttons a fifth smaller about the band's middle, each side held at its end
        // of the line (a line across the middle at the middle), then brought in like the rest of the 2D.
        // Not the interface (bottom) page's panel (the copy of a fight's bottom bar, far behind at 1.3 M): moved up a line or
        // two by the setting, it came within the band's reach, taken for a help band with its counts and medals.
        // Also the Advanced VS menu's (scene 0x15: drawn far behind, at 0.15 M, black see-through, 26 high a line: it was
        // left as the game drew it, its words with it).
        constexpr uint32_t kAdvancedVersus = 0x15u;
        const bool bandPiece = !textured && fullWidth && y0 - kTop >= 360.0f && y1 - kTop <= 448.5f && y1 - y0 <= 80.0f &&
                               (zFront >= 2000000u || (scene == kAdvancedVersus && (vertices[0].rgba & 0x00FFFFFFu) == 0u));
        // Modern: a help band coming up from under the screen's foot (the game slides it in, a few frames, between two pages:
        // its pieces and what is on it past the foot): not drawn (taken for no band, they rose from the bottom), the band
        // shown once in its place. Flat across the screen, or the help's words and buttons, crossing the foot.
        if (modernUi() && y0 - kTop >= 360.0f && y0 - kTop < 448.0f && y1 - kTop > 449.0f && y1 - y0 <= 80.0f &&
            ((!textured && fullWidth && zFront >= 2000000u) ||
             (textured && y1 - y0 <= 26.0f && ((texture >> 32) == 0x000020dfull || texture == kButtonsPage || texture == 0x001341d718000180ull))))
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
            return;
        }
        if (bandPiece)
        {
            g_helpNow.y0 = std::min(g_helpNow.y0, y0);
            g_helpNow.y1 = std::max(g_helpNow.y1, y1);
            g_helpNow.z = std::min(g_helpNow.z, zBack);
        }
        const Help &help = g_helpBefore.y1 > g_helpBefore.y0 ? g_helpBefore
                           : g_helpNow.y1 > g_helpNow.y0 ? g_helpNow
                           : g_frames <= g_helpLastFrame + 30u ? g_helpLast : g_helpNow;
        // A screen's first 2 frames: its help band and its words not drawn (placed from what was seen of them so far,
        // they jumped up 8 lines and back on the character select's opening).
        const bool helpSettling = g_frames <= g_sceneSince + 2u;
        // Modern, every help band as the reference (the mode select's, on one line): its lines counted (the tops of its
        // words and buttons, 22 apart), the band 24 high for one line and 16 more for each other (the words' spacing,
        // shrunk), its foot on the screen's; what is on it moved with its middle.
        const auto helpLines = [&]() {
            const std::vector<HelpItem> &items = g_helpItemsBefore.empty() ? g_helpItemsNow : g_helpItemsBefore;
            float low = 1e9f, high = -1e9f;
            for (const HelpItem &h : items)
                if (h.textured && h.y1 - h.y0 >= 18.0f && (h.y1 - h.y0 <= 26.0f || h.count >= 8u))
                    low = std::min(low, h.y0), high = std::max(high, h.y0);
            return high < low ? 0 : std::clamp(1 + static_cast<int>(std::lround((high - low) / 22.0f)), 1, 3);
        };
        // Its height from the game's (24 for a line, 52 for two: 40 wanted), along the way as the game grows or shrinks
        // it (counted by lines, the band and its words jumped for a few frames going from one line to two).
        const int lines = modernUi() ? helpLines() : 0;
        const float bandHigh = help.y1 - help.y0;
        // Modern: no growing along the way (the band rose from the screen's foot over a few frames when it went from one
        // line to two): at one height or the other at once (two lines past 32 of the game's).
        const float grown = modernUi() ? (bandHigh > 32.0f ? 1.0f : 0.0f) : std::clamp((bandHigh - 24.0f) / 28.0f, 0.0f, 1.0f);
        // The reference's heights: a line 24 (the game's 24 to 32: the fight's pause draws its one line 32 high), two 40
        // (the game's 52), between along the way.
        const auto wantedHigh = [](float high) {
            if (modernUi())
                return high <= 24.0f ? high : high <= 32.0f ? 24.0f : 40.0f;
            return high <= 24.0f ? high : high <= 32.0f ? 24.0f : high >= 52.0f ? 40.0f : 24.0f + (high - 32.0f) * (16.0f / 20.0f);
        };
        const float bandWanted = wantedHigh(bandHigh);
        if (help.y1 > help.y0)
        {
            const float bandFoot = kTop + 448.0f;
            const float down = bandFoot - help.y1;
            // Modern: a band's first frame (none the frame before, nor the same one two frames before: the screens that draw
            // their 2D every other frame): placed from its pieces drawn so far, its top half alone, it came out one line
            // high, then grew: not drawn that frame (its words neither: bandChanging), shown the next at its height.
            const bool bandFirst = modernUi() && g_helpBefore.y1 <= g_helpBefore.y0 &&
                                   !(g_frames <= g_helpLastFrame + 2u && std::fabs(g_helpLast.y0 - g_helpNow.y0) < 2.0f);
            if (bandPiece && (helpSettling || bandFirst))
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                return;
            }
            if (bandPiece)
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y += down;
                // Modern: the reference's height and its black (alpha 0x55: the two-line bands were nearly opaque).
                // By the band drawn this frame (its pieces so far: the top half comes first; the foot, the last frame's),
                // whatever the last frame's height (the frame it grew to two lines, it reached 45 lines high).
                // With words or not (the fight's slow-motion band: 30 high bare, 24 under its words, it jumped).
                if (modernUi() && bandHigh > 0.0f)
                {
                    const float foot = bandFoot, gameFoot = std::max(g_helpNow.y1, help.y1);
                    const float high = gameFoot - std::min(g_helpNow.y0, y0);
                    const float scale = high > 0.0f ? wantedHigh(high) / high : 1.0f;
                    for (size_t i = 0; i < count; ++i)
                    {
                        vertices[i].y = foot - (foot - vertices[i].y) * scale;
                        // Black (the shop's band is navy: the reference's is black).
                        vertices[i].rgba = static_cast<uint32_t>(0x55 * bandShown()) << 24;
                    }
                }
                return;
            }
            // Not what passes behind the band (a fight's sparks and dust near the screen's foot, under the slow motion's
            // bars: taken for its words, they moved the line about).
            // Outside a fight, a word or button drawn behind its band is still the band's (the character creation draws its
            // band in front of them: left where they were, they sat high on it once it was put at the screen's foot).
            // Not the move list's frame (its foot's ornaments, y 426, on the band's line: taken for its words, some frames
            // they left the frame, shrunk and raised).
            constexpr uint64_t kListFrame = 0x00001faf20001200ull;
            const bool listFrame = scene == kFight && textured && texture == kListFrame && zBack >= kListDepth && zFront < kPauseDepthEnd;
            // Modern: a word or button just above the band (its new line, drawn a frame before the band grows to two
            // lines) not drawn that frame (placed as the rest of the 2D, it jumped up). In a fight, only the pause menus'
            // (the options' words at 16.15 to 16.5 M, not the fight's own 2D).
            // Not the character creation's list in its font (its last row, Chaussures and its part, at y 390 just above
            // the band: hidden for good, the row came out empty).
            const bool helpTexture = (texture >> 32) == 0x000020dfull || texture == kButtonsPage ||
                                     ((texture >> 32) == 0x001340efull && scene != kCreation);
            // Not the mode menu's description lines (in its box, its third line just above the band: hidden 3 frames, the
            // block was centred on its two lines, then jumped up when the third showed: the jump of Options, 08/12).
            const Help &descBox = g_descBoxBefore.y1 > g_descBoxBefore.y0 ? g_descBoxBefore : g_descBoxNow;
            const bool inDescBox = scene == kModeMenu && descBox.y1 > descBox.y0 && x0 >= g_descBoxX0 && x1 <= g_descBoxX1 &&
                                   y0 >= descBox.y0 + 10.0f && y1 <= descBox.y1 - 2.0f;
            if (modernUi() && helpTexture && !inDescBox && (scene != kFight || (zBack >= kListDepth && zFront < kPauseDepthEnd)) && !listFrame && !fullWidth && textured && y0 < help.y0 - 6.0f &&
                y0 >= help.y0 - 30.0f && y0 - kTop >= 370.0f && x1 - x0 < 600.0f && y1 - y0 <= 26.0f)
            {
                // Only for a few frames (the band's new line, until the band grows): words that stay there (Solo's
                // description, its last line at y 376 in the book, just above a one-line band) are the screen's own: drawn
                // (hidden for good, only their black shadow showed, detached).
                struct Above
                {
                    float x0, y0;
                    uint64_t first, last;
                };
                static std::vector<Above> above;
                above.erase(std::remove_if(above.begin(), above.end(), [&](const Above &a) { return g_frames > a.last + 2u; }), above.end());
                Above *seen = nullptr;
                for (Above &a : above)
                    if (std::fabs(a.x0 - x0) < 4.0f && std::fabs(a.y0 - y0) < 4.0f)
                        seen = &a;
                if (!seen)
                {
                    above.push_back({x0, y0, g_frames, g_frames});
                    seen = &above.back();
                }
                seen->last = g_frames;
                if (g_frames <= seen->first + 3u)
                {
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                    return;
                }
            }
            if (!listFrame && !fullWidth && y0 >= help.y0 - 6.0f && y0 <= help.y1 && x1 - x0 < 600.0f && (zBack >= help.z || (textured && scene != kFight && y1 - y0 <= 26.0f)))
            {
                const float middle = (help.y0 + help.y1) * 0.5f;
                g_helpItemsNow.push_back({x0, x1, y0, y1, textured, count, textured && texture == kButtonsPage});
                // Modern: not drawn while the band changes height (one line to two: the game draws the new lines a frame
                // before it grows its band, then the lines were placed from the last frame's: they jumped up for 2 or 3
                // frames). A word above the band (its new line), the band now not the last frame's, or just changed.
                const bool bandChanging =
                    modernUi() && (g_frames <= g_helpChanged + 1u || (g_helpItemsBefore.empty() && g_frames > g_helpItemsSeen + 3u) ||
                                   (g_helpNow.y1 > g_helpNow.y0 && g_helpBefore.y1 > g_helpBefore.y0 &&
                                    (std::fabs(g_helpNow.y0 - g_helpBefore.y0) > 0.5f || std::fabs(g_helpNow.y1 - g_helpBefore.y1) > 0.5f)));
                if (helpSettling || bandChanging)
                {
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                    return;
                }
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
                // A long line (near both sides) starting where a line above or below starts, one that does not reach the right
                // side: on the left with it (an option's description under the menu's line), not taken for a line across.
                bool underLeft = false;
                for (const std::vector<HelpItem> *list : {&g_helpItemsBefore, &g_helpItemsNow})
                    for (const HelpItem &h : *list)
                        if (h.textured && std::min(h.y1, y1) - std::max(h.y0, y0) < 6.0f && std::fabs(h.x0 - x0) < 3.0f && h.x1 < kRight - kReach)
                            underLeft = true;
                const float end = underLeft && x0 <= kLeft + kReach ? kLeft + 8.0f
                                  : x0 <= kLeft + kReach && x1 >= kRight - kReach ? kCentreX // a line across (Appuyez sur START)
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
                // With buttons on the band, by the buttons' tops alone: a line's words start a line or two higher when they
                // have a capital's accent (CHOISIR ARÈNE, at the arena select's left: the whole band went down a pixel or
                // two each time it came and went).
                bool buttons = false;
                for (const HelpItem &h : items)
                    buttons = buttons || h.button;
                // The last line by all of them (its words, buttons or not: an option's second line under one with Retour).
                bool first = true;
                for (const HelpItem &h : items)
                    if (h.textured && h.y1 - h.y0 >= 18.0f && (h.y1 - h.y0 <= 26.0f || h.count >= 8u))
                    {
                        if (!buttons || h.button)
                            top = first ? h.y0 : std::min(top, h.y0), first = false;
                        last = std::max(last, h.y0);
                    }
                // Modern: a line of words with no buttons above the buttons' line (the gallery: its description, then
                // Confirmer and Retour under it): the block from that line (by the buttons alone, the two lines sat 8
                // lines high on their band).
                if (modernUi() && buttons)
                    for (const HelpItem &h : items)
                        if (h.textured && !h.button && h.y1 - h.y0 >= 18.0f && (h.y1 - h.y0 <= 26.0f || h.count >= 8u) && h.y0 < top - 11.0f)
                            top = h.y0;
                const float foot = last + kLine;
                const float centring = middle - (top + foot) * 0.5f - (texture == kButtonsPage ? 1.0f : 0.0f);
                // Modern: the line held against the right side keeps its buttons and its first words where they were when
                // only its last word changes (Retour, then Annuler: the game sets the line against the right side again,
                // all of it moved 8 to the left): moved back, the longer word running further right. By its words' start
                // (the first of the line's words drawn, before its buttons), held while the screen lasts; a line much
                // further left or right (another line) taken as it comes, and none past the screen's right side.
                float keep = 0.0f;
                if (modernUi() && textured && end == kRight - 8.0f && x0 - kLeft >= 200.0f)
                {
                    static float anchor = 0.0f, shift = 0.0f;
                    static uint64_t anchorScreen = ~0ull, shiftFrame = ~0ull;
                    if (shiftFrame != g_frames && texture != kButtonsPage && texture != 0x001341d718000180ull && x1 - kLeft >= 600.0f)
                    {
                        shiftFrame = g_frames, shift = 0.0f;
                        const float delta = anchor - x0;
                        if (anchorScreen == g_sceneSince && std::fabs(delta) <= 40.0f && x1 + delta <= kRight - 1.0f)
                            shift = delta;
                        else
                            anchor = x0, anchorScreen = g_sceneSince;
                    }
                    if (shiftFrame == g_frames)
                        keep = shift;
                }
                for (size_t i = 0; i < count; ++i)
                {
                    if (textured)
                    {
                        vertices[i].x = end + (vertices[i].x + keep - end) * kHelpSize;
                        vertices[i].y = middle + (vertices[i].y + centring - middle) * kHelpSize;
                    }
                    vertices[i].y += down;
                }
                // Modern: each on the band's middle, as seen (measured at 2560 x 1440: the words' capitals 2.5 pixels
                // high, the buttons 5, the d-pad 1.5), in the frame's lines. A button or d-pad on its own line's words (the
                // buttons' lines 22 apart, the words' 20: shrunk, 1.6 more a line). With the band's middle (its height
                // made the reference's).
                if (modernUi() && textured)
                {
                    // Words in the font (APPUYEZ SUR LA TOUCHE START POUR PASSER, under the slow motion): the reference's
                    // line height (17 lines, theirs 16; by their capitals they came out far too large: all capitals, wide
                    // apart, against the reference's mostly small letters), about their middle, then on the band's middle.
                    const bool fontWords = texture == 0x001340efc0000900ull && x1 - x0 > 40.0f && y1 - y0 <= 26.0f;
                    if (fontWords)
                    {
                        constexpr float kAsReference = 17.0f / 16.0f;
                        float l = vertices[0].x, r = l, t = vertices[0].y, b = t;
                        for (size_t i = 1; i < count; ++i)
                            l = std::min(l, vertices[i].x), r = std::max(r, vertices[i].x), t = std::min(t, vertices[i].y), b = std::max(b, vertices[i].y);
                        const float mx = (l + r) * 0.5f, my = (t + b) * 0.5f;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = mx + (vertices[i].x - mx) * kAsReference, vertices[i].y = my + (vertices[i].y - my) * kAsReference;
                        // Its band gone (the victory pose after the slow motion, the last band still used for 30 frames):
                        // the reference's band drawn behind them (as under the victory pose, drawKeyed).
                        if (scene == kFight && g_helpNow.y1 <= g_helpNow.y0 && g_helpBefore.y1 <= g_helpBefore.y0)
                            g_pressThis = true;
                    }
                    const bool icon = !fontWords && (texture == kButtonsPage || texture == 0x001340efc0000900ull);
                    float lower = texture == kButtonsPage ? 1.6f : fontWords ? 1.25f : texture == 0x001340efc0000900ull ? 0.5f : 0.8f;
                    // The buttons' words too (Confirmer, Retour: right of the first button, on the buttons' lines 22 apart).
                    float buttonsLeft = 1e9f;
                    for (const HelpItem &h : items)
                        if (h.button)
                            buttonsLeft = std::min(buttonsLeft, h.x0);
                    if (icon || (buttons && x0 >= buttonsLeft - 2.0f))
                        lower -= 1.6f * static_cast<float>(std::max(0L, std::lround((y0 - top) / kLine)));
                    if (lines > 0 && bandHigh > 0.0f)
                        lower += (bandHigh - bandWanted) * 0.5f;
                    // Two lines: the block came 1.3 lines higher than the reference's line on its band (measured).
                    if (lines > 0)
                        lower += 1.3f * grown;
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].y += lower;
                }
                // The gallery's band: its words and buttons come from the game unnarrowed (its own 16:9 factor is on the
                // screen's other 2D only): brought in the whole way, as on every other screen (they were a third too wide).
                const float bandAcross = std::pow(0.75f, amount);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * (scene == kGallery ? bandAcross : across);
                // Modern: with its band's quick fade in.
                if (const float shown = bandShown(); shown < 1.0f && textured)
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].rgba = dimmed(vertices[i].rgba, shown);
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
        // The Chronicles' panels (the dialogue's box, a unit's box, their name plate, the round frame and its portrait or
        // emblem), the game laying them out for 16:9: as it laid them, across the screen (brought in, the box left a wide
        // empty space at its left, the portrait an upright oval). Their lines of words in place, their letters brought in
        // (as the 2D's: the game does not narrow its letters) from the line's start, or its middle on the name plate.
        // A unit's panel narrowed from its frame's right side (as the game laid it out).
        const auto unitAnchor = [&] {
            const Box &frame = g_frameBefore.any() ? g_frameBefore : g_frameNow;
            const Box &panel = g_panelNow.any() ? g_panelNow : g_panelBefore;
            return frame.any() ? frame.x1 : panel.x0;
        };
        if (scene == kChronicleMap && textured && (texture == kPanelBox || texture == kPanelPlate || texture == kPanelFrame))
        {
            Box &box = texture == kPanelBox ? g_panelNow : texture == kPanelPlate ? g_plateNow : g_frameNow;
            box.x0 = std::min(box.x0, x0), box.x1 = std::max(box.x1, x1), box.y0 = std::min(box.y0, y0), box.y1 = std::max(box.y1, y1);
            // A box running out of the screen at a side: to that side; the dialogue's (out at the left) narrower there, its
            // name plate shorter at its left.
            const Box &panelBox = g_panelNow.any() ? g_panelNow : g_panelBefore;
            const bool dialogue = texture == kPanelBox && x0 < kLeft;
            const bool plateOfDialogue = texture == kPanelPlate && panelBox.any() && panelBox.x0 < kLeft;
            if (texture == kPanelFrame)
            {
                const Box &frame = g_frameBefore.any() ? g_frameBefore : g_frameNow;
                const float middle = (frame.x0 + frame.x1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * kFrameRound;
                return;
            }
            const bool unit = (texture == kPanelBox && !dialogue) || (texture == kPanelPlate && panelBox.any() && !plateOfDialogue);
            const float anchor = unitAnchor();
            for (size_t i = 0; i < count; ++i)
            {
                const bool leftSide = vertices[i].x < (x0 + x1) * 0.5f;
                vertices[i].x = std::clamp(vertices[i].x, kLeft - 1.0f, kRight + 1.0f);
                if (dialogue && leftSide)
                    vertices[i].x = kLeft - 1.0f + kDialogueNarrower;
                if (plateOfDialogue && leftSide)
                    vertices[i].x += kPlateShorter;
                if (unit)
                    vertices[i].x = anchor + (vertices[i].x - anchor) * kUnitNarrow;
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
            {
                // The portrait or the emblem in its round frame: as laid out, wider with the frame about its middle.
                const Box &frame = g_frameBefore.any() ? g_frameBefore : g_frameNow;
                const float middle = (frame.x0 + frame.x1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * kFrameRound;
                return;
            }
            // A menu opened over the panel (the unit menu's black window): its words are not the panel's.
            if (!textured && x1 - x0 >= 100.0f && y1 - y0 >= 80.0f && (vertices[0].rgba & 0x00FFFFFFu) == 0u && (vertices[0].rgba >> 24) >= 0x70u)
            {
                g_popupNow.x0 = std::min(g_popupNow.x0, x0), g_popupNow.x1 = std::max(g_popupNow.x1, x1);
                g_popupNow.y0 = std::min(g_popupNow.y0, y0), g_popupNow.y1 = std::max(g_popupNow.y1, y1);
                g_popupDepthNow = std::max(g_popupDepthNow, zFront);
            }
            const uint32_t popupDepth = g_popupNow.any() ? g_popupDepthNow : g_popupDepthBefore;
            const bool overPanel = words && within(g_popupNow, g_popupBefore, 2.0f) && zBack >= popupDepth;
            const bool onPlate = !overPanel && within(g_plateNow, g_plateBefore, 2.0f), inBox = !overPanel && within(g_panelNow, g_panelBefore, 2.0f);
            // The dialogue's box (running out at the screen's left) 60 narrower at its left side (a wide empty space was
            // left of its lines): its lines with it.
            const Box &panel = g_panelNow.any() ? g_panelNow : g_panelBefore;
            const float narrower = inBox && panel.x0 < kLeft ? kDialogueNarrower : 0.0f;
            const Box &plate = g_plateNow.any() ? g_plateNow : g_plateBefore;
            const bool unitPanel = panel.any() && panel.x0 >= kLeft && (onPlate || inBox);
            const float anchor = unitAnchor();
            const auto unitPlace = [&](float x) { return unitPanel ? anchor + (x - anchor) * kUnitNarrow - x : 0.0f; };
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
                        // From the box's left side (kDialogueIndent in, as the game's lines start 32 into its box): by the right
                        // side, a line longer than the game's usual ones ran out of the box at its right.
                        constexpr float kLinesStart = 24.0f;
                        const float anchor = kLeft + kLinesStart, to = kLeft - 1.0f + kDialogueNarrower + kDialogueIndent;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = to + (vertices[i].x - anchor) * across;
                        return;
                    }
                }
                shift += unitPlace(from);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = from + (vertices[i].x - from) * across + shift;
                return;
            }
            // Its buttons and arrows (L1, R1, the arrows at its ends): at their place, their size brought in; a unit's L1
            // and R1 their width back, round.
            if (textured && inBox && x1 - x0 <= 40.0f && y1 - y0 <= 40.0f)
            {
                const float middle = (x0 + x1) * 0.5f;
                const float width = unitPanel && (texture >> 32) == kShoulderPage ? kButtonRound : across;
                const float to = middle + narrower + unitPlace(middle);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = to + (vertices[i].x - middle) * width;
                return;
            }
            // The selector on the map (its four corners) and the route being drawn (its dots, from the selector along the
            // paths): the game places them on the field's 3D as the Standard interface shows them (seen: the selector right on
            // its tower in Standard). Left where the game puts them, each piece at the Modern's proportions about its own
            // middle. (Moved before as if the game had narrowed them: brought towards the screen's middle by as much as they
            // were from it, the selector off its target, the dots off their paths.)
            if (textured && (((texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d40ull || (texture & 0xFFFFFFFF00000FFFull) == 0x001315c000000d00ull) &&
                                 x1 - x0 <= 40.0f && y1 - y0 <= 40.0f ||
                             (texture & 0xFFFFFFFF00000FFFull) == 0x001315c100000e40ull && x1 - x0 <= 16.0f && y1 - y0 <= 16.0f))
            {
                const float middle = (x0 + x1) * 0.5f, shape = across / kGameNarrow;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * shape;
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
            // high): their width back about their own middle. On a map only (the mini-map, the unit panel's or the
            // loading's): the unit menu's highlight (flat, its pieces under 20 wide as it grows) was taken for marks and
            // widened, its ends glitched.
            const auto onMap = [&]() {
                const MapFit &map = g_mapNow.any() ? g_mapNow : g_mapBefore;
                return within(g_miniNow, g_miniBefore, 4.0f) ||
                       (map.any() && x0 >= map.rx0 - 4.0f && x1 <= map.rx1 + 4.0f && y0 >= map.ry0 - 4.0f && y1 <= map.ry1 + 4.0f);
            };
            if (!textured && x1 - x0 <= 20.0f && y1 - y0 <= 20.0f && onMap())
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
        // The map and its marks: lowered so that what the frame's foot showed (the map made a third taller about the
        // frame's middle, before) stays there, at the game's height.
        const float episodeShift = (kTop + kFrameY1 - frameMiddle) * (1.0f - across);
        const bool episodeMap = scene == kFight && textured && (texture & 0xFFFF0000FFFFFFFFull) == 0x0002000000000180ull &&
                                zBack >= 3920000u && zFront <= 3940000u;
        // The map's window made shorter from its top, its foot where it is: the map (at the game's height, lowered:
        // episodeShift) cut at the window's new top, its frame's top bar lowered to it, its sides shortened to it, its marks
        // hidden above it. Its title (its box, words and frame) and the episode's number raised towards the screen's top.
        const float windowTop = kTop + kFrameY1 - (kFrameY1 - kFrameY0) * across;
        if (scene == kFight && textured && (texture == kMapTop || texture == kMapFoot || texture == kMapLeft || texture == kMapRight))
        {
            // The top and foot bars a quarter thinner, as the sides' corners are (they stood out of them): the top one
            // from the window's new top, the foot one from the foot.
            if (texture == kMapTop)
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y = windowTop + (vertices[i].y - kTop - kFrameY0) * across;
            else if (texture == kMapFoot)
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y = kTop + kFrameY1 + (vertices[i].y - kTop - kFrameY1) * across;
            else if (texture == kMapLeft || texture == kMapRight)
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y = kTop + kFrameY1 + (vertices[i].y - kTop - kFrameY1) * across;
            return;
        }
        if (scene == kFight && (g_episodeNow || g_episodeBefore) && y1 - kTop <= 70.0f)
        {
            constexpr float kTitleTop = 2.0f, kNumberTop = 4.0f;
            // The title's box (flat, at 5.81 M), its frame and words (5.85 M, 5.90 M): its top 2 lines below the screen's.
            // Its box as wide as its name (Lakeside Coliseum: from x 190): within 120 to 520 across.
            if ((zBack == 5808609u || zBack == 5854347u || zBack == 5900811u) && x0 - kLeft >= 120.0f && x1 - kLeft <= 520.0f)
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y -= 6.0f - kTitleTop;
            // The episode's number (ÉPISODE 1, at the top left): its top 4 lines below the screen's.
            else if (textured && zBack == 15516832u && x1 - kLeft <= 200.0f && y0 - kTop >= 10.0f)
                for (size_t i = 0; i < count; ++i)
                    vertices[i].y -= y0 - kTop - kNumberTop;
        }
        if (episodeMap && count >= 3u)
        {
            g_episodeNow = true;
            // Its height as the game draws it (made a third taller about the frame's middle, its shape was off), its
            // part at the frame's foot where it was then: the whole of it lowered by that (episodeShift).
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += episodeShift;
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
                const float ny = std::clamp(vertices[i].y, windowTop, kTop + kFrameY1);
                vertices[i].s += (nx - vertices[i].x) * dsdx;
                vertices[i].t += (ny - vertices[i].y) * dtdy;
                vertices[i].x = nx, vertices[i].y = ny;
            }
            return;
        }
        if (scene == kFight && (g_episodeNow || g_episodeBefore) && textured && zBack >= 3900000u && zFront < 4600000u &&
            y0 >= kTop + kFrameY0 - 40.0f && y1 <= kTop + kFrameY1 + 40.0f)
        {
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, ny = cy + episodeShift;
            const bool off = cx < kLeft + kFrameX0 || cx > kLeft + kFrameX1 || ny < windowTop || ny > kTop + kFrameY1;
            for (size_t i = 0; i < count; ++i)
            {
                // Their width as the game gives them, as the map's (narrowed, they came out thin on it).
                vertices[i].x = off ? cx : vertices[i].x;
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
        // The character creation as the game lays it for 16:9 (the preview and the parts panel across the
        // screen, as the vanilla's), what is drawn at their depth: their words' lines in place, their letters brought in
        // from the line's start; their small round pictures (the tabs' emblems, the selected tab's glow, the gauge's
        // markers and its + and - ends) brought in about their own middle. Not the help band, not a box over it.
        // Its parts list (its names, values, lines and the chosen line's bar, x 248 to 620 as the game draws it) brought
        // in between the arrows (they overlapped its first letters and its lines' ends): its lines (256..620) to 280..600,
        // centred between L1 and R1 as seen; its letters as the rest's; 3 lower (the tabs' emblems, larger, touched its
        // first line). Not the sub-list's parchment over it (nearer), not the profile's box.
        const auto listPlace = [&](float x) { return kLeft + 280.0f + (x - (kLeft + 256.0f)) * (320.0f / 364.0f); };
        constexpr float kListLower = 3.0f;
        if (scene == kCreation && zFront < kPreviewDepth && x0 - kLeft >= 240.0f && x1 - kLeft <= 624.0f && y0 - kTop >= 30.0f &&
            y1 - kTop <= 415.0f &&
            ((textured && (texture >> 32) == 0x001340efull && zFront >= 2500000u && zFront < 2600000u) ||
             (!textured && zFront >= 2500000u && zFront < 2600000u && y1 - y0 <= 4.0f) ||
             (textured && texture == 0x000070b930001b40ull && zFront < 2650000u)))
        {
            if (textured && (texture >> 32) == 0x001340efull)
            {
                const float to = listPlace(x0);
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = to + (vertices[i].x - x0) * across;
            }
            else
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = listPlace(vertices[i].x);
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += kListLower;
            return;
        }
        // The colour pages' swatches (their fill and frame, x 402 to 626 where the game draws them, under R1): their left
        // side with the list's values, their right side at its lines' end (x 600). The face's picture, its number and
        // the voice's name (x 402, nearer) moved with their left side.
        if (scene == kCreation && zFront < kPreviewDepth && x0 - kLeft >= 400.0f && x1 - kLeft <= 628.0f && y0 - kTop >= 30.0f &&
            y1 - kTop <= 415.0f)
        {
            const float left = listPlace(kLeft + 402.0f), from = kLeft + 402.0f;
            const bool swatch = (!textured && zFront >= 2560000u && zFront < 2580000u && y1 - y0 >= 18.0f && y1 - y0 <= 26.0f) ||
                                (textured && texture == 0x000070b9b8001c00ull);
            if (swatch)
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = left + (vertices[i].x - from) * ((kLeft + 600.0f - left) / 224.0f);
                return;
            }
            if (zFront >= 2650000u && zFront < 2670000u && x0 - kLeft <= 406.0f)
            {
                const bool letters = textured && (texture >> 32) == 0x001340efull;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = letters ? left + (x0 - from) + (vertices[i].x - x0) * across : vertices[i].x + (left - from);
                return;
            }
        }
        // The sub-list's scroll bar (drawn nearer, by the parchment's right side): at its place, brought in about its middle.
        if (scene == kCreation && textured && texture == 0x00001faf30001240ull && x0 - kLeft >= 600.0f && x1 - kLeft <= 640.0f)
        {
            const float middle = kLeft + 627.5f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = middle + (vertices[i].x - middle) * across;
            return;
        }
        // The creation's words the game centred on a box (its menu's on their buttons, the characters list's on its rows,
        // the titles MENU and PERSONNAGES on their frame and list: their middle on the box's, within 4): brought in about
        // their middle, the boxes being left as the game placed them (brought in from their left, the words sat left of
        // their buttons; the titles, about the screen's middle, off their frames).
        const auto creationCentred = [&]() {
            const float mid = (x0 + x1) * 0.5f;
            for (const std::vector<Box> *list : {&g_creationBoxesNow, &g_creationBoxesBefore})
                for (const Box &b : *list)
                    if (std::fabs((b.x0 + b.x1) * 0.5f - mid) <= 4.0f && x0 >= b.x0 && x1 <= b.x1 && y1 >= b.y0 - 40.0f && y0 <= b.y1)
                        return true;
            return false;
        };
        // Only the page's own words (at its depths, the titles at 15.5 M): not a message box's over it (at 16.44 M: its Oui and
        // Non, centred on their highlight as it grows, jumped right).
        // Nor the open list's rows (at 2.78 M, left-aligned: a row whose middle fell within 4 of a box's was centred, the
        // next not: they jumped left and right as the list scrolled).
        constexpr uint32_t kOpenListDepth = 2783222u;
        if (scene == kCreation && textured && (texture >> 32) == 0x001340efull && (zFront < kPreviewDepth || zFront == 15516832u) &&
            zFront != kOpenListDepth && creationCentred())
        {
            const float mid = (x0 + x1) * 0.5f;
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = mid + (vertices[i].x - mid) * across;
            return;
        }
        if (scene == kCreation && zFront < kPreviewDepth)
        {
            const uint64_t page = texture >> 32;
            if (textured && (page == 0x001340efull || page == 0x000020dfull))
            {
                // A single letter (one sprite: Entrez votre nom's keys and its name's letters, each in its own cell)
                // about its own middle: brought in from its left, each sat at its cell's left.
                const float from = count == 2u ? (x0 + x1) * 0.5f : x0;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = from + (vertices[i].x - from) * across;
                return;
            }
            // Its boxes (a frame, a button, a row: wider than 100, left as the game placed them), for the words centred on them.
            if (textured && x1 - x0 >= 100.0f && g_creationBoxesNow.size() < 64u)
                g_creationBoxesNow.push_back({x0, x1, y0, y1});
            // The tabs' emblems and the chosen tab's glow: round, and 25 % larger (brought in, they looked small in their
            // arches).
            constexpr float kEmblemLarger = 1.25f;
            if (textured && y1 - y0 <= 70.0f && y0 - kTop <= 20.0f &&
                (texture == 0x000070b740001a40ull || texture == 0x000070b760001a80ull || texture == 0x000070b780001ac0ull ||
                 texture == 0x000070b7a0001b00ull || texture == 0x000070b998001bc0ull))
            {
                const float middle = (x0 + x1) * 0.5f, high = (y0 + y1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                {
                    vertices[i].x = middle + (vertices[i].x - middle) * across * kEmblemLarger;
                    vertices[i].y = high + (vertices[i].y - high) * kEmblemLarger;
                }
                return;
            }
            const bool icon = textured && x1 - x0 <= 60.0f && y1 - y0 <= 70.0f &&
                              (texture == 0x000070b740001a40ull || texture == 0x000070b760001a80ull || texture == 0x000070b780001ac0ull ||
                               texture == 0x000070b7a0001b00ull || texture == 0x000070b998001bc0ull || texture == 0x000070c494001e80ull ||
                               texture == 0x000070c4a0001ec0ull || (texture == 0x000070bad0001c80ull && x1 - x0 <= 20.0f));
            // And the buttons' page (Entrez votre nom's RB and LB on Espace and Effacer: left as wide as the game drew them,
            // they came out a third too wide, 2.06 wide for 1 high where the help bands' are 1.5).
            if (icon || (textured && texture == kButtonsPage))
            {
                const float middle = (x0 + x1) * 0.5f;
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = middle + (vertices[i].x - middle) * across;
            }
            return;
        }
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
            // The options' copy (the screen position page, outside a fight): the game draws it 2 pixels left and 6 lower
            // than in a fight (measured: frame, timer, horns, bars): put where the fight has it first, then as the fight's
            // bars. Not the page's own panel behind it (far behind, 1.3 M: caught in part, it came out in pieces).
            // The block where the game put it (its interface (top) setting, the options' copy's own offset): tested and
            // placed from where a fight has it with the setting at 0, the setting's move given back after (the setting
            // moved the block out of these rules' reach: half of it was left as the game drew it). The copy's own offset
            // (2 left, 6 lower) taken off, not given back.
            const bool copy = scene != kFight;
            const float moveX = g_hudMoveX, moveY = g_hudMoveY;
            // The setting's own part of the move (the copy is drawn 2 left and 6 lower with the setting at 0).
            const float userX = moveX - (copy ? -2.0f : 0.0f), userY = moveY - (copy ? 6.0f : 0.0f);
            const float bx0 = x0 - moveX, bx1 = x1 - moveX, by0 = y0 - moveY, by1 = y1 - moveY;
            const bool frame = zBack >= kBarsDepth && zFront < kBarsDepthEnd && by1 - kTop <= 90.0f && bx0 >= kLeft - 1.0f && bx1 <= kRight + 1.0f;
            if (frame)
                g_barsNow = true;
            // The copy: only while its bars are on (this frame or the last; held as a fight's, the next page's title, at the
            // same depth as the copy's names, was taken for the block for a quarter of a second and jumped).
            const bool barsOn = copy ? (g_barsNow || g_barsBefore) : (g_barsNow || g_frames <= g_barsLast + kHold);
            if (frame || (barsOn && by1 - kTop <= 72.0f && by0 - kTop >= -40.0f && zFront < kBarsDepthEnd && (!copy || zBack >= 15000000u)))
            {
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x -= moveX, vertices[i].y -= moveY;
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
                if (textured && zFront < kBarsDepth && bx0 >= kLeft + 280.0f && bx1 <= kLeft + 360.0f && by0 >= kTop + 5.0f &&
                    by1 <= kTop + 55.0f)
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
                // The setting's move given back, at the block's size.
                if (userX != 0.0f || userY != 0.0f)
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x += userX * wider, vertices[i].y += userY * taller;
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
                    // A card's lines (its name and letter icon at its top, its inputs at its foot, the letter icon at the
                    // card's right, x 480, drawn first): the top line 3 lower, the inputs 3 higher and from where the name
                    // starts (14 further right): they sat against the card's top, its foot and its left side. Its buttons
                    // round (kButtonRound). Not the tabs above the cards (A B K..., no icon on their line).
                    bool cardButton = false;
                    if (textured && zBack == kDemoInfo && zFront == kDemoInfo)
                    {
                        if (texture == kButtonFont && count == 2u && x0 - kLeft >= 460.0f && x1 - x0 >= 30.0f && x1 - x0 <= 50.0f)
                            g_cardIconsNow.push_back(y0);
                        // On an icon's line first, whatever the order of the icons: a card's second icon (PO under GI,
                        // 22 lower) put the next card's top line 56 under it, taken for its inputs (the selected card's
                        // name and letter icon went 14 right, against its right edge).
                        int line = 0; // 1: the top line, 2: the inputs
                        for (const std::vector<float> *list : {&g_cardIconsNow, &g_cardIconsBefore})
                            for (const float icon : *list)
                                if (std::fabs(y0 - icon) <= 4.0f)
                                    line = 1;
                        if (line == 0)
                            for (const std::vector<float> *list : {&g_cardIconsNow, &g_cardIconsBefore})
                                for (const float icon : *list)
                                    if (line == 0 && y0 - icon >= 30.0f && y0 - icon <= 60.0f)
                                        line = 2;
                        if (line != 0)
                        {
                            for (size_t i = 0; i < count; ++i)
                                vertices[i].y += line == 1 ? 3.0f : -3.0f, vertices[i].x += line == 2 ? 14.0f : 0.0f;
                            cardButton = texture == kButtonFont && count == 2u;
                        }
                    }
                    // The black strip under the rows (a flat bar the list's width, 14 high: it hides what scrolls past
                    // the last row, on a backdrop that is not black): not drawn.
                    // 10 to 16 high: not the last row's bottom edge (4 high, as wide, as low: it was gone).
                    if (!textured && x1 - x0 >= 400.0f && y1 - y0 >= 10.0f && y1 - y0 <= 16.0f && y0 - kTop >= 340.0f && y1 - kTop <= 400.0f)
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
                    if (cardButton)
                    {
                        const float middle = (vertices[0].x + vertices[1].x) * 0.5f;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = middle + (vertices[i].x - middle) * kButtonRound;
                    }
                    return;
                }
                // Pause J1 / J2 (at the screen's top, 16.4 M): it sat behind the bars, put under the fighter's name.
                // Modern: against its side, on the fighter's name's edge (J1: its left side on the left name's, x 78; J2: its
                // right side on the right name's, x 563), as the names are, symmetric.
                if (!result && textured && zBack >= kPauseWords && zFront < kPauseDepthEnd && y1 - kTop <= 30.0f)
                {
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].y += 54.0f;
                    if (modernUi())
                    {
                        constexpr float kNameLeft = 78.0f, kNameRight = 563.0f;
                        const bool left = (x0 + x1) * 0.5f < kCentreX;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x = left ? kLeft + kNameLeft + (vertices[i].x - x0) * across
                                                 : kLeft + kNameRight - (x1 - vertices[i].x) * across;
                        return;
                    }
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
            // Seen only (the options' pages draw it unseen, alpha 0: their QUITTER, in it, was taken for its line and moved
            // under its highlight).
            if (textured && zBack < kLowDepth + 200000u && zBack > kLowDepth && x1 - x0 >= 400.0f && y1 - y0 >= 80.0f && y1 - y0 <= 120.0f &&
                (vertices[0].rgba >> 24) != 0u)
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
                // The block of the last frame (its lines changed: one more or one less) put right when drawn (takeKeyed):
                // they jumped 10 lines for a frame each time the description changed.
                g_descThis = true, g_descApplied = down;
                aboutCentre();
                return;
            }
            constexpr float kOut = 1.0f;
            if (textured && y1 - y0 <= 40.0f && x1 - x0 >= 240.0f && zFront < 10000000u)
            {
                const float side = x0 < kLeft - kOut ? kLeft : x1 > kRight + kOut ? kRight : kCentreX;
                g_bandsNow.push_back({x0, x1, y0, y1, side});
                for (size_t i = 0; i < count; ++i)
                    vertices[i].x = side + (vertices[i].x - side) * across;
                // Its label (the game's place and size, untouched: any language) on it: the band's visible part (its
                // picture's upper 22 rows of 32) centred on the label's capitals (their middle 0.384 of its cell down),
                // the band raised; a band held at a side (Solo's, Options') moved across too, its middle under the
                // label's. The chosen mode's highlight is put on the band as drawn (kMenuHighlight, below): with it.
                // This frame's labels and the last's: going back from a mode's menu, its own lines (at that depth too,
                // unseen) are drawn before the bands, the mode menu's labels after them: this frame's held only those,
                // the bands found none of theirs (Solo's and Options' left against the screen's sides, none raised nor
                // made taller).
                // Seen ones first (one unseen at the band's height: a left menu's line).
                std::vector<Label> labels;
                for (int pass = 0; pass < 2; ++pass)
                    for (const std::vector<Label> *list : {&g_labelsNow, &g_labelsBefore})
                        for (const Label &l : *list)
                            if (l.seen == (pass == 0))
                                labels.push_back(l);
                for (const Label &l : labels)
                    if (std::fabs(l.y0 - y0) <= 4.0f)
                    {
                        // The label's ink (its outline, its letters' feet included) has its middle 0.42 of its cell
                        // down; the band's visible part, as drawn, 0.37 of its height (measured, 16:9, 1440 lines). The
                        // band 30 % taller about that middle: the ink was as tall as its visible part, touching its edges.
                        constexpr float kInk = 0.42f, kVisible = 0.37f, kTaller = 1.3f;
                        float b0 = vertices[0].x, b1 = b0;
                        for (size_t i = 1; i < count; ++i)
                            b0 = std::min(b0, vertices[i].x), b1 = std::max(b1, vertices[i].x);
                        const float middle = l.y0 + (l.y1 - l.y0) * kInk, dy = middle - (y0 + (y1 - y0) * kVisible);
                        const float dx = side == kCentreX ? 0.0f : (l.x0 + l.x1 - b0 - b1) * 0.5f;
                        // Modern: 1.9 lines lower (the band cut before its last row, the labels sat 1.9 lines under its
                        // navy's middle, measured on Solo: its capitals, no letter below the line).
                        const float lower = modernUi() ? 1.9f : 0.0f;
                        for (size_t i = 0; i < count; ++i)
                            vertices[i].x += dx, vertices[i].y = middle + (vertices[i].y + dy - middle) * kTaller + lower;
                        break;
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
        // The character (and arena) select's wall (two halves, each against a side), its frieze at the top (two halves, its
        // own texture), and the mission select's wall: the game lays them a 16:9 width wide (797, past the screen's sides):
        // their own proportions back, as on the PS2's 4:3 screen: across the screen exactly (the game's widening taken back
        // about the centre), their height as the game draws it (made taller to keep their shape, they were zoomed in).
        constexpr uint64_t kSelectFrieze = 0x000027ba30087790ull;
        const bool selectWall = scene == kCharacterSelect && y1 - kTop >= 270.0f && y0 - kTop < 420.0f && y1 - y0 <= 200.0f &&
                                x1 - x0 >= 300.0f && (x0 <= kLeft + 4.0f || x1 >= kRight - 4.0f);
        const bool selectFrieze = scene == kCharacterSelect && textured && texture == kSelectFrieze;
        const bool missionWall = scene == kMissionSelect && y0 - kTop >= 200.0f && x1 - x0 >= 300.0f && (x0 <= kLeft + 4.0f || x1 >= kRight - 4.0f);
        if (selectWall || selectFrieze || missionWall)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].x = kCentreX + (vertices[i].x - kCentreX) * kGameNarrow;
            return;
        }
        if (scene == kCharacterSelect && textured && y0 - kTop >= 210.0f && y1 - kTop <= 285.0f && x1 - x0 >= 250.0f &&
            x1 - x0 < 300.0f && y1 - y0 >= 50.0f && (x0 <= kLeft + 1.0f || x1 >= kRight - 1.0f))
            g_rowNow[x0 <= kLeft + 1.0f ? 0 : 1] = true;
        const bool rowSide[2] = {g_rowNow[0] || g_rowBefore[0], g_rowNow[1] || g_rowBefore[1]};
        // Words and marks in a player's row zone with no row seen on that side: not drawn for their first 2 frames (the
        // row's backdrop is drawn after them: on the frame it appeared, a player's row was left in the middle, then jumped
        // to its side). Shown after that (the Random, memory card and bonus panels sit there too, with no row).
        if (scene == kCharacterSelect && y0 - kTop >= 210.0f && y1 - kTop <= 285.0f && x1 - x0 < 300.0f)
        {
            static uint64_t lastSeen[2] = {0, 0}, since[2] = {0, 0};
            const int sideOf = x1 <= kCentreX - 20.0f ? 0 : x0 >= kCentreX + 20.0f ? 1 : -1;
            if (sideOf >= 0 && !rowSide[sideOf])
            {
                if (lastSeen[sideOf] + 1u < g_frames)
                    since[sideOf] = g_frames;
                lastSeen[sideOf] = g_frames;
                if (g_frames <= since[sideOf] + 1u)
                {
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x = vertices[0].x, vertices[i].y = vertices[0].y;
                    return;
                }
            }
        }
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
        // Modern, the VS screen's SOULCALIBUR III at its foot (the font, four layers: a faint glow, the word, two shadows):
        // the glow drawn 2 pixels left of the word: its middle put on the word's (the shadows, one each side, kept).
        if (modernUi() && scene == kFight && textured && (texture >> 32) == 0x001340efull && y0 - kTop >= 415.0f && x1 - x0 >= 100.0f &&
            std::fabs((x0 + x1) * 0.5f - kCentreX) <= 40.0f)
        {
            const uint32_t alpha = vertices[0].rgba >> 24, colour = vertices[0].rgba & 0x00FFFFFFu;
            const float middle = (x0 + x1) * 0.5f;
            if (alpha >= 0x30u && colour != 0u)
                g_logoWordNow = middle;
            else if (alpha < 0x20u && colour != 0u)
            {
                const float word = g_logoWordNow != 0.0f ? g_logoWordNow : g_logoWordBefore;
                if (word != 0.0f)
                    for (size_t i = 0; i < count; ++i)
                        vertices[i].x += word - middle;
            }
            aboutCentre();
            return;
        }
        // Modern, the character select's bonus fighters' box (at 8.9 M): its up arrow (the font's, at its top) 2.5 lines
        // lower: as far below the frame's top (11 lines, seen) as the down arrow is above its foot (it was 8.7).
        constexpr uint32_t kBonusBoxDepth = 8906605u;
        if (modernUi() && scene == kCharacterSelect && textured && (texture >> 32) == 0x001340efull && zFront == kBonusBoxDepth &&
            count == 2u && x1 - x0 <= 24.0f && y0 - kTop <= 110.0f)
        {
            for (size_t i = 0; i < count; ++i)
                vertices[i].y += 2.5f;
            aboutCentre();
            return;
        }
        // Modern, the shop (scene 0x25): its list's arrows and its LB and RB. The up arrow (the font's, over the list) at the
        // same height, in the middle of the list's frame (the game put it left of it); the left and right arrows and LB and
        // RB (the game put their middles on the frame's sides: narrowed, they sat on it) outside the frame, as far from
        // it on each side (kShopGap). The frame: x 16 to 428 where the game draws it.
        constexpr uint32_t kShop = 0x25u, kShopListDepth = 11133289u;
        if (modernUi() && scene == kShop && textured && zBack == kShopListDepth && zFront == kShopListDepth && x1 - x0 <= 24.0f &&
            y1 - y0 >= 18.0f && y1 - y0 <= 26.0f && ((texture >> 32) == 0x001340efull || texture == kButtonsPage))
        {
            constexpr float kShopFrame0 = 16.0f, kShopFrame1 = 428.0f, kShopGap = 4.0f;
            const float frame0 = kCentreX + (kLeft + kShopFrame0 - kCentreX) * across;
            const float frame1 = kCentreX + (kLeft + kShopFrame1 - kCentreX) * across;
            const float middle = (x0 + x1) * 0.5f - kLeft;
            const bool up = (texture >> 32) == 0x001340efull && y0 - kTop <= 60.0f && middle > kShopFrame0 + 40.0f && middle < kShopFrame1 - 40.0f;
            const bool left = std::fabs(middle - kShopFrame0) <= 12.0f, right = std::fabs(middle - (kShopFrame1 + 2.0f)) <= 12.0f;
            if (up || left || right)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    const float x = vertices[i].x;
                    vertices[i].x = up     ? (frame0 + frame1) * 0.5f + (x - (x0 + x1) * 0.5f) * across
                                    : left ? frame0 - kShopGap - (x1 - x) * across
                                           : frame1 + kShopGap + (x - x0) * across;
                }
                return;
            }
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
#undef return

    } // namespace

    bool dumping2d() { return g_dumping; }

    bool tracing2d() { return g_frames <= g_traceUntil; }

    void noteWipe(uint32_t z) { g_wipeNow = z; }

    void wideFrame()
    {
        ++g_frames;
        g_barsBefore = g_barsNow;
        g_barsNow = false;
        for (int side = 0; side < 2; ++side)
            g_handicapBefore[side] = g_handicapNow[side], g_handicapNow[side] = Box{};
        g_cardBoxBefore = g_cardBoxNow, g_cardBoxNow = Box{};
        g_creationBoxesBefore.swap(g_creationBoxesNow), g_creationBoxesNow.clear();
        if (g_cardTelling && g_frames > g_cardBoxSeen + 2u)
        {
            g_cardTelling = false;
            log::printf("[sc3:card] frame %llu: box gone, hidden %llu frames\n", static_cast<unsigned long long>(g_frames),
                         static_cast<unsigned long long>(g_frames - g_cardSince));
        }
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
        g_listPartBefore = g_listPartNow;
        g_listPartNow = false;
        g_cardIconsBefore.swap(g_cardIconsNow);
        g_cardIconsNow.clear();
        if (!g_bandsNow.empty())
            g_bandsLast = g_bandsNow, g_bandsLastFrame = g_frames;
        g_descBoxBefore = g_descBoxNow, g_descBoxNow = Help{};
        g_descTextBefore = g_descTextNow, g_descTextNow = Help{};
        g_edgeBefore.swap(g_edgeNow);
        g_edgeNow.clear();
        g_bandsBefore.swap(g_bandsNow);
        g_bandsNow.clear();
        g_labelsBefore.swap(g_labelsNow);
        g_labelsNow.clear();
        g_lowBefore = g_lowNow;
        g_lowNow = false;
        g_rowBefore[0] = g_rowNow[0], g_rowBefore[1] = g_rowNow[1];
        g_rowNow[0] = g_rowNow[1] = false;
        if (g_helpNow.y1 > g_helpNow.y0 && g_helpBefore.y1 > g_helpBefore.y0 &&
            (std::fabs(g_helpNow.y0 - g_helpBefore.y0) > 0.5f || std::fabs(g_helpNow.y1 - g_helpBefore.y1) > 0.5f))
            g_helpChanged = g_frames;
        g_helpBefore = g_helpNow;
        g_glowBefore = g_glowNow, g_glowNow = Box{};
        g_galleryWordsBefore.swap(g_galleryWordsNow);
        g_galleryWordsNow.clear();
        g_shadowsBefore.swap(g_shadowsNow);
        g_shadowsNow.clear();
        g_coversBefore.swap(g_coversNow);
        g_coversNow.clear();
        g_sliderBefore = g_sliderNow;
        g_sliderNow = {};
        g_previewBefore = g_previewNow, g_previewNow = false;
        g_panelBefore = g_panelNow, g_panelNow = Box{};
        g_miniBefore = g_miniNow, g_miniNow = Box{};
        g_mapBefore = g_mapNow, g_mapNow = MapFit{};
        g_popupBefore = g_popupNow, g_popupNow = Box{}, g_popupDepthBefore = g_popupDepthNow, g_popupDepthNow = 0;
        g_miniFitBefore = g_miniFitNow, g_miniFitNow = MapFit{};
        g_selX0Before = g_selX0Now, g_selX1Before = g_selX1Now, g_selX0Now = 1e9f, g_selX1Now = -1e9f;
        g_lineEndsBefore = g_lineEndsNow, g_lineEndsNow = 0.0f;
        g_plateWordsBefore = g_plateWordsNow, g_plateWordsNow = 0.0f;
        g_episodeBefore = g_episodeNow, g_episodeNow = false;
        g_logoWordBefore = g_logoWordNow, g_logoWordNow = 0.0f;
        g_qteBefore = g_qteNow, g_qteNow = false;
        g_bracketsRightBefore = g_bracketsRightNow, g_bracketsRightNow = 0.0f;
        g_plateBefore = g_plateNow, g_plateNow = Box{};
        g_frameBefore = g_frameNow, g_frameNow = Box{};
        g_diamondBefore = g_diamondNow, g_diamondNow = Box{};
        if (g_timerX0Now < 1e8f)
            g_hudMoveX = g_timerX0Now - (kLeft + 274.0f), g_hudMoveY = g_timerY0Now - (kTop + 2.0f);
        g_timerX0Now = 1e9f;
        g_smallBefore = g_smallNow, g_smallNow = SmallBox{};
        if (!g_helpItemsNow.empty())
            g_helpItemsSeen = g_frames;
        g_helpItemsBefore.swap(g_helpItemsNow);
        g_helpItemsNow.clear();
        if (g_helpNow.y1 > g_helpNow.y0)
        {
            // A band come back after a pause (more than the 2D's every other frame) or at another height: its fade from now.
            const float high = bandWantedOf(g_helpNow.y1 - g_helpNow.y0);
            if (g_frames > g_bandSeen + 2u || std::fabs(high - g_bandHighLast) > 1.0f)
                g_bandSince = g_frames;
            g_bandHighLast = high, g_bandSeen = g_frames;
            g_helpLast = g_helpNow, g_helpLastFrame = g_frames;
        }
        g_helpNow = Help{};
        const uint32_t scene = twoD::scene();
        if (scene != g_scene)
        {
            g_scene = scene;
            g_sceneSince = g_frames;
            // The last screen's help band not taken for this one's.
            g_helpLast = Help{}, g_helpLastFrame = 0;
        }
        // SC3_2D_DUMP: one frame's 2D on demand, when a file named draws.txt appears in the current folder (looked for
        // every 15 frames; its first line names the dump, the file is removed). No dump otherwise.
        g_dumping = false;
        std::string tag;
        if (g_frames <= g_traceUntil)
            log::printf("[sc3:trace] frame %llu help %.1f..%.1f before %.1f..%.1f items %zu\n",
                         static_cast<unsigned long long>(g_frames), g_helpBefore.y0 - kTop, g_helpBefore.y1 - kTop,
                         g_helpLast.y0 - kTop, g_helpLast.y1 - kTop, g_helpItemsBefore.size());
        if (!g_dumping && twoD::dump2d() && g_frames % 15u == 0u)
        {
            std::error_code error;
            const std::filesystem::path request("draws.txt");
            if (std::filesystem::exists(request, error))
            {
                std::ifstream(request) >> tag;
                std::filesystem::remove(request, error);
                g_dumping = true;
            }
        }
        if (g_dumping)
        {
            float dx = 0.0f, dy = 0.0f;
            twoD::contextOffset(dx, dy);
            log::printf("[sc3:2ddump] %s scene 0x%x, frame %llu (16:9 %d) interface %s context 2 offset %g %g\n", tag.c_str(), scene,
                         static_cast<unsigned long long>(g_frames), twoD::screenWide() ? 1 : 0, modernUi() ? "Modern" : "Standard", dx, dy);
        }
    }

    namespace
    {
        // SC3_2D_DUMP: one 2D draw as the game placed it (screen pixels, 0..640 x 0..448), before any 16:9 rule.
        void dumpOne(const GsMaterial &material, const GsVertex *vertices, uint32_t count)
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
            log::printf("[sc3:2ddump] x %.0f..%.0f y %.0f..%.0f z %u..%u q %.4f..%.4f prim %u%s n %u rgba %08x alpha %llx tex %016llx id %016llx%s%s\n", x0 - kLeft, x1 - kLeft,
                         y0 - kTop, y1 - kTop, z0, z1, q0, q1, static_cast<unsigned>(material.prim.type), material.prim.abe ? " abe" : "", count,
                         vertices[0].rgba, static_cast<unsigned long long>(material.alpha),
                         static_cast<unsigned long long>(material.texture ? material.texture->key : 0u),
                         static_cast<unsigned long long>(material.texture ? bozo::render::textureIdentity(*material.texture) : 0u),
                         material.sceneSpace ? " scene" : "", material.frameSource >= 0 ? " frame" : "");
            // A controller button's texture coordinates, in its page's texels (its cell: how much of it is sampled).
            if (material.texture && material.texture->key == kButtonsPage && count <= 6u)
            {
                const float tw = static_cast<float>(1u << std::min(material.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(material.tex0.th, 10u));
                log::printf("[sc3:2ddump]   texels");
                for (uint32_t i = 0; i < count; ++i)
                    log::printf(" %.2f,%.2f", vertices[i].s / vertices[i].q * tw, vertices[i].t / vertices[i].q * th);
                log::printf("\n");
            }
            // The font's letters (sprites, two corners each): each one's place and texels, to see a letter's cell (one
            // cut at a side: its texels against its neighbours').
            if (material.texture && ((material.texture->key >> 32) == 0x001340efull || (material.texture->key >> 32) == 0x000020dfull) &&
                material.prim.type == GS_PRIM_SPRITE && count <= 512u)
            {
                const float tw = static_cast<float>(1u << std::min(material.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(material.tex0.th, 10u));
                for (uint32_t i = 0; i + 1u < count; i += 2u)
                {
                    const GsVertex &a = vertices[i], &b = vertices[i + 1u];
                    const float qa = a.q != 0.0f ? a.q : 1.0f, qb = b.q != 0.0f ? b.q : 1.0f;
                    log::printf("[sc3:2ddump]   letter %u x %.2f..%.2f y %.2f..%.2f u %.2f..%.2f v %.2f..%.2f\n", i / 2u, a.x - kLeft, b.x - kLeft,
                                 a.y - kTop, b.y - kTop, a.s / qa * tw, b.s / qb * tw, a.t / qa * th, b.t / qb * th);
                }
            }
            // A flat draw's colours, each corner's (a backdrop shaded across).
            if (!material.texture && count <= 6u)
            {
                log::printf("[sc3:2ddump]   corners");
                for (uint32_t i = 0; i < count; ++i)
                    log::printf(" %.0f,%.0f %08x", vertices[i].x - kLeft, vertices[i].y - kTop, vertices[i].rgba);
                log::printf("\n");
            }
        }
    }

    namespace
    {
        // Modern fonts: the lines drawn in the TrueType font and the menus' underlines (flat, untextured, 3 high at most,
        // 60 to 500 wide) seen, this frame and the last, as placed (after the 2D's rules).
        struct FontsLine
        {
            float x0, x1, baseline, perY;
            uint64_t frame;
            std::u32string text;
            bool shadow = false;
        };
        struct FontsBar
        {
            float x0, x1, y0;
            uint64_t frame;
        };
        std::vector<FontsLine> g_fontsLines;
        std::vector<FontsBar> g_fontsBars;
        // An underline under a line (from its baseline to 12 of the font page's texels below it).
        bool under(const FontsBar &bar, const FontsLine &line)
        {
            return bar.x0 < line.x1 && bar.x1 > line.x0 && bar.y0 >= line.baseline && bar.y0 <= line.baseline + 12.0f * line.perY;
        }
        template <class T> void prune(std::vector<T> &seen)
        {
            seen.erase(std::remove_if(seen.begin(), seen.end(), [](const T &t) { return t.frame + 1u < g_frames; }), seen.end());
        }

        // The fonts' draw list ([sc3:letters], in both modes): each text the game draws from its font pages (the titles' big
        // letters, the menus', the small capitals, the help's), once each (its screen, font, palette, colour and text),
        // and whether ours replaced it or why not: every screen's fonts found by just playing.
        const char *g_fontsWhy = nullptr;
        // A line's icons our fonts lack (♪ before a music's name, ○ △ ☆ ★ ♀ ♂): its letters ours, its icons' sprites (their
        // vertices' places in the draw) drawn by the game after it (09/12: ♪CONFRONTATION, its green letters left to the game).
        std::vector<uint32_t> g_fontsIcons;
        bool g_fontsIconsOnly = false;
        void fontsReleve(const GsMaterial &gs, const GsVertex *vertices, uint32_t count, bool replaced)
        {
            if (!gs.texture || gs.prim.type != GS_PRIM_SPRITE || count < 2u || (count & 1u) != 0u)
                return;
            const uint64_t key = gs.texture->key;
            const bool big = (key >> 32) == 0x001340efull, help = (key >> 32) == 0x000020dfull;
            if (!big && !help)
                return;
            const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            const float q0 = vertices[0].q != 0.0f ? vertices[0].q : 1.0f, q1 = vertices[1].q != 0.0f ? vertices[1].q : 1.0f;
            const float v0 = std::min(vertices[0].t / q0, vertices[1].t / q1) * th, cellH = std::fabs(vertices[1].t / q1 - vertices[0].t / q0) * th;
            const char *font = help ? "text" : cellH >= 40.0f && v0 < 462.0f ? "3D" : v0 >= 694.0f ? "small caps" : "menus";
            std::string text;
            if (std::string(font) == "3D")
            {
                std::vector<std::pair<float, char32_t>> letters;
                for (uint32_t i = 0; i + 1u < count; i += 2u)
                {
                    const GsVertex &a = vertices[i], &b = vertices[i + 1u];
                    const float qa = a.q != 0.0f ? a.q : 1.0f, qb = b.q != 0.0f ? b.q : 1.0f;
                    float l = 0.0f, r = 0.0f;
                    const char32_t c = fonts::titleLetter(std::min(a.s / qa, b.s / qb) * tw, std::min(a.t / qa, b.t / qb) * th, l, r);
                    // Not a letter: its cell's corner in the page's texels (an accent, a sign), as 0xF0000 + u * 1024 + v.
                    letters.push_back({std::min(a.x, b.x), c ? c : 0xF0000u + static_cast<char32_t>(std::lround(std::min(a.s / qa, b.s / qb) * tw)) * 1024u +
                                                                    static_cast<char32_t>(std::lround(std::min(a.t / qa, b.t / qb) * th))});
                }
                std::sort(letters.begin(), letters.end());
                for (const auto &l : letters)
                {
                    const char32_t c = l.second;
                    if (c >= 0xF0000u)
                    {
                        const unsigned cell = static_cast<unsigned>(c - 0xF0000u);
                        text += "[" + std::to_string(cell / 1024u) + "," + std::to_string(cell % 1024u) + "]";
                        continue;
                    }
                    if (c < 0x80u)
                        text.push_back(static_cast<char>(c));
                    else if (c < 0x800u)
                        text.push_back(static_cast<char>(0xC0u | (c >> 6))), text.push_back(static_cast<char>(0x80u | (c & 0x3Fu)));
                    else
                        text.push_back('?');
                }
            }
            else
                text = std::to_string(count / 2u) + " letters";
            static std::set<std::string> told;
            char line[512];
            std::snprintf(line, sizeof(line), "scene 0x%x font %s page %016llx picture %016llx cell %.0f,%.0f colour %06x: \"%s\" %s%s", twoD::scene(),
                          font, static_cast<unsigned long long>(key), static_cast<unsigned long long>(bozo::render::textureIdentity(*gs.texture)),
                          std::min(vertices[0].s / q0, vertices[1].s / q1) * tw, v0, vertices[0].rgba & 0x00FFFFFFu, text.c_str(),
                          replaced ? "replaced" : "NOT replaced", !replaced && g_fontsWhy ? (std::string(" (") + g_fontsWhy + ")").c_str() : "");
            // Once each, its colour left out of the key (a blinking or fading text, CHARGEMENT, made one line a frame: the
            // 4000 kept were spent before the end of a long game, the later texts not told; 09/12).
            std::string once = line;
            const size_t at = once.find(" colour ");
            if (at != std::string::npos)
                once.erase(at, 14);
            if (told.size() < 20000u && told.insert(once).second)
                log::printf("[sc3:letters] %s%s\n", line, modernUi() && fonts::on() ? "" : " [modern fonts off]");
        }

        // Modern fonts: a menu's underline (and its shadow) under a line drawn in the TrueType font is not drawn: the line
        // is drawn underlined with the font's own underline instead (fontsLabel), one object with its letters (the
        // game's bar, flat and without an outline, did not go with them).
        bool fontsBar(const GsMaterial &gs, const GsVertex *vertices, uint32_t count)
        {
            if (!fonts::on() || !modernUi() || twoD::scene() != kModeMenu || gs.texture || gs.frameSource >= 0 || count == 0u)
                return false;
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (y1 - y0 > 3.0f || x1 - x0 < 60.0f || x1 - x0 > 500.0f)
                return false;
            prune(g_fontsBars);
            g_fontsBars.push_back({x0, x1, y0, g_frames});
            prune(g_fontsLines);
            for (const FontsLine &line : g_fontsLines)
                if (under(g_fontsBars.back(), line))
                    return true;
            return false;
        }

        // Modern fonts (test), the round markers (sc3_markers.cpp): the weapon select's points, a fight's round pearls and the
        // arena map's markers drawn from our pictures in place of the game's (or the texture pack's), the draw's texture
        // coordinates carried over to ours. False (left to the game): another texture, a part of its page we do not draw,
        // or the option off.
        bool fontsMarker(GsMaterial &gs, const GsVertex *vertices, uint32_t count, std::vector<GsVertex> &out)
        {
            if (!fonts::on() || !modernUi() || !gs.texture || gs.frameSource >= 0 || count == 0u)
                return false;
            markers::Picture picture;
            if (!markers::find(*gs.texture, picture))
                return false;
            const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            out.assign(vertices, vertices + count);
            for (GsVertex &v : out)
            {
                const float q = v.q != 0.0f ? v.q : 1.0f;
                const float u = v.s / q * tw, t = v.t / q * th;
                // The draw's corners up to a texel outside the part (the game's own half-texel overlaps).
                if (u < picture.u0 - 1.0f || u > picture.u1 + 1.0f || t < picture.v0 - 1.0f || t > picture.v1 + 1.0f)
                    return false;
                v.s = (u - picture.u0) * picture.perTexel / 1024.0f * q;
                v.t = (t - picture.v0) * picture.perTexel / 1024.0f * q;
            }
            gs.texture = picture.texture;
            gs.tex0.tw = gs.tex0.th = 10u;
            gs.clamp = 1u | (1u << 2);
            gs.tex1 = (1u << 5) | (1u << 6);
            return true;
        }

        // Modern fonts (test, sc3_fonts.cpp), a fight's timer (its figures, the titles' big letters in the menus' page,
        // gold): drawn in Della Respira, as high as theirs on their foot, 1.375 as wide, centred where the game's are,
        // chiselled gold as the titles' steel (the comparison of 08/12, 2c), its strong halo round it; the infinite
        // time's sign too (EB Garamond's ∞, larger, chiselled). False (left to the game): another cell, or the option off.
        bool fontsTimer(GsMaterial &gs, const GsVertex *vertices, uint32_t count, std::vector<GsVertex> &out)
        {
            // Its figures gold, or red (its last 9 seconds blink gold and red: the page's red palette, 001340efc8000900 in
            // the draw list of 08/12; not the namco logo's e4).
            constexpr uint64_t kFontGold = 0x001340eff8000900ull, kFontRed = 0x001340efc8000900ull;
            if (!fonts::on() || !modernUi() || twoD::scene() != kFight || !gs.texture || (gs.texture->key != kFontGold && gs.texture->key != kFontRed) ||
                gs.frameSource >= 0 ||
                gs.prim.type != GS_PRIM_SPRITE || count < 2u || count > 8u || (count & 1u) != 0u)
                return false;
            const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            std::vector<std::pair<float, char32_t>> figures;
            float x0 = 1e9f, x1 = -1e9f, cellTop = 0.0f, perY = 0.0f;
            for (uint32_t i = 0; i + 1u < count; i += 2u)
            {
                const GsVertex &a = vertices[i], &b = vertices[i + 1u];
                const float qa = a.q != 0.0f ? a.q : 1.0f, qb = b.q != 0.0f ? b.q : 1.0f;
                const float ua = a.s / qa * tw, ub = b.s / qb * tw, va = a.t / qa * th, vb = b.t / qb * th;
                if (std::fabs(vb - va) < 30.0f) // not the big figures (46 high)
                    return false;
                const char32_t figure = fonts::timerLetter(std::min(ua, ub), std::min(va, vb));
                if (!figure)
                    return false;
                const GsVertex &foot = a.y >= b.y ? a : b;
                perY = std::fabs(b.y - a.y) / std::fabs(vb - va);
                cellTop = foot.y - (std::max(va, vb) - std::min(va, vb)) * perY;
                x0 = std::min(x0, std::min(a.x, b.x)), x1 = std::max(x1, std::max(a.x, b.x));
                if (figure != U'\uffff') // the infinite sign's right half (part of the cell before)
                    figures.push_back({std::min(a.x, b.x), figure});
            }
            std::sort(figures.begin(), figures.end());
            std::u32string text;
            for (const auto &f : figures)
                text.push_back(f.second);
            const bool sign = text == U"\u221e";
            const float sy = perY / 4.0f, sx = sy * (twoD::screenWide() ? kGameNarrow : 1.0f) * fonts::across(sign ? fonts::Face::TimerSign : fonts::Face::Timer);
            if (!(sy > 0.0f))
            {
                out.clear();
                return true;
            }
            // Their white rows 2 to 43.5 of the cell's 46: as high, their foot at 43.5 (1.1 times as high about their
            // middle, 45.6, reached the screen's top). The
            // infinite sign's middle on the game's (its row 24: EB Garamond's ∞ 26.3 above its baseline at its size).
            const float baseline = cellTop + (sign ? 50.3f : 43.5f) * perY;
            // Gold a little orange (250, 192, 96; 250, 205, 105 before, paler in the game: the comparison of 08/12, 3), its
            // slopes lit near white gold, the others half as light,
            // or red as the game's (240, 80, 72).
            const bool red = gs.texture->key == kFontRed;
            const fonts::Word *word = fonts::text(sign ? fonts::Face::TimerSign : fonts::Face::Timer, {fonts::Line{text, 0, 0, 0}}, false, false,
                                                  0xFFFFFFu | fonts::kTitleWorn | fonts::kTitleMarble | (red ? fonts::kTitleRed : fonts::kTitleGold));
            if (!word || !word->texture)
                return false;
            const float width = static_cast<float>(word->texture->width), height = static_cast<float>(word->texture->height);
            // Centred on the frame's join at its foot (where its two lower scrolls meet, the right one over the left: the
            // eye's middle), 3.5 of the figures' picture texels right of the game's (1.5 pixels at 1440 lines: the join at
            // 1281.5, the screen's middle at 1280; 08/12).
            const float nudge = 3.5f * sy * (twoD::screenWide() ? kGameNarrow : 1.0f) * fonts::across(fonts::Face::Timer);
            const float left = (x0 + x1) * 0.5f + nudge - (word->anchor + word->inkWidth * 0.5f) * sx, top = baseline - word->baseline * sy;
            GsVertex corner = vertices[0];
            corner.q = 1.0f;
            out.assign(2u, corner);
            out[0].x = left, out[0].y = top, out[0].s = 0.0f, out[0].t = 0.0f;
            out[1].x = left + width * sx, out[1].y = top + height * sy;
            gs.texture = word->texture;
            gs.tex0.tw = gs.tex0.th = 10u;
            out[1].s = width / 1024.0f, out[1].t = height / 1024.0f;
            gs.clamp = 1u | (1u << 2);
            gs.tex1 = (1u << 5) | (1u << 6);
            return true;
        }

        // With a draw list (SC3_2D_DUMP): each line our fonts draw, where the game drew it and where we
        // draw it, once per screen, text and place ([sc3:place]): the game's ink from x0 to x1 on its baseline (its
        // capitals' height when known), ours the same, and the gaps. What has moved, screen by screen, without captures.
        void placeNote(const char *face, const std::u32string &text, float gx0, float gx1, float gBase, float gCap, float ox0, float ox1,
                       float oBase, float oCap)
        {
            if (!g_dumping)
                return;
            static std::set<std::tuple<uint32_t, std::u32string, int, int>> told;
            if (told.size() >= 6000u || !told.insert({twoD::scene(), text, static_cast<int>(std::lround(gx0 / 4.0f)), static_cast<int>(std::lround(gBase / 4.0f))}).second)
                return;
            std::string utf8;
            for (char32_t c : text)
            {
                if (c < 0x80)
                    utf8 += static_cast<char>(c);
                else if (c < 0x800)
                    utf8 += static_cast<char>(0xC0 | (c >> 6)), utf8 += static_cast<char>(0x80 | (c & 0x3F));
                else if (c < 0x10000)
                    utf8 += static_cast<char>(0xE0 | (c >> 12)), utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), utf8 += static_cast<char>(0x80 | (c & 0x3F));
                else
                    utf8 += static_cast<char>(0xF0 | (c >> 18)), utf8 += static_cast<char>(0x80 | ((c >> 12) & 0x3F)),
                        utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), utf8 += static_cast<char>(0x80 | (c & 0x3F));
            }
            log::printf(
                         "[sc3:place] scene 0x%x %s \"%s\": game x %.1f..%.1f base %.1f cap %.1f | ours x %.1f..%.1f base %.1f cap %.1f | "
                         "left %+.1f right %+.1f middle %+.1f base %+.1f cap %+.1f\n",
                         twoD::scene(), face, utf8.c_str(), gx0 - kLeft, gx1 - kLeft, gBase - kTop, gCap, ox0 - kLeft, ox1 - kLeft, oBase - kTop, oCap,
                         ox0 - gx0, ox1 - gx1, (ox0 + ox1 - gx0 - gx1) * 0.5f, oBase - gBase, gCap > 0.0f ? oCap - gCap : 0.0f);
        }

        // Modern fonts (test, sc3_fonts.cpp), the mode menu and its books: a title (the big letters of the menus' page,
        // white: CHOIX DU MODE, a book's Solo; one draw of its sprites, a letter each, 46 texels high) drawn in Della
        // Respira (narrower, fuller, chiselled steel, the soft halo round it), its capitals as high as the game's, on the
        // game's baseline, centred where the game's letters are. Spaces: the inks 8 texels or more apart (0 to 3 in a
        // word, 17 between CHOIX and DU). False (left to the game): an accent (a small sprite, not read yet), a cell it
        // does not know, more than one line, or the option off.
        bool fontsTitle(GsMaterial &gs, const GsVertex *vertices, uint32_t count, std::vector<GsVertex> &out)
        {
            // A fight's titles (COMBAT 1, COMBATTRE!!, PARFAIT, VICTOIRE: the same big letters, the page's gold or blue
            // palette; 08/12): in their gold or blue (measured on the game's), without our halo (the game draws its own
            // shadow: the same sprites in the page's black palette, lower down, which then take our letters' shape; its
            // zoom, fade and blue echoes drawn by the game with our picture too).
            constexpr uint64_t kFightGold = 0x001340eff8000900ull, kFightBlue = 0x001340efe0000900ull, kFightShadow = 0x001340eff0000900ull;
            if (!fonts::on() || !modernUi() || !gs.texture || gs.frameSource >= 0)
                return false;
            const uint64_t page = gs.texture->key;
            // Every screen's big letters (09/12, from the draw list: the tournaments', the chronicle's, the missions', the
            // glossary's, the credits'): the page in any palette. Two styles: a fight's animated titles (a fight, the
            // chronicle's fights: gold f8, blue e0, their game's shadow f0 kept, taking our letters' shape, outlined) and
            // every other title, still (our soft halo, the game's dark copies left out). Their palette: f8 gold, e0 blue,
            // the others steel (the game's own tint on top: its vertices' colour).
            // (The character selection's title, CHOIX D'UN PERSONNAGE, is the dc palette: grey; its names f8, gold.)
            constexpr uint64_t kSelectGold = 0x001340efdc000900ull;
            const uint32_t scene = twoD::scene();
            const bool big = (page >> 32) == 0x001340efull;
            const bool fight = big && page != kFontPage && (scene == kFight || scene == 0x2Cu || scene == 0x10u);
            const bool select = big && !fight;
            (void)kSelectGold;
            if (!big || gs.prim.type != GS_PRIM_SPRITE || count < 2u || count > 128u || (count & 1u) != 0u)
                return false;
            const uint32_t palette = page == kFightGold || page == kFightShadow ? fonts::kTitleGold : page == kFightBlue ? fonts::kTitleBlue : 0u;
            const uint32_t colour = select ? 0xFFFFFFu | fonts::kTitleWorn | fonts::kTitleMarble | palette
                                           : 0xFFFFFFu | fonts::kTitleBare | fonts::kTitleWorn | fonts::kTitleMarble | fonts::kTitleOutlined | palette;
            const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            // A sprite one of the big letters' (46 high, above the menus' letters at 462), or not a title (an accent may
            // come first).
            {
                bool any = false;
                for (uint32_t i = 0; i + 1u < count && !any; i += 2u)
                {
                    const float q0 = vertices[i].q != 0.0f ? vertices[i].q : 1.0f, q1 = vertices[i + 1u].q != 0.0f ? vertices[i + 1u].q : 1.0f;
                    const float va = vertices[i].t / q0 * th, vb = vertices[i + 1u].t / q1 * th;
                    any = std::fabs(vb - va) >= 40.0f && std::max(va, vb) <= 462.0f;
                }
                if (!any)
                    return false;
            }
            // The character selection's name's dark copies (its shadow; the small letters' shadows, COSTUME 1's, left to
            // the game above): not drawn.
            if (select && (page == kFightShadow ||
                           ((vertices[0].rgba & 0xFFu) <= 0x20u && ((vertices[0].rgba >> 8) & 0xFFu) <= 0x20u && ((vertices[0].rgba >> 16) & 0xFFu) <= 0x20u)))
            {
                out.clear();
                return true;
            }
            auto why = [&](const char *reason)
            {
                g_fontsWhy = reason;
                if (g_dumping)
                    log::printf("[sc3:fonts] title draw of %u: %s\n", count, reason);
                return false;
            };
            struct Cell
            {
                float x0, inkLeft, inkRight, baseline, perX, perY;
                char32_t letter;
            };
            std::vector<Cell> cells;
            // The accents: drawn apart over their letter, from the foot of the page's row 7 (its cells' lower part, under
            // u v w x y: ¨ ~ ^ ` ´; 09/12, read on the page): their middle and their mark.
            std::vector<std::pair<float, char32_t>> accents;
            for (uint32_t i = 0; i + 1u < count; i += 2u)
            {
                const GsVertex &a = vertices[i], &b = vertices[i + 1u];
                const float qa = a.q != 0.0f ? a.q : 1.0f, qb = b.q != 0.0f ? b.q : 1.0f;
                const float ua = a.s / qa * tw, ub = b.s / qb * tw, va = a.t / qa * th, vb = b.t / qb * th;
                {
                    // An accent: a short sprite at the top of the page's row 8 (its cells 0 to 4: ¨ ~ ^ ` ´; the draw list's
                    // [201,369] the é of Combat VS avancé, 09/12).
                    const int column = static_cast<int>(std::floor((std::min(ua, ub) + std::max(ua, ub)) * 0.5f / 50.0f));
                    const float top = std::min(va, vb), foot = std::max(va, vb);
                    static const char32_t kMarks[] = {0x308, 0x303, 0x302, 0x300, 0x301};
                    if (top >= 8.0f * 46.0f - 4.0f && top <= 8.0f * 46.0f + 12.0f && column >= 0 && column < 5) // its whole cell drawn (46 high: RÉSULTAT, 09/12)
                    {
                        accents.push_back({(a.x + b.x) * 0.5f, kMarks[column]});
                        continue;
                    }
                    if (std::fabs(vb - va) < 40.0f)
                    {
                        static char where[96];
                        std::snprintf(where, sizeof(where), "a small sprite not read: u %.0f..%.0f v %.0f..%.0f", std::min(ua, ub), std::max(ua, ub), top, foot);
                        return why(where);
                    }
                }
                float inkLeft = 0.0f, inkRight = 0.0f;
                char32_t letter = fonts::titleLetter(std::min(ua, ub), std::min(va, vb), inkLeft, inkRight);
                if (!letter) // a little off its cell's corner (its texels' rounding): the nearest cell's
                    letter = fonts::titleLetter(1.0f + 50.0f * std::round((std::min(ua, ub) - 1.0f) / 50.0f),
                                                1.0f + 46.0f * std::round((std::min(va, vb) - 1.0f) / 46.0f), inkLeft, inkRight);
                if (!letter)
                {
                    static char where[96];
                    std::snprintf(where, sizeof(where), "a cell not read: u %.0f..%.0f v %.0f..%.0f", std::min(ua, ub), std::max(ua, ub), std::min(va, vb),
                                  std::max(va, vb));
                    return why(where);
                }
                const float perY = std::fabs(b.y - a.y) / std::fabs(vb - va), perX = std::fabs(b.x - a.x) / std::fabs(ub - ua);
                const float x0 = std::min(a.x, b.x);
                // The cell's baseline from the sprite's foot (the cell's 46th row).
                const GsVertex &foot = a.y >= b.y ? a : b;
                cells.push_back({x0, x0 + inkLeft * perX, x0 + inkRight * perX, foot.y - (46.0f - fonts::titleBaseline()) * perY, perX, perY, letter});
            }
            if (cells.empty())
                return why("no letter");
            // One line: its letters' baselines within a third of a cell (a g's or a p's sprite reaching lower: Magasin).
            for (const Cell &c : cells)
                if (std::fabs(c.baseline - cells.front().baseline) > 15.0f * c.perY)
                    return why("more than one line");
            std::sort(cells.begin(), cells.end(), [](const Cell &l, const Cell &r) { return l.x0 < r.x0; });
            // Each accent on the letter under its middle (the nearest): the letter and its mark as one (É, è, î from ı...).
            for (const auto &[x, mark] : accents)
            {
                Cell *best = nullptr;
                float far = 1e9f;
                for (Cell &c : cells)
                {
                    const float d = x < c.inkLeft ? c.inkLeft - x : x > c.inkRight ? x - c.inkRight : 0.0f;
                    if (d < far)
                        far = d, best = &c;
                }
                if (!best)
                    continue;
                static const std::pair<std::u32string, char32_t> kComposed[] = {
                    {U"A\u0300", U'À'}, {U"A\u0302", U'Â'}, {U"A\u0308", U'Ä'}, {U"E\u0300", U'È'}, {U"E\u0301", U'É'}, {U"E\u0302", U'Ê'},
                    {U"E\u0308", U'Ë'}, {U"I\u0302", U'Î'}, {U"I\u0308", U'Ï'}, {U"O\u0302", U'Ô'}, {U"O\u0308", U'Ö'}, {U"U\u0300", U'Ù'},
                    {U"U\u0302", U'Û'}, {U"U\u0308", U'Ü'}, {U"N\u0303", U'Ñ'}, {U"a\u0300", U'à'}, {U"a\u0302", U'â'}, {U"a\u0308", U'ä'},
                    {U"e\u0300", U'è'}, {U"e\u0301", U'é'}, {U"e\u0302", U'ê'}, {U"e\u0308", U'ë'}, {U"\u0131\u0302", U'î'}, {U"\u0131\u0308", U'ï'},
                    {U"i\u0302", U'î'}, {U"i\u0308", U'ï'}, {U"o\u0302", U'ô'}, {U"o\u0308", U'ö'}, {U"u\u0300", U'ù'}, {U"u\u0302", U'û'},
                    {U"u\u0308", U'ü'}, {U"n\u0303", U'ñ'}};
                const std::u32string pair{best->letter, mark};
                for (const auto &[from, to] : kComposed)
                    if (from == pair)
                        best->letter = to;
            }
            std::u32string text;
            for (size_t i = 0; i < cells.size(); ++i)
            {
                if (i > 0u && (cells[i].inkLeft - cells[i - 1u].inkRight) / cells[i - 1u].perX >= 8.0f)
                    text.push_back(U' ');
                text.push_back(cells[i].letter);
            }
            const float start = cells.front().inkLeft, end = cells.back().inkRight, baseline = cells.front().baseline;
            const float sy = cells.front().perY / 4.0f, sx = sy * (twoD::screenWide() ? kGameNarrow : 1.0f) * fonts::across(fonts::Face::Title);
            if (!(sy > 0.0f))
            {
                out.clear();
                return true;
            }
            // The game's titles' steel (its colours measured: sc3_fonts.cpp's kTitleRamp), or a fight's gold or blue.
            const fonts::Word *word = fonts::text(fonts::Face::Title, {fonts::Line{text, 0, 0, 0}}, false, false, colour);
            if (!word || !word->texture)
                return why("no picture");
            const float width = static_cast<float>(word->texture->width), height = static_cast<float>(word->texture->height);
            // Lower than the font (squash), about its capitals' middle: its baseline raised by half what they lost.
            const float squash = fonts::squash(fonts::Face::Title), syDrawn = sy * squash;
            // Their capitals' top where it was at 1.05 as high (their middle then on the game's: its capitals 38.5 high on
            // its baseline; checked against the game's, 08/12), stretched downward from it.
            const float cap = fonts::capHeight(fonts::Face::Title);
            const float raised = baseline - (38.5f + cap * 1.05f) * 0.5f * cells.front().perY + cap * squash * cells.front().perY;
            float left = (start + end) * 0.5f - (word->anchor + word->inkWidth * 0.5f) * sx, top = raised - word->baseline * syDrawn;
            // A fight's titles wider (the game's letters: 650 pixels for SIEGFRIED against our 410) and a little larger, about
            // their ink's middle and their capitals' (08/12, D).
            float drawnX = sx, drawnY = syDrawn;
            {
                // As wide as the game draws its own letters on this screen (the rule everywhere, 09/12): its cells' width
                // per texel against their height, as against the mode menu's (28.13 by 32.19 pixels a cell of 50 by 46
                // texels: our width there validated); the character selection's names drawn 1.32 as wide by the game.
                // A fight's titles also 1.1 as large (the selection's not: 827 by 100 pixels against the game's 744 by 91).
                constexpr float kMenuAspect = (28.13f / 50.0f) / (32.19f / 46.0f);
                // Measured on the game's own place; here the 2D already narrowed for a wide screen (3/4: the menu read 0.75).
                const float kFightWider = (cells.front().perX / cells.front().perY) / (kMenuAspect * (twoD::screenWide() ? 0.75f : 1.0f));
                if (g_dumping)
                    log::printf("[sc3:fonts] title %s: game's width %.3f of the menu's\n", fight ? "fight" : select ? "select" : "menu", kFightWider);
                const float kFightLarger = fight && scene == kFight ? 1.1f : 1.0f;
                const float midX = (start + end) * 0.5f, midY = raised - cap * squash * cells.front().perY * 0.5f;
                drawnX = sx * kFightWider * kFightLarger, drawnY = syDrawn * kFightLarger;
                left = midX + (left - midX) * kFightWider * kFightLarger, top = midY + (top - midY) * kFightLarger;
            }
            GsVertex corner = vertices[0];
            corner.q = 1.0f;
            out.assign(2u, corner);
            out[0].x = left, out[0].y = top, out[0].s = 0.0f, out[0].t = 0.0f;
            out[1].x = left + width * drawnX, out[1].y = top + height * drawnY;
            placeNote("title", text, start, end, baseline, 38.5f * cells.front().perY, left + word->anchor * drawnX,
                      left + (word->anchor + word->inkWidth) * drawnX, top + word->baseline * drawnY,
                      cap * squash * cells.front().perY * (drawnY / syDrawn));
            gs.texture = word->texture;
            gs.tex0.tw = gs.tex0.th = 10u;
            out[1].s = width / 1024.0f, out[1].t = height / 1024.0f;
            gs.clamp = 1u | (1u << 2);
            gs.tex1 = (1u << 5) | (1u << 6);
            return true;
        }

        // Modern fonts (test, sc3_fonts.cpp), the mode menu and its books: a line of the menus' font (one draw of its
        // page's sprites, a letter each, in front of the bands: a label, a book's list; its white letters or their black
        // shadow, the same cells) or of the help's (the help band's words, a book's description: a line or a paragraph a
        // draw; each drawn five times, four in black round the white) drawn in the TrueType fonts, one sprite on their
        // picture: their capitals as high as the game's, each line's baseline on the game's, its first letter's ink where
        // the game's first letter's ink starts (lists and paragraphs line up on their left as the game's). Each sprite's
        // letter read back from its cell. Spaces: the menus' font's inks 3 texels or more apart; the help's (each letter
        // as wide) a gap of an advance or more. False (left to the game): a cell it does not know, or the option off.
        bool fontsLabel(GsMaterial &gs, const GsVertex *vertices, uint32_t count, std::vector<GsVertex> &out)
        {
            constexpr uint64_t kFontShadow = 0x001340eff0000900ull; // the menus' page, black (the letters' shadow)
            constexpr uint64_t kHelpFont = 0x000020dfb8000300ull;  // the help's page
            if (g_dumping && gs.texture && gs.texture->key == kHelpFont && fonts::on())
                log::printf("[sc3:fonts] help draw: modern %d scene 0x%x prim %u n %u frame source %d\n", modernUi() ? 1 : 0, twoD::scene(),
                             static_cast<unsigned>(gs.prim.type), count, gs.frameSource);
            const uint32_t scene = twoD::scene();
            if (!fonts::on() || !modernUi() || !gs.texture || gs.frameSource >= 0 ||
                gs.prim.type != GS_PRIM_SPRITE ||
                count < 2u || count > 512u || (count & 1u) != 0u)
                return false;
            const bool help = gs.texture->key == kHelpFont;
            // The menus' page's small capitals (its rows from 696): the title screen's lines.
            bool caps = false;
            if (!help && count >= 2u)
            {
                const float th0 = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
                const float q0 = vertices[0].q != 0.0f ? vertices[0].q : 1.0f, q1 = vertices[1].q != 0.0f ? vertices[1].q : 1.0f;
                caps = std::min(vertices[0].t / q0, vertices[1].t / q1) * th0 >= 694.0f;
            }
            // Test (SC3_2D_DUMP, a draw list): why a font's draw is left to the game, or what was read.
            auto why = [&](const char *reason)
            {
                if (!g_fontsWhy)
                    g_fontsWhy = reason; // (a title's own reason kept: its draw tried as a title first)
                if (g_dumping)
                    log::printf("[sc3:fonts] %s draw of %u, tex %016llx: %s\n", help ? "help" : "menu", count,
                                 static_cast<unsigned long long>(gs.texture->key), reason);
                return false;
            };
            if (g_fontsIconsOnly)
                return why("an icon in a line (its letters ours, the icon the game's)");
            // Where each is written in the TrueType fonts: the small capitals on the title screen (a lone one, the logo's
            // ™, left to the game: part of the logo) and in a fight (PAUSE J1; the names, in the page's gold palette);
            // the menus' letters on the mode menu and its books (in front of their bands) and in a fight's pause menu
            // (its box's lines, 16.10 to 16.15 M: the move list's, from 16.15 M, left to the game); the help's on the
            // mode menu and its books.
            constexpr uint64_t kFontGold = 0x001340eff8000900ull; // the menus' page, gold (a fight's names, its timer)
            const uint64_t page = gs.texture->key;
            const uint32_t z = vertices[0].z;
            const bool pause = !caps && !help && scene == kFight && page == kFontPage && z >= 16100000u && z < kListDepth;
            // Every screen's too (09/12, from the draw list: the tournaments', the chronicle's, the missions', the glossary's,
            // the options'): the menus' letters and the small capitals in the page's white (c0), its black (f0, their
            // shadow) or the names' gold (f8), the help's everywhere; other palettes (coloured: COSTUME 1's pink…) left
            // to the game, their colour not known yet. A fight's still as before (its pause menu; its move list left).
            // The page's coloured palettes (their letters' colour read on the game's own page, textures/<id>.png of Test2D,
            // 09/12): ec pink (the character selection's COSTUME 1), d4 sky blue, e0 blue grey, c8 red.
            auto tintOf = [](uint64_t key) -> uint32_t
            {
                switch (key)
                {
                case 0x001340efec000900ull: return 0xBF76D3u;
                case 0x001340efd4000900ull: return 0xD8C38Bu;
                case 0x001340efe0000900ull: return 0xD4B6B0u;
                case 0x001340efc8000900ull: return 0x4548D1u;
                case 0x001340efe8000900ull: return 0xD7FFFFu; // pale yellow (the chronicle's Évaluation)
                case 0x001340effc000900ull: return 0x0077FFu; // orange (the credits')
                case 0x001340efdc000900ull: return 0xFFFFFFu; // white, a grey outline (the credits' blue: the draw's own colour)
                default: return 0u;
                }
            };
            const uint32_t tint = tintOf(page);
            const bool known = page == kFontPage || page == kFontShadow || page == kFontGold || tint != 0u;
            // (A fight's small capitals in black, f0: the names' shadows, as ours since 09/12: the game's black letters were
            // left under our gold ones.)
            if (caps ? !((count > 2u || scene != kTitleScreen) && known && (scene != kFight || page == kFontPage || page == kFontGold || page == kFontShadow))
                     : help ? false
                            : scene == kFight ? !(pause || known) // a fight's: all (its move list too: A B K…, 09/12)
                                              : !known)
            {
                if (!g_fontsWhy)
                    g_fontsWhy = !known ? "palette not known (its colour)" : caps && count <= 2u ? "a lone small capital (the title's TM)" : "left to the game on this screen";
                return false;
            }
            const fonts::Face face = help ? fonts::Face::Help : caps ? fonts::Face::Caps : fonts::Face::Menu;
            // The help's four black copies round its white letters (the game's outline: with BIZ UDMincho's strokes, a
            // thick black halo): not drawn, the font's own thin outline instead (sc3_fonts.cpp).
            if (help && (vertices[0].rgba & 0x00FFFFFFu) == 0u)
            {
                out.clear();
                return true;
            }
            const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
            struct Cell
            {
                float x0, top, perX, perY, inkLeft, inkRight, baseline;
                char32_t letter;
                bool onBaseline;
            };
            std::vector<Cell> cells;
            for (uint32_t i = 0; i + 1u < count; i += 2u)
            {
                const GsVertex &a = vertices[i], &b = vertices[i + 1u];
                const float qa = a.q != 0.0f ? a.q : 1.0f, qb = b.q != 0.0f ? b.q : 1.0f;
                const float ua = a.s / qa * tw, ub = b.s / qb * tw, va = a.t / qa * th, vb = b.t / qb * th;
                // A sprite without texels (the help's lines begin with one, 5 wide and 2 high, reading texel 0, 0:
                // nothing drawn): left out.
                if (std::fabs(ub - ua) < 1.0f || std::fabs(vb - va) < 1.0f)
                    continue;
                const float perY = std::fabs(b.y - a.y) / std::fabs(vb - va), perX = std::fabs(b.x - a.x) / std::fabs(ub - ua);
                const float x0 = std::min(a.x, b.x), uLeft = std::min(ua, ub), vTop = std::min(va, vb);
                const GsVertex &foot = a.y >= b.y ? a : b;
                const float vFoot = std::max(va, vb), yTop = foot.y - (vFoot - vTop) * perY;
                Cell c{x0, yTop, perX, perY, x0, x0, 0.0f, 0, false};
                if (help)
                {
                    float left = 0.0f, right = 0.0f, inkFoot = 0.0f;
                    c.letter = fonts::helpLetter((ua + ub) * 0.5f, (va + vb) * 0.5f, left, right, inkFoot);
                    if (!c.letter)
                    {
                        static char where[96];
                        std::snprintf(where, sizeof(where), "a cell not read: u %.0f..%.0f v %.0f..%.0f", ua, ub, va, vb);
                        return why(where);
                    }
                    if (c.letter != U' ' && right > left)
                    {
                        c.inkLeft = x0 + (left - uLeft) * perX, c.inkRight = x0 + (right - uLeft) * perX;
                        // The line's baseline from its sprites' top (the game draws a line's sprites at one height, its
                        // lines 20 apart): its capitals' foot 17.5 texels below it (the H's, row 0: 19, its sprite from 1.5).
                        // Taken from each letter's own foot in the page (rows 20.48 apart, its sprites 20: half a texel off
                        // and more, by its row), a paragraph's lines came out 64 then 62 pixels apart, a line moved with
                        // its letters (08/12).
                        c.baseline = yTop + 17.5f * perY;
                        c.onBaseline = true;
                        (void)inkFoot;
                    }
                }
                else if (caps)
                {
                    float inkLeft = 0.0f, inkRight = 0.0f;
                    c.letter = fonts::capsLetter(uLeft, vTop, inkLeft, inkRight);
                    if (!c.letter)
                    {
                        static char where[96];
                        std::snprintf(where, sizeof(where), vTop >= 810.0f ? "an icon (a move's button: u %.0f v %.0f)" : "a cell not read: u %.0f v %.0f", uLeft, vTop);
                        return why(where);
                    }
                    // The note before a music's name (♪CONFRONTATION): not drawn with our fonts (the game's sprite clashed
                    // with our letters), the name alone.
                    if (c.letter == U'♪')
                        continue;
                    // An icon our font lacks: left to the game (drawn after the line), the line's letters ours.
                    if (c.letter == U'○' || c.letter == U'△' || c.letter == U'☆' || c.letter == U'★' || c.letter == U'♀' || c.letter == U'♂')
                    {
                        g_fontsIcons.push_back(i), g_fontsIcons.push_back(i + 1u);
                        continue;
                    }
                    // Its figures each as wide as the others, in the middle of their cells (the 1 from column 4): their
                    // inks taken as wide as an 0's (1 to 13), a narrow one's gaps taken for spaces (PAUSE J 1).
                    if (c.letter >= U'0' && c.letter <= U'9')
                        inkLeft = std::min(inkLeft, 1.0f), inkRight = std::max(inkRight, 13.0f);
                    const float cellTop = 696.0f + 20.0f * std::round((vTop - 696.0f) / 20.0f);
                    c.top = foot.y - (vFoot - cellTop) * perY;
                    c.inkLeft = x0 + inkLeft * perX, c.inkRight = x0 + inkRight * perX;
                    c.baseline = c.top + fonts::capsBaseline() * perY;
                    c.onBaseline = true;
                }
                else
                {
                    float inkLeft = 0.0f, inkRight = 0.0f;
                    c.letter = fonts::menuLetter(uLeft, vTop);
                    // An icon of the page (an arrow, a button, ◀ ▶ of the chronicle: a cell with ink, no letter): the game's,
                    // drawn after the line, its letters ours (09/12).
                    if (!c.letter && fonts::menuInk(uLeft, vTop, inkLeft, inkRight))
                    {
                        g_fontsIcons.push_back(i), g_fontsIcons.push_back(i + 1u);
                        continue;
                    }
                    if (!c.letter || !fonts::menuInk(uLeft, vTop, inkLeft, inkRight))
                    {
                        static char where[96];
                        std::snprintf(where, sizeof(where), "a cell not read: u %.0f v %.0f", uLeft, vTop);
                        return why(where);
                    }
                    // The cell's top (row 462 + 26 n) from the sprite's foot: the label's letters are made a line taller
                    // at their top (wide2d), their foot is as the game put it.
                    const float cellTop = 462.0f + 26.0f * std::round((vTop - 462.0f) / 26.0f);
                    c.top = foot.y - (vFoot - cellTop) * perY;
                    c.inkLeft = x0 + inkLeft * perX, c.inkRight = x0 + inkRight * perX;
                    c.baseline = c.top + fonts::cellBaseline() * perY;
                    c.onBaseline = true;
                }
                cells.push_back(c);
            }
            if (cells.empty())
                return why(g_fontsIcons.empty() ? "no letter" : "a game icon alone (not a letter)");
            // Its lines (the help's paragraphs: tops within 8 of each other), top to bottom, each left to right.
            std::sort(cells.begin(), cells.end(), [](const Cell &l, const Cell &r) { return l.top < r.top; });
            std::vector<std::vector<Cell>> rows;
            for (const Cell &c : cells)
            {
                if (rows.empty() || c.top - rows.back().front().top > 8.0f)
                    rows.emplace_back();
                rows.back().push_back(c);
            }
            struct Placed
            {
                std::u32string text;
                float start = 0.0f, baseline = 0.0f, end = 0.0f;
            };
            std::vector<Placed> lines;
            for (std::vector<Cell> &row : rows)
            {
                std::sort(row.begin(), row.end(), [](const Cell &l, const Cell &r) { return l.x0 < r.x0; });
                // The help's advance: the middle one of its letters' (nearly every letter as wide; an apostrophe
                // narrower: the nearest two, taken for it, made a space of every other gap).
                float advance = 1e9f;
                {
                    std::vector<float> steps;
                    for (size_t i = 1; i < row.size(); ++i)
                        if (row[i].x0 - row[i - 1u].x0 > 1.0f)
                            steps.push_back(row[i].x0 - row[i - 1u].x0);
                    if (!steps.empty())
                    {
                        std::nth_element(steps.begin(), steps.begin() + steps.size() / 2, steps.end());
                        advance = steps[steps.size() / 2];
                    }
                }
                Placed line;
                std::vector<float> feet;
                bool started = false;
                for (size_t i = 0; i < row.size(); ++i)
                {
                    if (i > 0u)
                    {
                        if (help)
                        {
                            // Its space narrower than a letter (a letter 11 to 14 apart, 12 the usual; with a space 18 to 20):
                            // a space from 1.35 advances, one more for each 0.6 of an advance beyond.
                            const float step = row[i].x0 - row[i - 1u].x0;
                            const int gaps = step >= 1.35f * advance ? std::max(1, static_cast<int>(std::lround((step - advance) / (0.6f * advance)))) : 0;
                            for (int g = 0; g < gaps && g < 8; ++g)
                                line.text.push_back(U' ');
                        }
                        // The small capitals: inks 0 to 2 apart in a word, 7 to 15 with a space: from 4.
                        else if ((row[i].inkLeft - row[i - 1u].inkRight) / row[i - 1u].perX >= (caps ? 4.0f : fonts::spaceGap()))
                            line.text.push_back(U' ');
                    }
                    line.text.push_back(row[i].letter);
                    if (row[i].letter != U' ')
                    {
                        if (!started)
                            line.start = row[i].inkLeft, started = true;
                        line.end = row[i].inkRight;
                    }
                    if (row[i].onBaseline)
                        feet.push_back(row[i].baseline);
                }
                // Trailing and leading spaces left out (the line placed by its first letter's ink).
                while (!line.text.empty() && line.text.back() == U' ')
                    line.text.pop_back();
                size_t lead = 0;
                while (lead < line.text.size() && line.text[lead] == U' ')
                    ++lead;
                line.text.erase(0, lead);
                if (line.text.empty() || !started)
                    continue;
                // Its baseline: the middle one of its letters' feet (those that stand on it).
                if (feet.empty())
                    feet.push_back(row.front().top + 15.0f * row.front().perY);
                std::nth_element(feet.begin(), feet.begin() + feet.size() / 2, feet.end());
                line.baseline = feet[feet.size() / 2];
                lines.push_back(std::move(line));
            }
            if (lines.empty())
                return why("no line");
            const Cell &first = cells.front();
            // At the font's own shape on the screen (the 16:9 picture's square: kGameNarrow across for one down), not
            // the game's letters' (drawn narrower still by the 2D's rules, to fit their wide letters in their bands).
            const float sy = first.perY / 4.0f, sx = sy * (twoD::screenWide() ? kGameNarrow : 1.0f); // the pictures' scale (4)
            // Folded to nothing by the 2D's rules (a line hidden: the title's after START): nothing drawn.
            if (!(sy > 0.0f))
            {
                out.clear();
                return true;
            }
            // The leftmost line's start (a paragraph's lines start where the game's do), the first line's baseline.
            float start = lines.front().start, baseline = lines.front().baseline;
            for (const Placed &l : lines)
                start = std::min(start, l.start);
            uint32_t alpha = (vertices[0].rgba >> 24) & 0xFFu;
            bool shadow = false, underlined = false;
            float shadowShift = 0.0f; // the shadow moved by (a right-aligned line's end moved with it)
            // The small capitals' black copies too (09/12: a line's on the loading screens, the game's own left under ours),
            // outside a fight: as the menus', our soft shadow.
            if (!help)
            {
                // Underlined when the game draws its underline under it (this frame or the last).
                shadow = gs.texture->key == kFontShadow;
                FontsLine line{start, lines.front().end, baseline, first.perY, g_frames, lines.front().text, shadow};
                prune(g_fontsBars);
                for (const FontsBar &bar : g_fontsBars)
                    underlined = underlined || under(bar, line);
                prune(g_fontsLines);
                // The shadow (the chosen line's, black): the game's is 4 to 6 pixels right and 2 to 3 lower, at 44 %.
                // With the TrueType font's thinner strokes (1.5 pixels) it stood apart, a second copy of the line beside it: put 1.5
                // right and 1.1 lower than its line (its letters drawn this frame or the last, the same text, within 10
                // and 8), a quarter black, its edge softened (sc3_fonts.cpp).
                if (shadow)
                {
                    const FontsLine *lit = nullptr;
                    for (const FontsLine &l : g_fontsLines)
                        if (!l.shadow && l.text == line.text && std::fabs(start - l.x0) <= 10.0f && std::fabs(baseline - l.baseline) <= 8.0f &&
                            (!lit || l.frame > lit->frame))
                            lit = &l;
                    const float was = start;
                    start = (lit ? lit->x0 : start - 4.0f) + 1.5f;
                    shadowShift = start - was;
                    baseline = (lit ? lit->baseline : baseline - 3.0f) + 1.1f;
                    alpha = 0x20u;
                }
                g_fontsLines.push_back(line);
            }
            // The page's symbols our fonts lack: as letters where they have one (Ⅲ as III, 【】 as [ ], ✕ as ×); the
            // others (○ △ ☆ ★ ♀ ♂ ♪, icons in a line) leave the line to the game.
            for (Placed &l : lines)
            {
                std::u32string t;
                for (char32_t c : l.text)
                {
                    if (c == U'Ⅲ')
                        t += U"III";
                    else if (c == U'【')
                        t += U'[';
                    else if (c == U'】')
                        t += U']';
                    else if (c == U'✕')
                        t += U'×';
                    else if (c == U'○' || c == U'△' || c == U'☆' || c == U'★' || c == U'♀' || c == U'♂' || c == U'♪')
                        return why("a symbol our font lacks (an icon in the line)");
                    else
                        t += c;
                }
                l.text = t;
            }
            // Each line's place in the picture: its start from the leftmost line's, its baseline from the first's.
            const float leftmost = lines.size() > 1u ? start : lines.front().start;
            std::vector<fonts::Line> picture;
            // The small capitals keep the game's line's width (its letters spaced as the game spaced them: the title's
            // APPUYEZ widely), the others the font's own.
            for (const Placed &l : lines)
                picture.push_back({l.text, static_cast<int>(std::lround((l.start - leftmost) / sx)),
                                   static_cast<int>(std::lround((l.baseline - lines.front().baseline) / sy)),
                                   caps && scene == kTitleScreen ? static_cast<int>(std::lround((l.end - l.start) / sx)) : 0});
            // The pause menu's lines as sentences (the game's capitals: JEU RAPIDE, Jeu rapide), as the menus' are;
            // the names in their gold (measured on the game's: 222, 210, 92 on the screen).
            if (pause)
                for (fonts::Line &l : picture)
                    l.text = fonts::sentenceCase(l.text);
            // The names' gold: the game's (224, 213, 93 on the screen) lighter at their top (244, 234, 130), deeper at their
            // foot (198, 168, 58).
            const bool gold = page == kFontGold;
            const fonts::Word *word = fonts::text(face, picture, shadow, underlined, gold ? 0x82EAF4u : tint ? tint : 0xFFFFFFu, gold ? 0x3AA8C6u : ~0u);
            if (!word || !word->texture)
                return why("no picture");
            if (g_dumping)
                for (const fonts::Line &l : picture)
                {
                    std::string utf8;
                    for (char32_t c : l.text)
                    {
                        if (c < 0x80)
                            utf8 += static_cast<char>(c);
                        else if (c < 0x800)
                            utf8 += static_cast<char>(0xC0 | (c >> 6)), utf8 += static_cast<char>(0x80 | (c & 0x3F));
                        else
                            utf8 += static_cast<char>(0xE0 | (c >> 12)), utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), utf8 += static_cast<char>(0x80 | (c & 0x3F));
                    }
                    log::printf("[sc3:fonts] %s: \"%s\" at %d,%d, picture %ux%u\n", help ? "help" : "menu", utf8.c_str(), l.dx, l.dy,
                                 word->texture->width, word->texture->height);
                }
            const float width = static_cast<float>(word->texture->width), height = static_cast<float>(word->texture->height);
            // The pause menu's lines (centred in their box by the game, shorter as sentences): on the game's line's
            // middle.
            // A fight's small capitals (the names: their letters spaced as the font's, longer than the game's): on the
            // game's line's side, the left one's start, the right one's end (player 2's, right of the screen's middle).
            const bool rightSide = caps && scene == kFight && (lines.front().start + lines.front().end) * 0.5f > kCentreX;
            const float left = pause      ? (lines.front().start + lines.front().end) * 0.5f - (word->anchor + word->inkWidth * 0.5f) * sx
                               : rightSide ? lines.front().end + shadowShift - (word->anchor + word->inkWidth) * sx
                                           : start - word->anchor * sx;
            // The help's capitals as high in the game's line as the game's (its band's, its box's middle): its font's
            // smaller (12.15 texels against the game's 15), on the game's baseline its capitals' middle stood 1.425 texels
            // low (5 pixels at 1440 lines in the help band): raised by half the difference. The mode menu's description box
            // (its lines from x 114, 338 to 402 down; x 166 on the 16:9 screen, as placed): 1.2 more, the game's own lines low in it (4 pixels; 08/12).
            float raise = 0.0f;
            if (help)
            {
                raise = (15.0f - fonts::capHeight(fonts::Face::Help)) * 0.5f;
                if (scene == kModeMenu && start - kLeft < 200.0f && baseline - kTop > 330.0f && baseline - kTop < 405.0f)
                    raise += 1.2f;
            }
            const float top = baseline - raise * first.perY - word->baseline * sy;
            GsVertex corner = vertices[0];
            corner.q = 1.0f;
            corner.rgba = (corner.rgba & 0x00FFFFFFu) | (alpha << 24);
            out.assign(2u, corner);
            out[0].x = left, out[0].y = top, out[0].s = 0.0f, out[0].t = 0.0f;
            out[1].x = left + width * sx, out[1].y = top + height * sy;
            if (!shadow)
                placeNote(help ? "text" : caps ? "small caps" : "menus", lines.front().text, lines.front().start, lines.front().end,
                          lines.front().baseline, help ? 15.0f * first.perY : 0.0f, left + word->anchor * sx, left + (word->anchor + word->inkWidth) * sx,
                          top + word->baseline * sy, fonts::capHeight(face) * first.perY);
            // The picture's own size: its texels counted in a page of 1024 (the GS's largest), clamped at its edges,
            // sampled smoothly (its levels, below).
            gs.texture = word->texture;
            gs.tex0.tw = gs.tex0.th = 10u;
            out[1].s = width / 1024.0f, out[1].t = height / 1024.0f;
            gs.clamp = 1u | (1u << 2);
            gs.tex1 = (1u << 5) | (1u << 6);
            return true;
        }
    }

    void keyed(uint64_t key, const GsMaterial &material, const GsVertex *vertices, uint32_t count)
    {
        if (material.dropped)
        {
            keyedTouch(key);
            return;
        }
        KeyedBatch batch;
        g_descThis = false;
        GsMaterial gs = material;
        // A context 2 draw where the game moved context 2's XYOFFSET (the weapon effects' panel, laid out about its own
        // origin): moved as the GS would, its coordinates minus that offset against context 1's (the window draws all in
        // context 1's frame: the panel came out 160 pixels right and 94 down, its icons behind the wall).
        static std::vector<GsVertex> moved;
        if (material.prim.ctxt && material.frameSource < 0)
        {
            float dx = 0.0f, dy = 0.0f;
            twoD::contextOffset(dx, dy);
            if (dx != 0.0f || dy != 0.0f)
            {
                moved.assign(vertices, vertices + count);
                for (GsVertex &v : moved)
                    v.x -= dx, v.y -= dy;
                vertices = moved.data();
            }
        }
        // The character select's 2D in context 1 where the game moved the origin (ScreenOffset with 0x4000: the weapon
        // select, its weapon moved left): moved with it, as the GS would (a weapon's effects, its feathers, sparks and
        // trails, stayed in the middle, away from their weapon).
        if (!material.prim.ctxt && !material.sceneSpace && material.frameSource < 0 && twoD::scene() == 0xBu && twoD::screenWide())
        {
            float ox = 0.0f, oy = 0.0f;
            meshes::gifOffset(ox, oy);
            if (ox != 0.0f || oy != 0.0f)
            {
                moved.assign(vertices, vertices + count);
                for (GsVertex &v : moved)
                    v.x += ox, v.y += oy;
                vertices = moved.data();
            }
        }
        dumpOne(material, vertices, count);
        // The fonts' draw list, whatever path the draw takes: a draw of the font pages that ends before the fonts' place
        // (drawn by another rule: the loading word, CHARGEMENT) told as such (09/12: it was missing from the draw list).
        struct FontsWatch
        {
            const GsMaterial &material;
            const GsVertex *vertices;
            uint32_t count;
            bool reached = false;
            ~FontsWatch()
            {
                if (!reached && material.texture && ((material.texture->key >> 32) == 0x001340efull || (material.texture->key >> 32) == 0x000020dfull))
                {
                    g_fontsWhy = "drawn by another rule (its draw never came to the fonts)";
                    fontsReleve(material, vertices, count, false);
                }
            }
        } fontsWatch{material, vertices, count};
        // An episode's backdrop (the open book, the whole screen): it has a hole where the map's window was (see-through,
        // the book drawn in it). The window made shorter from its top (wideRules), the hole's top showed black: that part
        // of it (the window's old top to its new one, across the window) drawn again, its texture's alpha left out (the
        // book as drawn there), after it. The rest of the hole stays see-through (the map shows in it).
        static std::vector<GsVertex> holeTop;
        holeTop.clear();
        if (twoD::screenWide() && twoD::wide2d() > 0.0f && twoD::scene() == kFight && (g_episodeNow || g_episodeBefore) && material.texture &&
            material.frameSource < 0 && count >= 3u)
        {
            size_t a = 0, b = 0, c = 0, d = 0;
            for (size_t i = 1; i < count; ++i)
            {
                if (vertices[i].x < vertices[a].x) a = i;
                if (vertices[i].x > vertices[b].x) b = i;
                if (vertices[i].y < vertices[c].y) c = i;
                if (vertices[i].y > vertices[d].y) d = i;
            }
            const float x0 = vertices[a].x, x1 = vertices[b].x, y0 = vertices[c].y, y1 = vertices[d].y;
            if (x0 <= kLeft + 1.0f && x1 >= kRight - 1.0f && y0 <= kTop + 1.0f && y1 >= kTop + 447.0f)
            {
                constexpr float kHoleX0 = 128.0f, kHoleX1 = 512.0f, kHoleY0 = 36.0f, kHoleY1 = 236.0f;
                const float across = std::pow(0.75f, twoD::wide2d());
                const float windowTop = kTop + kHoleY1 - (kHoleY1 - kHoleY0) * across;
                const float sx = (vertices[b].s / vertices[b].q - vertices[a].s / vertices[a].q) / (x1 - x0);
                const float ty = (vertices[d].t / vertices[d].q - vertices[c].t / vertices[c].q) / (y1 - y0);
                const float s0 = vertices[a].s / vertices[a].q, t0 = vertices[c].t / vertices[c].q;
                const auto corner = [&](float x, float y) {
                    GsVertex v = vertices[0];
                    v.x = x, v.y = y, v.q = 1.0f;
                    v.s = s0 + (x - x0) * sx;
                    v.t = t0 + (y - y0) * ty;
                    return v;
                };
                // 2 lines past the hole's sides and top: its edge, half see-through, showed the black under it as a thin
                // line (the backdrop's picture there drawn again as it is).
                constexpr float kPast = 2.0f;
                const GsVertex tl = corner(kLeft + kHoleX0 - kPast, kTop + kHoleY0 - kPast), tr = corner(kLeft + kHoleX1 + kPast, kTop + kHoleY0 - kPast);
                const GsVertex bl = corner(kLeft + kHoleX0 - kPast, windowTop), br = corner(kLeft + kHoleX1 + kPast, windowTop);
                holeTop = {tl, tr, bl, tr, br, bl};
            }
        }
        // The gallery's help band (and the Glossary's, scene 0x30, alike: an opaque black band): drawn opaque there, see-through on every
        // other screen (the screen under it shows dimmed).
        static std::vector<GsVertex> seeThrough;
        bool late = false;
        const bool wideScreen = twoD::screenWide();
        if (wideScreen && (twoD::scene() == kGallery || twoD::scene() == kGlossary) && !material.texture && material.frameSource < 0 && count > 0u)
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
        // Modern, the Chronicle's map screens and its data screen (load, save: the wall): the help band drawn before the 3D, its depth written: the field failed the
        // depth test under it (a flat grey band, opaque at any alpha). Drawn last (drawLate), as the gallery's, its words and
        // buttons after it (below).
        if (wideScreen && modernUi() && (twoD::scene() == kChronicleMap || twoD::scene() == kChronicleData) && !material.texture &&
            material.frameSource < 0 && count > 0u &&
            vertices[0].z == kGalleryHelpDepth)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (x0 <= kLeft + 2.0f && x1 >= kRight - 2.0f && y0 - kTop >= 360.0f && y1 - kTop <= 448.5f && y1 - y0 <= 80.0f)
                late = true;
        }
        // Modern: a band at the screen's foot the game draws opaque (the fight's slow-motion band, ALPHA 0x2A) see-through
        // as the reference's (its alpha 0x55, set afterwards by the band's rule; opaque still where that rule leaves it).
        if (wideScreen && modernUi() && !material.texture && material.frameSource < 0 && count > 0u && (!gs.prim.abe || gs.alpha == 0x2au))
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (x0 <= kLeft + 2.0f && x1 >= kRight - 2.0f && y0 - kTop >= 400.0f && y1 - kTop >= 446.0f && y1 - kTop <= 448.5f &&
                vertices[0].z >= 2000000u)
            {
                gs.prim.abe = true;
                gs.alpha = 0x44u; // (source - frame) x source alpha + frame
            }
        }
        // Modern, a fight's timer (its digits, the gold font, in their crest at the screen's top middle): the game adds them
        // to the screen (ALPHA 0x48: source x its alpha + frame), the crest and the stage showing through. Blended as
        // the other words instead (0x44): the digits fully opaque, their crest as it was.
        if (wideScreen && modernUi() && twoD::scene() == kFight && material.texture && material.texture->key == 0x001340eff8000900ull &&
            material.frameSource < 0 && gs.prim.abe && gs.alpha == 0x48u && count > 0u)
        {
            float x0 = vertices[0].x, x1 = x0, y1 = vertices[0].y;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y1 = std::max(y1, vertices[i].y);
            if (y1 - kTop <= 60.0f && x0 >= kCentreX - 60.0f && x1 <= kCentreX + 60.0f)
                gs.alpha = 0x44u; // (source - frame) x source alpha + frame
        }
        // The move list's backdrop (flat, the list's size, at 16.15 M): the game draws it see-through black at every
        // corner, unseen here. Given the PS2's colour (PCSX2: a near-black, a little blue), 70 % opaque. It is drawn after the
        // rows' grounds (dark, see-through), nearer: it fails the depth test under them. Each row's ground is given the
        // PS2's look there instead (a dark navy, opaque).
        constexpr uint32_t kListGround = 0x5A0d0908u, kRowGround = 0x80140b0au, kRowAlpha = 0x56u, kListFrameLine = 0x809f7f7fu;
        static std::vector<GsVertex> listGround;
        if (twoD::scene() == kFight && !material.texture && material.frameSource < 0 && count > 0u && vertices[0].z >= kListDepth &&
            vertices[0].z < kListDepthEnd && (material.alpha == 0x44u || material.alpha == 0x2au))
        {
            bool row = true;
            for (uint32_t i = 0; i < count && row; ++i)
                row = vertices[i].rgba == (kRowAlpha << 24);
            // The frame's thin grey-violet lines (2 wide, round the list): in the backdrop's colour, unseen on it.
            bool frameLine = true;
            for (uint32_t i = 0; i < count && frameLine; ++i)
                frameLine = vertices[i].rgba == kListFrameLine;
            if (row || frameLine)
                g_listPartNow = true;
            if (frameLine)
            {
                listGround.assign(vertices, vertices + count);
                for (GsVertex &v : listGround)
                    v.rgba = kListGround;
                vertices = listGround.data();
            }
            if (row)
            {
                const uint32_t colour = kRowGround;
                listGround.assign(vertices, vertices + count);
                for (GsVertex &v : listGround)
                    v.rgba = colour;
                vertices = listGround.data();
            }
        }
        if (twoD::scene() == kFight && !material.texture && material.frameSource < 0 && count >= 3u && count <= 6u &&
            vertices[0].z >= kListDepth && vertices[0].z < kListDepthEnd)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            bool clear = true;
            for (uint32_t i = 0; i < count; ++i)
            {
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
                clear = clear && vertices[i].rgba == 0u;
            }
            if (clear && x1 - x0 >= 500.0f && y1 - y0 >= 380.0f)
            {
                listGround.assign(vertices, vertices + count);
                for (GsVertex &v : listGround)
                    v.rgba = kListGround;
                vertices = listGround.data();
            }
        }
        // A menu's underline and its shadow (flat, two pixels high): drawn after the words' shadows (drawLate). The words'
        // shadows are drawn after it at its depth, a few pixels below the words: over the line (the texture pack's shadows
        // reach further down than the PS2's).
        if (wideScreen && material.frameSource < 0 && count > 0u)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (material.texture && material.texture->key == kShadowFont)
                g_shadowsNow.push_back({x0, x1, y0, y1, vertices[0].z});
            // Also the black wipe's strips (flat, the screen's width, 22 high, at 16.7 M: after a Chronicle's fight against
            // several, the result's frame, drawn last, came over the black).
            else if (!material.texture && ((x1 - x0 >= 100.0f && y1 - y0 >= 30.0f) || (x1 - x0 >= 500.0f && y1 - y0 >= 10.0f)))
                g_coversNow.push_back({x0, x1, y0, y1, vertices[0].z});
            if (!material.texture && y1 - y0 <= 3.0f && x1 - x0 >= 60.0f && x1 - x0 <= 500.0f)
            {
                // Not when a box nearer than it covers it (World Competition's message over its menu: drawn last, the
                // underline crossed the message).
                bool covered = false;
                for (const Shadow &c : g_coversBefore)
                    if (c.z > vertices[0].z && c.x0 < x1 && c.x1 > x0 && c.y0 <= y0 && c.y1 >= y1)
                        covered = true;
                for (const Shadow &o : g_shadowsBefore)
                    if (!covered && o.z == vertices[0].z && o.x0 < x1 && o.x1 > x0 && o.y0 < y1 && o.y1 > y0)
                    {
                        late = true;
                        break;
                    }
            }
        }
        // While a film plays, the words (its subtitles): drawn after the film's picture (drawLate), which the window puts
        // over the frame (the film shook otherwise): they were under it, unseen. Not the title's (a skipped intro still
        // shows a few frames once the title has begun: its PRESS START came over the film; under it, unseen).
        if (g_film && twoD::scene() != kTitleScreen && material.texture && material.frameSource < 0 &&
            ((material.texture->key >> 32) == 0x001340efull || (material.texture->key >> 32) == 0x000020dfull))
            late = true;
        // The band's words and buttons (the gallery's 2D at the band's depth and nearer): drawn after it (drawLate), as
        // its depth did not keep them in front (they came out dimmed under it).
        if (wideScreen && (twoD::scene() == kGallery || twoD::scene() == kGlossary) && material.texture && material.frameSource < 0 && count > 0u &&
            vertices[0].z >= kGalleryHelpDepth)
            late = true;
        // Modern, the Chronicle's map screens: the band's words and buttons (at its depth and nearer, on it) after it (by
        // their place as the game drew them: at 420 and below, none were).
        if (wideScreen && modernUi() && (twoD::scene() == kChronicleMap || twoD::scene() == kChronicleData) && material.texture &&
            material.frameSource < 0 && count > 0u && vertices[0].z >= kGalleryHelpDepth)
        {
            float y0 = vertices[0].y;
            for (uint32_t i = 1; i < count; ++i)
                y0 = std::min(y0, vertices[i].y);
            // As the game placed them (the band's rules come after): its words and buttons from 380 down.
            if (y0 - kTop >= 380.0f)
                late = true;
        }
        // Modern: a box's frame (edges, corners and ornaments, at 16.32 and 16.45 M, nearer than its blue box at 16.19 M)
        // came out behind the box (the Chronicle's fight result's title, the options' brightness and screen position
        // pages): drawn after it (drawLate). In a fight, the result's title only (the move list's frame is this texture).
        // Not when a box nearer than it covers it (a message over the page: the frame would come over the message).
        if (wideScreen && modernUi() && material.texture && material.texture->key == 0x00001faf20001200ull && material.frameSource < 0 &&
            count > 0u && vertices[0].z >= 16300000u && vertices[0].z < 16460000u)
        {
            float fx0 = vertices[0].x, fx1 = fx0, fy0 = vertices[0].y, fy1 = fy0;
            for (uint32_t i = 1; i < count; ++i)
                fx0 = std::min(fx0, vertices[i].x), fx1 = std::max(fx1, vertices[i].x), fy0 = std::min(fy0, vertices[i].y), fy1 = std::max(fy1, vertices[i].y);
            const bool fight = twoD::scene() == kFight;
            bool covered = false;
            for (const Shadow &c : g_coversBefore)
                if (c.z > vertices[0].z && c.x0 < fx1 && c.x1 > fx0 && c.y0 < fy1 && c.y1 > fy0)
                    covered = true;
            if (!covered && (!fight || ((g_diamondNow.any() || g_diamondBefore.any()) && fy1 - kTop <= 80.0f)))
                late = true;
        }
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
                    wide::wide2d(wide.data(), wide.size(), material.texture != nullptr, material.texture ? material.texture->key : 0u);
                // The timer's background, two sprites meeting at the screen's centre: the edge each has there put exactly on
                // it and sampled a texel and a half inside (the HD art's lighter edge columns: a seam, even in 4:3).
                // The mode menu's bands (Combat VS, Options): their top row sampled a texel and a half inside, its light
                // edge showed as a thin line along the band's top. Up to 60 high: with the 2D at its own proportions the
                // bands are made taller (43 high, wideRules): at 40 at most, neither they nor the highlight were taken.
                if (count == 2u && material.texture && material.prim.type == GS_PRIM_SPRITE && twoD::scene() == kModeMenu &&
                    wide[0].z < 10000000u && std::fabs(wide[1].y - wide[0].y) <= 60.0f && std::fabs(wide[1].x - wide[0].x) >= 180.0f)
                {
                    const int top = wide[0].y < wide[1].y ? 0 : 1;
                    if (material.texture->key == kMenuHighlight && modernUi())
                    {
                        // The chosen mode's highlight (drawn after its band, 2 or 3 lines lower): put on its band (below).
                        const float left = std::min(wide[0].x, wide[1].x);
                        for (const MenuBand &b : g_menuBands)
                            // At its band's top or up to 5 lower: placed with its band under its label (wideRules), it
                            // comes at the band's very top; not taken for it, it was drawn by itself, short of the band.
                            if (b.frame == g_frames && std::fabs(b.x0 - left) < 1.0f && wide[top].y - b.yTop >= -1.0f &&
                                wide[top].y - b.yTop <= 5.0f)
                            {
                                // Its own texture, on its band's corners: its top on the band's top (as it
                                // was), its texture's full part (to 0.58 of it: the pack's ends at row 75 of 128, the
                                // game's at row 18 of 32) stretched down to the foot of the band's dark part (row 22 of
                                // its 32: 0.6875 of its texture). It stopped short of it, a navy strip of the band under it.
                                constexpr float kLitEnd = 0.58f;
                                const int bt = b.corners[0].y <= b.corners[1].y ? 0 : 1;
                                const GsVertex &bandTop = b.corners[bt], &bandFoot = b.corners[1 - bt];
                                const float yTop = bandTop.y, yFoot = bandFoot.y;
                                const float tTop = bandTop.t / bandTop.q, tFoot = bandFoot.t / bandFoot.q;
                                GsVertex &hTop = wide[top], &hFoot = wide[1 - top];
                                // Across as its band (its own left and right kept: the side with the smaller s on the left).
                                const float bandLeft = std::min(bandTop.x, bandFoot.x), bandRight = std::max(bandTop.x, bandFoot.x);
                                const bool topLeft = hTop.s / hTop.q <= hFoot.s / hFoot.q;
                                hTop.x = topLeft ? bandLeft : bandRight, hFoot.x = topLeft ? bandRight : bandLeft;
                                if (yFoot > yTop && tFoot > tTop)
                                {
                                    // Modern: on its band's own corners, top to foot (the band cut at the end of its navy,
                                    // below), its lit rows only (to row 17.5 of 32, before its light fades) over the band's
                                    // rows to that cut: both end on the same line, the light to the band's very edge.
                                    constexpr float kLitRows = 17.5f / 32.0f;
                                    const float ratio = kLitRows / kBandCut;
                                    hTop.y = yTop, hFoot.y = yFoot;
                                    hTop.t = tTop * ratio * hTop.q;
                                    hFoot.t = tFoot * ratio * hFoot.q;
                                    (void)kLitEnd;
                                    // Its sides a texel and a half inside (sampled at the texture's edge, the other side's
                                    // columns bled in: a thin upright line at each end, beside the band).
                                    const float side = 1.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                                    GsVertex &sLeft = hTop.s / hTop.q <= hFoot.s / hFoot.q ? hTop : hFoot;
                                    GsVertex &sRight = &sLeft == &hTop ? hFoot : hTop;
                                    sLeft.s += side * sLeft.q, sRight.s -= side * sRight.q;
                                }
                                break;
                            }
                    }
                    else
                    {
                        const float texel = 1.5f / static_cast<float>(1u << std::min(material.tex0.th, 10u));
                        wide[top].t += wide[top].t > wide[1 - top].t ? -texel : texel;
                        // Modern: the band's sides a texel and a half inside (an upright line at each end otherwise).
                        if (modernUi())
                        {
                            const float side = 1.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                            const int left = wide[0].s / wide[0].q <= wide[1].s / wide[1].q ? 0 : 1;
                            wide[left].s += side * wide[left].q, wide[1 - left].s -= side * wide[1 - left].q;
                        }
                        // Modern: the band cut where its navy ends, before its last row (row 21 of 32, more opaque than
                        // the rest: a darker line along its foot, under the highlight's light): its picture's rows
                        // kept as they were, the sprite ended there (the rows under it were clear). The game's
                        // picture and the texture pack's alike (rows by their part of the picture).
                        if (modernUi() && material.texture->key == kMenuBand)
                        {
                            GsVertex &bTop = wide[top], &bFoot = wide[1 - top];
                            const float tTop = bTop.t / bTop.q, tFoot = bFoot.t / bFoot.q;
                            if (tFoot > kBandCut && kBandCut > tTop && bFoot.y > bTop.y)
                            {
                                bFoot.y = bTop.y + (bFoot.y - bTop.y) * (kBandCut - tTop) / (tFoot - tTop);
                                bFoot.t = kBandCut * bFoot.q;
                            }
                        }
                        if (material.texture->key == kMenuBand)
                        {
                            if (!g_menuBands.empty() && g_menuBands.front().frame != g_frames)
                                g_menuBands.clear();
                            g_menuBands.push_back({g_frames, std::min(wide[0].x, wide[1].x), wide[top].y, {wide[0], wide[1]}, material.texture, material.tex1});
                        }
                    }
                }
                // A controller button (its page holds them side by side and in rows): sampled half a texel inside its
                // cell at its sides and foot, the HD art's neighbours bled in (a line under the triangle, a ring's edge
                // doubled); its top as it is.
                // The game's and the HD buttons read the same way (the HD fill their cells as the game's, 1:1). Standard:
                // half a texel above the foot (the row under the face buttons' cells is the next row's top: a line under
                // the triangle and the square).
                if (count == 2u && material.texture && material.texture->key == kButtonsPage && material.prim.type == GS_PRIM_SPRITE)
                {
                    const float ds = 0.5f / static_cast<float>(1u << std::min(material.tex0.tw, 10u));
                    const float dt = 0.5f / static_cast<float>(1u << std::min(material.tex0.th, 10u));
                    if (modernUi())
                    {
                        // Modern: every button read the same way, its window (the game's: its cell and the empty row and
                        // column after it, 21 texels from the cell's corner) moved half a texel up and left: the empty
                        // line round the cell shared on all four sides, the button centred in it, nothing of a
                        // neighbour read (its sides and foot were cut, a neighbour's row showed under the triangle).
                        for (int i = 0; i < 2; ++i)
                            wide[i].s -= ds * wide[i].q, wide[i].t -= dt * wide[i].q;
                    }
                    else
                    {
                        const int high = wide[0].t < wide[1].t ? 0 : 1;
                        wide[1 - high].t -= dt; // not at its top: its ring reaches it, it was cut flat
                    }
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
                    if (modernUi())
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
        // Modern, the mode menu: the description box's picture put at a depth behind the books (theirs 0.29 to 0.52 M)
        // and in front of the sea under it (0.15 to 0.18 M there: at 0.15 M the box's lower half failed against it),
        // tested against them (below): a book zoomed out towards it (Options) in front of it.
        // Its crystal edges (the picture's outer 9 lines and 12 columns) left as they were, in front of the books (the
        // light on them showed behind the zoomed book): drawn after it as strips (descEdges, below).
        static std::vector<GsVertex> descBox;
        std::vector<GsVertex> descEdges;
        if (wideScreen && modernUi() && twoD::scene() == kModeMenu && material.texture && material.texture->key == 0x000022be40000780ull &&
            material.frameSource < 0 && count == 2u && material.prim.type == GS_PRIM_SPRITE)
        {
            const GsVertex &a = vertices[0].x <= vertices[1].x ? vertices[0] : vertices[1];
            const GsVertex &b = &a == &vertices[0] ? vertices[1] : vertices[0];
            const float bx0 = a.x, bx1 = b.x;
            const float by0 = std::min(a.y, b.y), by1 = std::max(a.y, b.y);
            const GsVertex &top = a.y <= b.y ? a : b, &foot = &top == &a ? b : a;
            const auto at = [&](float x, float y) {
                GsVertex v = a;
                const float fx = bx1 > bx0 ? (x - bx0) / (bx1 - bx0) : 0.0f, fy = by1 > by0 ? (y - by0) / (by1 - by0) : 0.0f;
                v.x = x, v.y = y;
                v.s = a.s + (b.s - a.s) * fx;
                v.t = top.t + (foot.t - top.t) * fy;
                return v;
            };
            // Modern: none (the whole box behind the zoomed book: its edges in front of it covered its corner).
            constexpr float kEdgeX = 0.0f, kEdgeY = 0.0f;
            const float ix0 = bx0 + kEdgeX, ix1 = bx1 - kEdgeX, iy0 = by0 + kEdgeY, iy1 = by1 - kEdgeY;
            if (ix1 > ix0 && iy1 > iy0)
            {
                descBox = {at(ix0, iy0), at(ix1, iy1)};
                for (GsVertex &v : descBox)
                    v.z = 220000u;
                vertices = descBox.data();
            }
        }
        // Modern, 16:9: the knock-out's shock wave (its rings reading the game's copy of the frame, TBP 0x1180 CT16) round:
        // the game draws it as wide as high in the GS's columns, stretched with the picture into an oval 24 % wide. Each ring
        // brought in about its middle to the 16:9 picture's square (kGameNarrow), and what it reads with it (its texel
        // under each corner the frame's there, its pull out of shape kept and narrowed alike), not to read beside itself.
        static std::vector<GsVertex> waveRound;
        if (modernUi() && twoD::screenWide() && material.frameSource == 0 && !material.texture && material.tex0.tbp == 0x1180u &&
            material.tex0.psm == 2u && count >= 3u)
        {
            float wx0 = vertices[0].x, wx1 = wx0;
            for (uint32_t i = 1; i < count; ++i)
                wx0 = std::min(wx0, vertices[i].x), wx1 = std::max(wx1, vertices[i].x);
            const float middle = (wx0 + wx1) * 0.5f, k = kGameNarrow, width = static_cast<float>(1u << std::min(material.tex0.tw, 10u));
            waveRound.assign(vertices, vertices + count);
            for (GsVertex &v : waveRound)
            {
                const float q = v.q != 0.0f ? v.q : 1.0f;
                const float texel = v.s / q * width, pull = texel - (v.x - kLeft);
                v.x = middle + (v.x - middle) * k;
                v.s = ((v.x - kLeft) + pull * k) / width * q;
            }
            vertices = waveRound.data();
        }
        setExactEdges(modernUi() && material.texture && material.texture->key == kButtonsPage);
        if (fontsBar(gs, vertices, count))
            return;
        // Modern fonts, a fight: the two thin blue bands the game draws behind each name (flat, 0x30 0x30 0xCC, 2 and 4
        // high, at the names' height): its wide letters hid them, they showed between EB Garamond's (a blue smear).
        if (fonts::on() && modernUi() && twoD::scene() == kFight && !gs.texture && gs.frameSource < 0 && count > 0u &&
            (vertices[0].rgba & 0x00FFFFFFu) == 0x00CC3030u)
        {
            float x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;
            for (uint32_t i = 1; i < count; ++i)
                x0 = std::min(x0, vertices[i].x), x1 = std::max(x1, vertices[i].x), y0 = std::min(y0, vertices[i].y), y1 = std::max(y1, vertices[i].y);
            if (y1 - y0 <= 8.0f && x1 - x0 <= 200.0f && y0 - kTop < 100.0f)
                return;
        }
        static std::vector<GsVertex> fontsWord;
        g_fontsWhy = nullptr; // why a font's draw was left to the game (the draw list)
        const GsMaterial asGame = gs; // the game's own (its page, its palette), before ours takes its place
        const bool fontsMarkerDrawn = fontsMarker(gs, vertices, count, fontsWord);
        const bool fontsTimerDrawn = !fontsMarkerDrawn && fontsTimer(gs, vertices, count, fontsWord);
        const bool fontsTitleDrawn = !fontsMarkerDrawn && !fontsTimerDrawn && fontsTitle(gs, vertices, count, fontsWord);
        const bool fontsWordDrawn = fontsMarkerDrawn || fontsTimerDrawn || fontsTitleDrawn || fontsLabel(gs, vertices, count, fontsWord);
        if (!fontsWordDrawn)
            g_fontsIcons.clear(); // the whole line the game's (its icons with it)
        fontsReleve(asGame, vertices, count, fontsWordDrawn);
        fontsWatch.reached = true;
        if (fontsWordDrawn && fontsWord.empty())
            return;
        if (fontsWordDrawn)
            vertices = fontsWord.data(), count = static_cast<uint32_t>(fontsWord.size());
        toRenderer(gs, vertices, count, batch.material, batch.vertices);
        setExactEdges(false);
        // The TrueType word's picture (fontsLabel) drawn smaller than made: its levels, made by the GPU, chosen by the
        // screen's own scale.
        if (fontsWordDrawn)
        {
            batch.material.mipmap = {};
            batch.material.mipmap.levels = 6u;
            batch.material.mipmap.linearTexel = true;
            batch.material.mipmap.linearLevels = true;
            batch.material.mipmap.lod = bozo::render::Material::Mipmap::Lod::Screen;
            // The 3D titles a little sharper: a finer level than the screen's scale (their ridges and edges, 08/12).
            if (fontsTitleDrawn)
                batch.material.mipmap.bias = -0.75f;
            batch.material.nearest = false;
        }
        // Modern: the font's letters (one draw, all at one depth, each cell overlapping its neighbour's by a pixel or two):
        // drawn with ZTST GREATER, a letter failed against the one before it where their cells overlap (the O of CHOIX DU
        // MODE cut flat at its left by the H's cell). Equal depth passes (GEQUAL): drawn in order, as 2D is.
        if (modernUi() && material.texture && (material.texture->key >> 32) == 0x001340efull && batch.material.depthTest &&
            batch.material.depthGreater)
            batch.material.depthGreater = false;
        batch.texture = gs.texture;
        // A d-pad the game writes with its font (the help lines' icon, a QTE's direction: 8 of its characters, each with
        // its lit directions), drawn from the controller's kind as the button page is (SC3_BUTTONS, sc3_buttons.cpp): the
        // same place on the screen, its picture from the matching d-pad (in a row of 8 cells, as the font has them).
        // The game's page size, not the texture's: the texture pack's font page is larger (taken by its width, the d-pads
        // were drawn from the pack's font with a pack, from the HD d-pads without).
        const uint32_t pageWidth = 1u << std::min(gs.tex0.tw, 10u), pageHeight = 1u << std::min(gs.tex0.th, 10u);
        if (batch.texture && batch.texture->key == kFontPage && batch.vertices.size() == 6u && pageWidth == 512u)
        {
            float u0 = 1.0f, u1 = 0.0f, v0 = 1.0f, v1 = 0.0f;
            for (const bozo::render::Vertex &v : batch.vertices)
                u0 = std::min(u0, v.u), u1 = std::max(u1, v.u), v0 = std::min(v0, v.v), v1 = std::max(v1, v.v);
            // Its rows counted on the font's picture (896 high; the game's page, 1024, holds it scaled: the d-pads at
            // 766 to 794 there, 670 to 694 here).
            (void)pageHeight;
            const float width = static_cast<float>(pageWidth), height = 896.0f;
            const float cx = (u0 + u1) * 0.5f * width, cy = (v0 + v1) * 0.5f * height;
            const float w = (u1 - u0) * width, h = (v1 - v0) * height;
            // The font's d-pads: 20 texels wide, 22 apart from x 68, rows 670 to 693.
            const int cell = static_cast<int>(std::floor((cx - 67.0f) / 22.0f));
            if (cell >= 0 && cell < 8 && cy >= 668.0f && cy <= 696.0f && w <= 26.0f && h <= 30.0f && u1 > u0 && v1 > v0)
            {
                // Square on the screen whatever the quad's shape (the font's cell is taller than wide: the d-pad
                // came out narrow): the quad's shape on the screen (the frame's 640 x 448 shown at 16:9 or 4:3).
                float x0 = batch.vertices[0].x, x1 = x0, y0 = batch.vertices[0].y, y1 = y0;
                for (const bozo::render::Vertex &v : batch.vertices)
                    x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
                const float pixel = (twoD::screenWide() ? 16.0f / 9.0f : 4.0f / 3.0f) / (640.0f / 448.0f);
                const float shape = y1 > y0 ? (x1 - x0) / (y1 - y0) * pixel : 1.0f;
                // Modern: the d-pad square on the screen, the game's and the HD one alike. The quad shows 24 of the font's
                // rows for its 20 columns (2 empty rows above the d-pad, 2 under it): the quad made 20 by 24 on the
                // screen, its height kept, about its middle (squaring the quad itself flattened the d-pad by a sixth).
                if (modernUi() && shape > 0.0f)
                {
                    const float sx = (20.0f / 24.0f) / shape;
                    const float mx = (x0 + x1) * 0.5f;
                    for (bozo::render::Vertex &v : batch.vertices)
                        v.x = mx + (v.x - mx) * sx;
                }
            }
        }
        batch.secondDepth = secondDepthOf(gs);
        // Modern, the mode menu: the description box (its picture, put at 0.15 M above) tested against the depth the books
        // left: a book zoomed out towards it (Options) passes in front of it instead of under it.
        if (wideScreen && modernUi() && twoD::scene() == kModeMenu && material.texture && material.texture->key == 0x000022be40000780ull &&
            material.frameSource < 0)
        {
            batch.material.depthTest = true;
            batch.material.depthGreater = false;
            batch.material.depthWrite = false;
            batch.secondDepth = false;
        }
        // The weapon select's 2D in front of the weapon (its effect icons, the icon data window, its words and scroll bar):
        // drawn after the frame (drawLate), over the weapon, as on the PS2. Made before the weapon and played before it,
        // the weapon's nearer pieces (Yoshimitsu's banners, Cheng Ying's blade) covered them, their depth written or not.
        // Only with the weapon shown (the bonus fighters' list, at those depths too, came over its portraits).
        if (wideScreen && twoD::scene() == kCharacterSelect && material.frameSource < 0 && count > 0u && vertices[0].z >= kWeaponFrontFrom &&
            vertices[0].z < kWeaponFrontTo && meshes::weaponShown())
            late = true;
        // Modern: APPUYEZ under the victory pose (g_pressThis, wideRules): drawn late, over its band (made here once,
        // flat black at the reference's alpha, the screen's width, 24 lines at its foot).
        static KeyedBatch pressBand;
        const bool pressWords = g_pressThis || g_demoThis;
        if (pressWords)
        {
            if (g_pressThis)
                g_pressWordsNow = true;
            if (!g_pressThis || !g_pressWait)
                (g_pressThis ? g_pressSeen : g_demoSeen) = g_frames;
            g_pressThis = false, g_demoThis = false;
            late = true;
        }
        // (Also made on the title screen's first draw: its band is part of the screen from its start, not only once its
        // words come.)
        if (pressBand.vertices.empty() && count > 0u &&
            (pressWords || (modernUi() && twoD::scene() == kTitleScreen && material.frameSource < 0 && !material.sceneSpace)))
        {
            {
                GsMaterial flat = gs;
                flat.prim.type = GS_PRIM_SPRITE;
                flat.prim.tme = false;
                flat.prim.abe = true;
                flat.alpha = 0x44u;
                flat.texture = nullptr;
                GsVertex corners[2] = {vertices[0], vertices[0]};
                for (GsVertex &c : corners)
                    c.s = c.t = 0.0f, c.q = 1.0f, c.rgba = 0x55000000u;
                corners[0].x = kLeft, corners[0].y = kTop + 424.0f, corners[1].x = kRight, corners[1].y = kTop + 448.0f;
                toRenderer(flat, corners, 2u, pressBand.material, pressBand.vertices);
                pressBand.texture = nullptr;
                pressBand.late = true;
            }
        }
        g_pressBand = &pressBand;
        // The won-rounds medals and their counts (wideRules): over the help band at the screen's foot (drawn late).
        if (g_medalThis)
            g_medalThis = false, late = true;
        if (late)
            batch.secondDepth = false, batch.late = true;
        // The 2D dump: the draw as it is drawn on the screen, every rule of the interface's mode and every correction
        // applied (its place in the 640 x 448 frame, and for a texture the texels read in the page the game made it from).
        if (g_dumping && !batch.vertices.empty())
        {
            float x0 = batch.vertices[0].x, x1 = x0, y0 = batch.vertices[0].y, y1 = y0, u0 = batch.vertices[0].u, u1 = u0, v0 = batch.vertices[0].v, v1 = v0;
            for (const bozo::render::Vertex &v : batch.vertices)
            {
                x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
                u0 = std::min(u0, v.u), u1 = std::max(u1, v.u), v0 = std::min(v0, v.v), v1 = std::max(v1, v.v);
            }
            log::printf("[sc3:2ddump]   shown (%s) x %.1f..%.1f y %.1f..%.1f", modernUi() ? "Modern" : "Standard", x0 - kLeft, x1 - kLeft,
                         y0 - kTop, y1 - kTop);
            if (batch.texture)
            {
                const float tw = static_cast<float>(1u << std::min(gs.tex0.tw, 10u)), th = static_cast<float>(1u << std::min(gs.tex0.th, 10u));
                const bool own = batch.texture == gs.texture;
                log::printf(" texels %.2f..%.2f, %.2f..%.2f%s", u0 * tw, u1 * tw, v0 * th, v1 * th, own ? "" : " (HD page)");
            }
            log::printf("%s\n", batch.late ? " late" : "");
        }
        if (g_descThis)
        {
            const float applied = g_descApplied;
            batch.whenDrawn = [applied](std::vector<Vertex> &drawn) {
                const float fix = descShift(applied) - applied;
                for (Vertex &v : drawn)
                    v.y += fix;
            };
        }
        g_descThis = false;
        const bool batchSecondDepth = batch.secondDepth;
        keyedPush(key, std::move(batch));
        for (size_t e = 0; e + 1u < descEdges.size(); e += 2u)
        {
            KeyedBatch edge;
            toRenderer(gs, descEdges.data() + e, 2u, edge.material, edge.vertices);
            edge.texture = gs.texture;
            keyedPush(key, std::move(edge));
        }
        if (!holeTop.empty())
        {
            KeyedBatch top;
            GsMaterial opaque = gs;
            opaque.tex0.tcc = 0u;
            toRenderer(opaque, holeTop.data(), static_cast<uint32_t>(holeTop.size()), top.material, top.vertices);
            top.texture = opaque.texture;
            top.secondDepth = batchSecondDepth;
            keyedPush(key, std::move(top));
        }
    }
    void setFilm(bool playing)
    {
        g_film = playing;
        if (playing)
            g_filmLast = g_frames;
    }
    void startPressed() { g_pressSeen = 0, g_pressWait = true; }
    void setScreenShown(float shown) { g_screenShown = shown; }
    void setScreenFade(float fade)
    {
        g_screenFadeNow = std::clamp(fade, 0.0f, 1.0f);
        if (fade > 0.001f)
            g_fadeSeen = g_frames;
    }

    void lateStart()
    {
        if (!g_pressWordsNow)
            g_pressWait = false;
        g_pressWordsNow = false;
        if (!modernUi())
            return;
        // The band under APPUYEZ after the victory pose, while its words were seen in the last second and a half; none once
        // START is pressed (startPressed: it stayed, empty, over the fade and the next round's arena or the results), the
        // fight's bars back or on another screen.
        // The title's (g_titleBandSeen): kept after START (its words gone) on the title and into the mode menu, until the
        // menu's own help band is drawn (one band all along, no blink between the two screens). On the title screen, its
        // band all along (part of the screen, under its fade), but not over a film still shown (the intro skipped: its
        // last pictures).
        bool titleBand = false;
        if (twoD::scene() == kTitleScreen && !g_film && g_frames > g_filmLast + 1u)
            g_titleBandSeen = g_frames;
        if (g_titleBandSeen != 0u)
        {
            const uint32_t scene = twoD::scene();
            const bool otherBand = g_helpNow.y1 > g_helpNow.y0 || g_helpBefore.y1 > g_helpBefore.y0;
            if ((scene != kTitleScreen && scene != kModeMenu) || otherBand || g_frames > g_titleBandSeen + 180u)
                g_titleBandSeen = 0;
            else
                titleBand = true;
        }
        if (g_pressBand && !g_pressBand->vertices.empty() &&
            ((g_pressSeen != 0u && g_frames <= g_pressSeen + 90u && !g_barsNow && !g_barsBefore && g_sceneSince <= g_pressSeen) ||
             (g_demoSeen != 0u && g_frames <= g_demoSeen + 1u) || titleBand))
        {
            KeyedBatch band = *g_pressBand;
            // The title's band under the screen's fade (as its words): its alpha brought down with it.
            if (titleBand && twoD::scene() == kTitleScreen && g_screenShown < 1.0f)
                for (Vertex &v : band.vertices)
                    v.rgba = (v.rgba & 0x00FFFFFFu) | (static_cast<uint32_t>((v.rgba >> 24) * g_screenShown) << 24);
            latePush(band);
        }
    }
}

namespace sc3::draw
{
    float cameraZoom() { return wide::cameraZoom(); }
    void wide2d(GsVertex *vertices, size_t count, bool textured, uint64_t texture) { wide::wide2d(vertices, count, textured, texture); }
    bool dumping2d() { return wide::dumping2d(); }
    bool versusScreen() { return wide::versusScreen(); }
}
