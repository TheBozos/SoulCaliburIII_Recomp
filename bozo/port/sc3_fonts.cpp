// Modern fonts (test, the Game tab's "Modern fonts (test)", off by default; SC3_TTF_FONTS=1): on the mode menu and its
// books (Solo...), the game's two fonts written with TrueType fonts in place of their letters: the menus' (labels, the
// books' lists, the title screen's and a fight's lines) with EB Garamond SemiBold, the titles' big letters and a fight's timer with Della Respira, the help's (the help band, the books' descriptions) with BIZ UDPMincho Regular (embedded:
// sc3_font_garamond.cpp, sc3_font_biz.cpp, sc3_font_dellarespira.cpp). The game draws a line as one draw of sprites, a letter each, from its font's
// page; the port reads each sprite's cell back to its character (sc3_material.cpp's fontsLabel), then draws the line (or
// the paragraph) at once from a picture made here once: the font's own advances and pair adjustments (GPOS, as
// HarfBuzz applies them: sc3_font_garamond_pairs.h), every letter at one size on its line's baseline, a thin black outline
// round them (the game's own: drawn in its letters for the menus', four black copies round the help's, left out).
#include "sc3_fonts.h"
#include "sc3_font_garamond_pairs.h"
#include "sc3_font_dellarespira_pairs.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"

#include <algorithm>
#include <string>
#include <sstream>
#include <set>
#include <fstream>
#include <deque>
#include <cstdio>
#include <condition_variable>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <map>
#include <string_view>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace sc3::fonts
{
    extern const uint8_t kGaramond[];
    extern const uint8_t kDellaRespira[];
    extern const uint8_t kDellaRespiraTitle[]; // its '!' and '1' redrawn (the titles')
    extern const uint8_t kBiz[];

    namespace
    {
        std::atomic<bool> g_on = []
        {
            const char *setting = std::getenv("SC3_TTF_FONTS");
            return setting && *setting && *setting != '0';
        }();

        // The menus' letters in their font page (001340ef), cell by cell: 22 texels apart from x 2, rows 26 apart from
        // y 462 (the white letters with their outline, under the titles' big ones). \1: an icon, a symbol (not read).
        const char32_t *const kMenuRows[] = {
            U"ABCDEFGHIJKLMNOPQRSTUVW",
            U"XYZ&1234567890!?.,-:;’",
            U"",
            U"\1\1\1\1\1\1abcdefghijklmnopq",
            U"rstuvwxyz\"#()×/=<>_\1*%~",
            U"ÇÀÈÌÒÙÉÂÊÎÔÛÄËÏÖÜÑŒß¡¿ç",
            U"àèìòùéíóúâêîôûäëïöüñœ",
            U"\1·【】\1\1\1@'Ω\1\1\1\1\1\1\1\1\1\1°ÁÚ", // its ° Ω · 【 】 (09/12); Δ ○ ☆ ★, the buttons, ▼▲◀▶: icons
            U"ÓÍá",
        };

        // Each cell's ink (its letter with its outline), its first and last columns in the cell, measured on the page
        // (-1: an empty cell). Two letters of a word are drawn with their inks touching (-2.5 to 1 texel apart): 3 or more
        // apart, a space between them (5 to 6 in the game's words).
        constexpr float kInkLeft[9][23] = {
            {0.0f, 0.5f, 0.0f, 0.25f, 1.0f, 2.0f, 0.0f, 0.25f, 5.5f, 2.0f, 0.5f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.5f, 2.0f, 1.0f, 0.5f, 0.5f, 0.0f},
            {0.0f, 1.0f, 2.0f, 0.25f, 5.0f, 1.25f, 1.25f, 2.0f, 2.0f, 2.0f, 2.75f, 2.25f, 2.0f, 2.0f, 7.0f, 3.0f, 7.0f, 8.25f, 4.0f, 8.0f, 7.5f, 10.25f, 0.0f},
            {4.0f, 6.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.25f, 0.25f, 0.25f, 2.0f, 0.25f, 0.25f, 2.0f, 3.0f, 2.0f, 0.0f, 0.25f},
            {0.25f, 0.25f, 2.0f, 0.25f, 0.25f, 2.0f, 2.75f, 2.5f, 2.25f, 2.0f, 3.0f, 5.0f, 2.0f, 3.25f, 6.25f, 3.25f, 3.25f, 6.25f, 1.0f, 2.25f, 3.25f, 3.25f, 3.0f},
            {4.5f, 3.75f, 3.0f, 2.5f, 2.0f, 1.0f, 2.25f, 3.0f, 3.5f, 6.0f, 2.0f, 5.5f, 6.0f, 2.5f, 3.5f, 2.0f, 2.5f, 3.0f, 3.0f, 2.25f, 4.25f, 1.25f, 1.0f},
            {0.0f, 0.0f, 1.0f, 3.5f, 0.0f, 0.5f, 1.0f, 0.0f, 1.0f, 4.25f, 0.0f, 0.5f, 0.0f, 1.0f, 4.25f, 0.0f, 0.5f, 0.0f, 0.0f, 0.5f, 7.0f, 2.0f, 2.25f},
            {2.75f, 3.0f, 3.5f, 3.25f, 2.5f, 3.0f, 4.75f, 3.25f, 2.75f, 2.5f, 3.0f, 4.5f, 3.25f, 2.5f, 2.75f, 3.0f, 4.5f, 3.25f, 2.5f, 2.25f, 0.0f, 0.0f, 0.25f},
            {0.0f, 7.0f, 6.25f, 5.25f, 0.25f, 0.0f, 0.0f, 0.25f, 8.0f, 1.25f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 3.0f, 3.0f, 3.0f, 3.25f, 2.0f, 0.0f, 0.5f},
            {0.0f, 6.25f, 2.75f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.25f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };
        constexpr float kInkRight[9][23] = {
            {20.5f, 18.25f, 19.0f, 19.25f, 18.0f, 18.0f, 20.0f, 19.5f, 14.25f, 17.5f, 20.25f, 18.0f, 20.75f, 20.0f, 20.25f, 18.0f, 20.0f, 19.25f, 18.0f, 18.75f, 19.75f, 19.75f, 20.5f},
            {20.0f, 19.75f, 18.75f, 20.75f, 15.75f, 18.0f, 18.0f, 19.0f, 19.0f, 18.25f, 18.0f, 19.0f, 18.0f, 18.0f, 14.0f, 17.0f, 13.0f, 15.75f, 13.0f, 14.0f, 15.0f, 17.5f, 19.75f},
            {17.0f, 20.0f, 14.0f, 21.0f, 20.0f, 20.0f, 20.25f, 20.0f, 20.0f, 20.0f, 20.0f, 19.75f, 19.75f, 20.0f, 19.75f, 19.75f, 18.0f, 18.0f, 19.75f, 17.0f, 18.0f, 19.75f, 19.75f},
            {20.0f, 19.75f, 19.75f, 18.0f, 18.0f, 19.75f, 17.75f, 18.0f, 16.75f, 17.75f, 17.5f, 16.5f, 18.0f, 18.0f, 14.0f, 14.5f, 18.75f, 13.75f, 20.0f, 17.0f, 17.0f, 18.5f, 17.75f},
            {16.25f, 17.0f, 14.25f, 17.0f, 17.0f, 18.75f, 17.5f, 17.75f, 16.75f, 13.0f, 17.5f, 13.5f, 14.0f, 17.0f, 16.5f, 18.0f, 17.0f, 17.5f, 18.0f, 17.0f, 16.5f, 18.75f, 18.75f},
            {19.0f, 20.5f, 18.0f, 15.75f, 20.25f, 19.75f, 18.0f, 20.5f, 18.0f, 15.75f, 20.25f, 19.75f, 20.5f, 18.0f, 16.0f, 20.25f, 19.75f, 20.0f, 19.75f, 18.0f, 14.0f, 16.0f, 16.75f},
            {17.75f, 17.5f, 15.5f, 17.0f, 17.0f, 17.5f, 16.5f, 17.0f, 17.0f, 17.75f, 17.5f, 15.75f, 17.0f, 17.0f, 17.5f, 17.5f, 16.0f, 17.0f, 17.0f, 17.0f, 20.25f, 20.25f, 19.75f},
            {20.0f, 13.0f, 14.75f, 13.75f, 19.75f, 19.5f, 19.5f, 18.0f, 12.0f, 18.25f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 19.0f, 17.0f, 17.0f, 16.75f, 17.0f, 10.0f, 20.5f, 19.75f},
            {20.0f, 18.5f, 17.75f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.25f, 20.0f, 20.0f, 18.5f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };

        // The small capitals' letters (the title's APPUYEZ SUR LA TOUCHE START, its copyright line) in the menus' page,
        // under its letters: 32 cells a row, 16 texels apart from x 2 (15 wide), rows 20 apart from y 696 (19 high).
        // \1: an icon, a symbol (not read).
        const char32_t *const kCapsRows[] = {
            U"ABCDEFGHIJKLMNOPQRSTUVWXYZabcde",
            U"fghijklmnopqrstuvwxyz1234567890",
            U"!?.,-:;'\"#()×+-/=<>_[]&%©®™♪\1\1~", // its long dash (a minus) the game's hyphen (MI-NA)
            U"Ⅲ\1\1\1ÇÀÈÌÒÙÉÂÊÎÔÛÄËÏÖÜÑŒß¡¿çàèìò", // Ⅲ (SOULCALIBUR Ⅲ), then three key icons
            U"ùéíóúâêîôûäëïöüñœ○✕△·【】○☆★@’Ω°Á", // its symbols read from the page (09/12, the draw list)
            U"ÚÓÍá♀♂",
        };
        // Each small capitals cell's ink (its letter with its outline), its first and last columns (-1: empty).
        constexpr float kCapsInkLeft[6][32] = {
            {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 4.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, -1.0f},
            {2.0f, 1.0f, 0.0f, 4.0f, 1.0f, 0.0f, 4.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 3.0f, 1.0f, 2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 4.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, -1.0f},
            {4.0f, 2.0f, 2.0f, 5.0f, 4.0f, 5.0f, 4.0f, 5.0f, 4.0f, 1.0f, 4.0f, 5.0f, 2.0f, 2.0f, 2.0f, 3.0f, 2.0f, 2.0f, 2.0f, 3.0f, 4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 1.0f, -1.0f},
            {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 3.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 3.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 4.0f, 1.0f, 1.0f, 1.0f, 1.0f, 3.0f, 1.0f, -1.0f},
            {0.0f, 1.0f, 4.0f, 1.0f, 0.0f, 1.0f, 1.0f, 2.0f, 1.0f, 0.0f, 1.0f, 1.0f, 2.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 5.0f, 5.0f, 3.0f, 0.0f, 0.0f, 0.0f, 1.0f, 5.0f, 0.0f, 1.0f, 0.0f, -1.0f},
            {0.0f, 0.0f, 4.0f, 1.0f, 0.0f, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };
        constexpr float kCapsInkRight[6][32] = {
            {14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 13.0f, 15.0f, 14.0f, 10.0f, 13.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 13.0f, 14.0f, 14.0f, 13.0f, 13.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 13.0f, 13.0f, 14.0f, 13.0f, 13.0f, 13.0f, -1.0f},
            {12.0f, 14.0f, 13.0f, 11.0f, 10.0f, 14.0f, 11.0f, 14.0f, 14.0f, 13.0f, 13.0f, 13.0f, 13.0f, 12.0f, 11.0f, 13.0f, 12.0f, 14.0f, 13.0f, 13.0f, 12.0f, 12.0f, 14.0f, 14.0f, 14.0f, 13.0f, 14.0f, 13.0f, 14.0f, 13.0f, 13.0f, -1.0f},
            {9.0f, 13.0f, 7.0f, 10.0f, 10.0f, 10.0f, 10.0f, 9.0f, 10.0f, 13.0f, 10.0f, 10.0f, 12.0f, 12.0f, 12.0f, 11.0f, 12.0f, 12.0f, 12.0f, 12.0f, 10.0f, 10.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 12.0f, 14.0f, 14.0f, 13.0f, -1.0f},
            {14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 11.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 12.0f, 14.0f, 14.0f, 14.0f, 14.0f, 12.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 9.0f, 12.0f, 13.0f, 13.0f, 13.0f, 11.0f, 13.0f, -1.0f},
            {13.0f, 13.0f, 11.0f, 13.0f, 13.0f, 13.0f, 13.0f, 12.0f, 13.0f, 13.0f, 13.0f, 13.0f, 12.0f, 13.0f, 13.0f, 14.0f, 14.0f, 14.0f, 14.0f, 14.0f, 10.0f, 11.0f, 10.0f, 14.0f, 14.0f, 14.0f, 14.0f, 9.0f, 14.0f, 8.0f, 14.0f, -1.0f},
            {14.0f, 14.0f, 12.0f, 13.0f, 14.0f, 14.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };

        // The help's letters in their font page (000020df, 1024 x 512): 51 cells a row, 20 texels wide, rows 20.48 apart
        // (512 / 25) from the top. Its first three rows (the Latin letters; kana and kanji after them: not read).
        const char32_t *const kHelpRows[] = {
            U" !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQR",
            U"STUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~Œœ¡€·º¿",
            U"ÀÁÂÄÇÈÉÊËÌÍÎÏÑÒÓÔÖÙÚÛÜßàáâäçèéêëìíîïñòóôöùúûü©®™",
        };
        constexpr float kHelpPitch = 512.0f / 25.0f;
        // Each help cell's ink, measured on the game's page: its first and last columns in the cell, its foot's row
        // below the cell's top (-1: empty).
        constexpr float kHelpInkLeft[3][51] = {
            {-1.0f, 8.0f, 7.0f, 6.0f, 7.0f, 6.0f, 6.0f, 11.0f, 13.0f, 4.0f, 6.0f, 7.0f, 11.0f, 7.0f, 11.0f, 9.0f, 6.0f, 7.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.0f, 5.0f, 6.0f, 10.0f, 10.0f, 5.0f, 6.0f, 6.0f, 7.0f, 5.0f, 3.0f, 4.0f, 4.0f, 4.0f, 3.0f, 3.0f, 4.0f, 4.0f, 5.0f, 5.0f, 4.0f, 3.0f, 3.0f, 4.0f, 4.0f, 5.0f, 3.0f, 4.0f},
            {5.0f, 4.0f, 4.0f, 4.0f, 2.0f, 0.0f, 3.0f, 5.0f, 14.0f, 7.0f, 3.0f, 6.0f, 2.0f, 7.0f, 5.0f, 4.0f, 5.0f, 5.0f, 5.0f, 6.0f, 4.0f, 3.0f, 5.0f, 5.0f, 3.0f, 4.0f, 3.0f, 4.0f, 4.0f, 5.0f, 4.0f, 5.0f, 6.0f, 6.0f, 4.0f, 4.0f, 3.0f, 0.0f, 4.0f, 5.0f, 11.0f, 0.0f, 2.0f, 4.0f, 4.0f, 3.0f, 8.0f, 3.0f, 9.0f, 5.0f, 6.0f},
            {3.0f, 3.0f, 3.0f, 3.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 3.0f, 6.0f, 2.0f, 3.0f, 4.0f, 3.0f, 3.0f, 4.0f, 3.0f, 4.0f, 4.0f, 3.0f, 3.0f, 5.0f, 5.0f, 4.0f, 5.0f, 5.0f, 5.0f, 5.0f, 4.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 3.0f, 4.0f, 5.0f, 4.0f, 4.0f, 0.0f, 2.0f, 3.0f, 4.0f, 3.0f, 3.0f, 3.0f, -1.0f, -1.0f, -1.0f},
        };
        constexpr float kHelpInkRight[3][51] = {
            {-1.0f, 14.0f, 16.0f, 17.0f, 17.0f, 16.0f, 18.0f, 14.0f, 19.0f, 10.0f, 17.0f, 17.0f, 14.0f, 17.0f, 14.0f, 15.0f, 18.0f, 16.0f, 18.0f, 17.0f, 17.0f, 18.0f, 18.0f, 17.0f, 17.0f, 18.0f, 14.0f, 15.0f, 17.0f, 17.0f, 18.0f, 17.0f, 18.0f, 20.0f, 19.0f, 18.0f, 19.0f, 18.0f, 18.0f, 19.0f, 19.0f, 17.0f, 19.0f, 20.0f, 18.0f, 20.0f, 19.0f, 19.0f, 19.0f, 18.0f, 20.0f},
            {18.0f, 18.0f, 20.0f, 20.0f, 20.0f, 20.0f, 19.0f, 19.0f, 20.0f, 15.0f, 9.0f, 17.0f, 20.0f, 15.0f, 19.0f, 18.0f, 18.0f, 19.0f, 18.0f, 18.0f, 18.0f, 19.0f, 18.0f, 16.0f, 20.0f, 18.0f, 20.0f, 20.0f, 18.0f, 19.0f, 18.0f, 19.0f, 17.0f, 19.0f, 20.0f, 20.0f, 20.0f, 20.0f, 19.0f, 17.0f, 20.0f, 13.0f, 12.0f, 19.0f, 20.0f, 20.0f, 14.0f, 17.0f, 14.0f, 18.0f, 16.0f},
            {20.0f, 19.0f, 19.0f, 19.0f, 18.0f, 18.0f, 18.0f, 18.0f, 20.0f, 17.0f, 17.0f, 17.0f, 20.0f, 19.0f, 19.0f, 18.0f, 18.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 18.0f, 19.0f, 18.0f, 18.0f, 18.0f, 18.0f, 18.0f, 18.0f, 19.0f, 19.0f, 18.0f, 19.0f, 19.0f, 19.0f, 19.0f, 20.0f, 19.0f, 20.0f, 19.0f, 20.0f, 19.0f, 20.0f, 18.0f, -1.0f, -1.0f, -1.0f},
        };
        constexpr float kHelpInkFoot[3][51] = {
            {-1.0f, 19.0f, 10.0f, 19.0f, 20.0f, 18.0f, 18.0f, 11.0f, 18.0f, 18.0f, 15.0f, 16.0f, 19.0f, 13.0f, 18.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 15.0f, 18.0f, 17.0f, 16.0f, 17.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 19.0f, 20.0f, 19.0f},
            {18.52f, 18.52f, 18.52f, 18.52f, 18.52f, 18.52f, 18.52f, 18.52f, 20.52f, 20.52f, 20.52f, 8.52f, 20.52f, 7.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 20.52f, 17.52f, 17.52f, 20.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 20.52f, 20.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 17.52f, 20.52f, 17.52f, 20.52f, 20.52f, 20.52f, 12.52f, 18.52f, 17.52f, 19.52f, 18.52f, 12.52f, 17.52f, 18.52f},
            {19.04f, 19.04f, 19.04f, 19.04f, 20.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 19.04f, 17.04f, 17.04f, 17.04f, 17.04f, 20.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 17.04f, 16.04f, 16.04f, 10.04f, -1.0f, -1.0f, -1.0f},
        };

        // The titles' big letters in the menus' page (CHOIX DU MODE, a book's Solo): 10 cells a row, 50 texels apart from
        // x 1, rows 46 apart from y 1 (the timer's figures among them). \1: a sign, a picture (the sword, the note, END,
        // the ∞: not read). Their accents, drawn apart (small sprites over a letter), not read yet: such a title is left
        // to the game.
        const char32_t *const kTitleRows[] = {
            U"ABCDEFGHIJ",
            U"KLMNOPQRST",
            U"UVWXYZ&123",
            U"4567890!?.",
            U",-:;'\1\1\1\1\1",
            U"abcdefghij",
            U"klmnopqrst",
            U"uvwxyzÇ\1ç\1",
            U"\1\1\1\1\1Œœß¡¿",
            U"ı\1\1\1\1\1\1\1\1\1", // its · is the arena marker on the map (a picture): left to the game
        };
        // Each cell's ink (its letter with its outline), its first and last columns in the cell, measured on the page
        // (-1: empty).
        constexpr float kTitleInkLeft[10][10] = {
            {2.00f, 5.00f, 2.50f, 2.25f, 4.25f, 6.75f, 1.25f, 2.00f, 14.75f, 4.50f},
            {2.75f, 6.25f, 1.00f, 3.00f, 1.00f, 7.50f, 1.50f, 3.25f, 5.50f, 4.00f},
            {1.75f, 2.00f, 1.00f, 2.75f, 2.00f, 4.50f, 1.25f, 14.00f, 4.50f, 3.00f},
            {4.75f, 6.00f, 6.00f, 9.00f, 5.75f, 6.25f, 6.00f, 17.75f, 11.00f, 20.25f},
            {17.50f, 9.00f, 19.25f, 15.75f, 16.00f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
            {8.75f, 6.25f, 7.50f, 6.25f, 7.50f, 13.75f, 5.75f, 5.25f, 16.50f, 10.25f},
            {5.00f, 16.00f, 1.00f, 5.25f, 6.25f, 5.50f, 5.75f, 13.75f, 9.50f, 12.75f},
            {5.00f, 5.50f, 1.25f, 6.75f, 7.75f, 9.00f, 2.50f, -1.0f, 8.00f, -1.0f},
            {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 1.50f, 2.00f, 9.25f, 16.75f, 10.75f},
            {16.00f, 19.50f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };
        constexpr float kTitleInkRight[10][10] = {
            {47.00f, 46.25f, 47.25f, 47.75f, 45.25f, 44.00f, 47.00f, 47.00f, 34.00f, 38.25f},
            {47.00f, 44.50f, 48.25f, 47.00f, 48.25f, 44.25f, 49.00f, 46.00f, 45.00f, 44.50f},
            {45.00f, 47.00f, 48.00f, 48.25f, 47.75f, 44.25f, 48.75f, 37.00f, 45.00f, 42.25f},
            {43.75f, 44.50f, 43.50f, 42.75f, 44.25f, 44.25f, 43.50f, 32.00f, 40.25f, 32.25f},
            {35.75f, 41.00f, 31.50f, 34.00f, 34.50f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
            {44.50f, 44.50f, 42.25f, 43.75f, 43.00f, 40.25f, 43.50f, 42.00f, 33.00f, 38.75f},
            {44.00f, 34.00f, 47.00f, 43.00f, 44.25f, 44.50f, 44.75f, 40.25f, 41.75f, 38.75f},
            {43.25f, 44.25f, 48.00f, 44.50f, 45.25f, 41.25f, 46.75f, -1.0f, 42.75f, -1.0f},
            {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 48.25f, 48.00f, 43.25f, 31.25f, 40.25f},
            {33.00f, 31.25f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f},
        };

        // A picture: kScale texels a game texel (the font pages'; about the screen's own at 1440 lines, the GPU's levels
        // below it). The menus' capitals as high as their 17 white rows (the H, measured on the page), the help's as
        // their 15 (the help's font drawn at 0.9 of it). The fonts as drawn with a thin black outline round them (0.65 of
        // a game texel: a thicker one filled the gaps between letters); the shadow (the black page's draw) the letter itself, a quarter of
        // a game texel fuller, its edge soft (spread over a game texel).
        constexpr float kScale = 4.0f;
        constexpr float kCellBaseline = 18.0f, kCapsBaseline = 14.0f; // the H's white rows' end in their cells
        constexpr float kShadow = 1.0f, kShadowSoft = 4.0f; // picture texels
        constexpr int kPad = 40;                            // picture texels round each letter (its distance field's reach: the halo's)
        // The EB Garamond and Della Respira faces' halo in place of an outline (a black outline round its letters looked drawn, a
        // cartoon's): the letters' shape made fuller and blurred (a Gaussian), black, its blur's middle darker still: as
        // if printed over a soft shadow (the menus', the titles' and the timer's, below).
        struct Halo
        {
            float width, soft, opacity; // picture texels, picture texels, the blur's middle's darkness
            int dx = 0, dy = 0;         // picture texels it is moved by (right, down)
        };
        // The menus' 0.65 dark (at full, it darkened the ground by two thirds at the letters' edge: a dark smudge round
        // them; 08/12), 0.6 as wide (2.25, 5.25: it reached 2.5 strokes from the letters, a cloud; about one now). The
        // timer's left as it is.
        constexpr Halo kTextHalo{2.25f, 5.25f, 0.65f};
        // The titles': as the menus' on the screen (their picture's texels smaller there: 0.56 of a screen's pixel at 1440
        // lines, the menus' about 1).
        // 0.65 dark as the menus', moved 4 texels right and down (2 pixels at 1440 lines: the steel lit from the top
        // left stands above the band).
        constexpr Halo kTitleHalo{6.5f, 9.0f, 0.65f, 4, 4};
        // The timer's: the titles' (its strong one, 9, 12, 1.8, a black block round its figures, left: 08/12, the
        // comparison's 4; made 1.6 times as large, as large on the screen as the titles', a cloud round them).
        constexpr Halo kTimerHalo{6.5f, 9.0f, 0.65f, 4, 4};
        // The titles drawn 0.8 as wide as the font (Della Respira's capitals wide and round beside the game's narrow ones:
        // the comparison of 08/12, 5), fuller (7 picture texels round their edge; 5 before: the comparison of 08/12, 3), 0.09 em further apart (0.02 and
        // the font's own gaps, less the 14 texels its fullness took from them: the letters touched; 08/12, A).
        constexpr float kTitleNarrow = 0.75f;
        // The titles' shape matched to the game's (the comparison of 08/12, A3 at 105 %): its strokes as thick, its
        // letters 0.75 as wide, 1.085 as high (1.05 before, stretched downward: their top kept; 1.10 went a little past the game's foot, 08/12), all 0.855 as large (capitals 32.9, strokes 8.55: its proportions kept; 0.9 before, 104 pixels
        // high against the game's metal's 90, its black outline left out of it), 0.12 em apart, about the game's capitals' middle.
        constexpr float kTitleSquash = 1.085f;
        constexpr float kEdge = 180.0f, kPerTexel = kEdge / kPad;
        // EB Garamond's own underline (its post table): 100 units under the baseline, 50 thick.
        constexpr float kUnderlinePosition = -100.0f, kUnderlineThickness = 50.0f;

        // A ligature of the font's (its liga feature, as HarfBuzz applies it): two letters drawn as one glyph.
        struct Ligature
        {
            char32_t first, second, third; // third 0: of two letters
            int glyph;
        };
        constexpr Ligature kGaramondLigatures[] = {{U'f', U'f', U'i', 113}, {U'f', U'f', U'l', 114}, {U'f', U'f', 0, 112},
                                                   {U'f', U'i', 0, 115},     {U'f', U'l', 0, 116}};
        // The game's titles' steel (CHOIX DU MODE, measured on the game's picture without the texture pack, 08/12): its
        // light, dark to lit, to colours. The reference for the 3D font's colours: another colour of the game's titles
        // (gold, red), measured the same way, would be another ramp; a tint asked for scales this one.
        struct RampStop
        {
            float at, r, g, b;
        };
        // The game's title's colours at each light of ours, as many of its texels as of ours below each (its picture on
        // the screen, its metal's colours in order, against our light's): the game's filter taken out of them (our white
        // shows 229, 245, 248 on the screen: its colours divided by that, 08/12). Neutral greys (its cyan the filter's).
        constexpr RampStop kTitleRamp[] = {{0.000f, 0, 0, 0}, {0.150f, 39, 45, 50}, {0.300f, 65, 71, 78}, {0.400f, 91, 97, 104}, {0.500f, 105, 111, 116}, {0.600f, 121, 124, 128}, {0.700f, 168, 169, 171}, {0.800f, 229, 229, 229}, {0.900f, 249, 249, 249}, {1.000f, 255, 255, 255}}; // the original's share of each grey, its darks a little blue (08/12, K3; the game tints it blue-grey itself)
        constexpr float kRampFacing = 1.0f, kRampEnds = 1.6f;
        // The titles' metal's light (metalStyle 2), on its bevel's faces (their normal from the field's slope): an ambient
        // share, a key light from the left (5 degrees up, 20 above the letters' plane) and a soft fill toward us, raised
        // (08/12, T1: key 0.25, fill 0.45, the fill 22 degrees from us); the dark rim's depth (picture texels); the faces' grain (brushed metal).
        constexpr float kAmbient = 0.3f, kKey = 0.25f, kFill = 0.45f, kRimDepth = 5.0f, kGrain = 0.01f;
        constexpr float kKeyX = -0.9359f, kKeyY = -0.0818f, kKeyZ = 0.3420f, kFillX = -0.3295f, kFillY = -0.4703f, kFillZ = 0.8187f;
        // The right light (09/12, K) and the band of light (its middle, its tilt per capital's height across, its width,
        // its sides' light and its middle's).
        constexpr float kRight = 0.30f, kRightX = 0.80f, kRightY = -0.45f, kRightZ = 0.40f;
        constexpr float kContrast = 2.0f, kContrastLift = 1.26f;
        constexpr float kHighlights = 0.5f, kToWhite = 0.3f; // wider highlights, the brightest toward white (all palettes)
        constexpr float kBandMiddle = 0.5f, kBandTilt = 0.03f, kBandWide = 0.26f, kBandLow = 0.82f, kBandRise = 0.2f;
        // The letter's height's darkening: none at kBandAt of it from its top, kBandDrop at its top and foot.
        constexpr float kBandAt = 0.3f, kBandDrop = 0.2f;
        // Its brush's streaks: their length and thickness (picture texels), their two sizes' share.
        constexpr float kBrushLong = 220.0f, kBrushThin = 0.018f, kBrushA = 0.6f; // the finest (08/12, 6)
        // A value noise (0 to 1), smooth between the corners of a grid of cells (cx by cy texels).
        float grainAt(float x, float y, float cx, float cy, uint32_t seed)
        {
            auto hash = [seed](int i, int j)
            {
                uint32_t hsh = static_cast<uint32_t>(i) * 374761393u + static_cast<uint32_t>(j) * 668265263u + seed * 2246822519u;
                hsh = (hsh ^ (hsh >> 13)) * 1274126177u;
                return static_cast<float>((hsh ^ (hsh >> 16)) & 0xFFFFu) / 65535.0f;
            };
            const float fx = x / cx, fy = y / cy;
            const int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
            float tx = fx - ix, ty = fy - iy;
            tx = tx * tx * (3.0f - 2.0f * tx), ty = ty * ty * (3.0f - 2.0f * ty);
            const float a = hash(ix, iy) + (hash(ix + 1, iy) - hash(ix, iy)) * tx;
            const float b = hash(ix, iy + 1) + (hash(ix + 1, iy + 1) - hash(ix, iy + 1)) * tx;
            return a + (b - a) * ty;
        }
        // The fight's titles' gold (a little redder, half as much again; a touch more coloured, 12 %: 09/12) and blue (08/12): at each of the steel's stops, the colour of the game's own gold title
        // (PARFAIT) or blue (COMBAT 1) at the same share of its texels (as many below it as of the steel's below the stop).
        constexpr RampStop kGoldRamp[] = {{0.000f, 0, 0, 0}, {0.150f, 63, 37, 16}, {0.300f, 117, 81, 42}, {0.400f, 156, 104, 49}, {0.500f, 188, 121, 55}, {0.600f, 191, 123, 56}, {0.700f, 229, 164, 66}, {0.800f, 250, 202, 86}, {0.900f, 255, 232, 111}, {1.000f, 251, 247, 176}};
        // The timer's red (its last seconds; made from the game's red, 240 80 72, as the gold: 09/12, not measured yet).
        constexpr RampStop kRedRamp[] = {{0.000f, 0, 0, 0}, {0.150f, 60, 14, 12}, {0.300f, 112, 26, 22}, {0.400f, 150, 36, 30}, {0.500f, 184, 46, 38}, {0.600f, 200, 54, 44}, {0.700f, 228, 74, 60}, {0.800f, 246, 112, 92}, {0.900f, 255, 170, 150}, {1.000f, 255, 225, 210}};
        constexpr RampStop kBlueRamp[] = {{0.000f, 0, 0, 0}, {0.150f, 20, 28, 55}, {0.300f, 53, 78, 145}, {0.400f, 77, 114, 190}, {0.500f, 87, 132, 210}, {0.600f, 90, 137, 213}, {0.700f, 112, 164, 227}, {0.800f, 172, 213, 248}, {0.900f, 208, 243, 255}, {1.000f, 219, 249, 255}};
        // Worn metal (kTitleWorn): its scratches' share, length and width (picture texels), its pits' share, its glint's.
        constexpr float kScratch = 0.0604529f, kScratchLong = 26.0f, kScratchWide = 1.2f, kPits = 0.0431807f, kGlint = 0.35f;
        // The fight's titles' black outline (kTitleOutlined), picture texels (a third of the first's: 08/12, C2).
        constexpr float kFightOutline = 3.5f;
        uint32_t wearHash(int i, int j, uint32_t seed)
        {
            uint32_t h = static_cast<uint32_t>(i) * 374761393u + static_cast<uint32_t>(j) * 668265263u + seed * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            return h ^ (h >> 16);
        }
        // Scratches: a few short straight marks in each cell (any direction), dark along them, fading at their ends; 0 to 1.
        float scratchAt(float x, float y)
        {
            const float cell = kScratchLong * 0.8f;
            const int cx = static_cast<int>(std::floor(x / cell)), cy = static_cast<int>(std::floor(y / cell));
            float mark = 0.0f;
            for (int j = cy - 1; j <= cy + 1; ++j)
                for (int i = cx - 1; i <= cx + 1; ++i)
                    for (uint32_t k = 0; k < 2u; ++k)
                    {
                        const uint32_t h = wearHash(i, j, 7u + k);
                        if ((h & 3u) == 0u)
                            continue; // a cell a quarter of the time without
                        const float ox = (static_cast<float>((h >> 2) & 255u) / 255.0f + static_cast<float>(i)) * cell;
                        const float oy = (static_cast<float>((h >> 10) & 255u) / 255.0f + static_cast<float>(j)) * cell;
                        const float angle = static_cast<float>((h >> 18) & 255u) / 255.0f * 3.14159265f;
                        const float len = kScratchLong * (0.4f + 0.6f * static_cast<float>((h >> 26) & 63u) / 63.0f);
                        const float dx = x - ox, dy = y - oy, ca = std::cos(angle), sa = std::sin(angle);
                        const float along = dx * ca + dy * sa, across = -dx * sa + dy * ca;
                        if (std::fabs(along) > len * 0.5f)
                            continue;
                        const float fade = 1.0f - std::pow(std::fabs(along) / (len * 0.5f), 2.0f);
                        mark = std::max(mark, fade * std::exp(-(across * across) / (kScratchWide * kScratchWide)));
                    }
            return mark;
        }
        // Pits: small dark specks (a fine noise's darkest).
        float pitAt(float x, float y)
        {
            const uint32_t h = wearHash(static_cast<int>(std::floor(x / 2.5f)), static_cast<int>(std::floor(y / 2.5f)), 31u);
            const float r = static_cast<float>(h & 1023u) / 1023.0f;
            return r > 0.93f ? (r - 0.93f) / 0.07f : 0.0f;
        }
        // Marble (kTitleMarble): its veins' share (darker), their scale (picture texels) and their waviness (08/12, C2: scratches half as dark; the veins lighter, 0.25: 09/12; all three a quarter lighter, 09/12).
        constexpr float kMarble = 0.0647711f, kMarbleScale = 90.0f, kMarbleTurb = 5.0f, kMarbleSharp = 6.0f;
        float valueNoise(float x, float y, uint32_t seed)
        {
            const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
            float tx = x - static_cast<float>(ix), ty = y - static_cast<float>(iy);
            tx = tx * tx * (3.0f - 2.0f * tx), ty = ty * ty * (3.0f - 2.0f * ty);
            auto h = [seed](int i, int j) { return static_cast<float>(wearHash(i, j, seed) & 65535u) / 65535.0f; };
            const float a = h(ix, iy) + (h(ix + 1, iy) - h(ix, iy)) * tx, b = h(ix, iy + 1) + (h(ix + 1, iy + 1) - h(ix, iy + 1)) * tx;
            return a + (b - a) * ty;
        }
        // The veins (0 to 1): a turbulence (noise at four sizes) bending stripes across, sharpened to thin lines.
        float marbleAt(float x, float y)
        {
            float turb = 0.0f, amp = 1.0f, f = 1.0f / kMarbleScale;
            for (int o = 0; o < 4; ++o, amp *= 0.5f, f *= 2.0f)
                turb += amp * valueNoise(x * f, y * f, 41u + static_cast<uint32_t>(o));
            const float stripe = std::sin((x * 0.6f + y) / kMarbleScale * 3.14159265f + kMarbleTurb * turb);
            return std::pow(1.0f - std::fabs(stripe), kMarbleSharp);
        }
        float rampChannel(float light, int shift, uint32_t palette)
        {
            const RampStop *ramp = palette == 1u ? kGoldRamp : palette == 2u ? kBlueRamp : palette == 3u ? kRedRamp : kTitleRamp;
            const size_t n = palette == 1u ? std::size(kGoldRamp) : palette == 2u ? std::size(kBlueRamp) : palette == 3u ? std::size(kRedRamp) : std::size(kTitleRamp);
            auto pick = [shift](const RampStop &s) { return shift == 16 ? s.b : shift == 8 ? s.g : s.r; }; // R low byte
            if (light <= ramp[0].at)
                return pick(ramp[0]);
            for (size_t i = 1; i < n; ++i)
                if (light <= ramp[i].at)
                {
                    const float t = (light - ramp[i - 1].at) / (ramp[i].at - ramp[i - 1].at);
                    return pick(ramp[i - 1]) + (pick(ramp[i]) - pick(ramp[i - 1])) * t;
                }
            return pick(ramp[n - 1]);
        }

        struct FaceInfo
        {
            const uint8_t *data;
            float capHeight; // game texels
            float outline;   // picture texels
            const Pair *pairs;
            size_t pairCount;
            const Ligature *ligatures;
            size_t ligatureCount;
            const Halo *halo;    // a soft dark halo round the letters in place of their outline (none: the outline)
            bool tabular;        // each letter in a cell as wide as the widest figure's, in its middle (the timer's)
            char32_t reference;  // the letter capHeight measures (the H; the timer's figures: the 4, its font has no H)
            float letterSpacing; // added between two letters, in ems
            float bold = 0.0f;   // picture texels added round the letters' edge (fuller)
            bool ridge = false;  // cut as a roof (the titles': chiselled metal, lit from the top left)
            float across = 1.0f; // its pictures' width as drawn, of the font's (the titles' narrower, the timer's wider)
            // Cut as a roof: its metal's light (1: as cut), and its top and foot darker than its middle by this much
            // (a gradient: the game's titles, lighter across their middle; 0: none, the middle a touch darker instead).
            float metal = 1.0f, ends = 0.0f;
            float squash = 1.0f; // its pictures' height as drawn, of the font's (the titles' lower)
            bool squareBold = false; // its fullness with square corners (a serif's end kept square, not rounded)
            int metalStyle = 0;  // the titles' metal: 0 two flat slopes; 1 as the game's (a rounded lit edge, a lighter
                                 // shaded slope darkening to its edge, a softer ridge)
        };
        // The small capitals' (their H's white rows 3 to 14: 11) with EB Garamond too.
        const FaceInfo kFaces[] = {
            // EB Garamond's letters 0.05 em further apart than the font's own (they touched: KILIK; the comparison of 08/12, 3),
            // its capitals 0.9 of the game's (15.3 of 17, 9.9 of 11: wider and airier than its letters, it took more room).
            {kGaramond, 15.3f, 0.0f, kGaramondPairs, std::size(kGaramondPairs), kGaramondLigatures, std::size(kGaramondLigatures), &kTextHalo, false, U'H', 0.05f},
            // The help: BIZ UDPMincho Regular, its capitals 0.81 of the game's (12.15 of 15; 13.5 before: 10 % smaller, validated 08/12), the menus' soft halo round it in
            // place of its thin outline (the game's four black copies left out), a texel fuller (08/12, 2),
            // 0.05 em further apart (the space its fullness took, given back, and a little more: 1.5 pixels a gap at 1440
            // lines, 0.034 did not show; the r touched the t in Participez, the font has no pair adjustments; 08/12), its fi and fl ligatures left out (the i
            // joined to the f in Confirmer; 08/12). EB Garamond Medium tried (08/12): the
            // menus' own font, the help lost its own look.
            {kBiz, 12.15f, 0.0f, nullptr, 0u, nullptr, 0u, &kTextHalo, false, U'H', 0.05f, 1.0f},
            {kGaramond, 9.9f, 0.0f, kGaramondPairs, std::size(kGaramondPairs), kGaramondLigatures, std::size(kGaramondLigatures), &kTextHalo, false, U'H', 0.05f},
            // The fight's timer: Della Respira (Cinzel before: the comparison of 08/12, 2c), its figures (its 4) as high as
            // the game's (their white 41.5 rows; 1.1 of them took the frame's height, their top at the screen's), fuller (9
            // texels: the comparison's 4), cut as a roof as the titles, 1.375 as wide as the font (as wide on the screen as
            // at 1.1 high and 1.25: its figures narrow in the frame). Its two figures 0.15 em further apart (0.07 before: the frame's oval wide round them; 08/12, 3), each in a fixed cell (the left one did
            // not stay where it was when the right one changed: a 1 is narrower than an 8).
            {kDellaRespira, 41.5f, 0.0f, kDellaRespiraPairs, std::size(kDellaRespiraPairs), nullptr, 0u, &kTimerHalo, true, U'4', 0.15f, 9.0f, true, 1.375f, 0.84f, 0.12f, 1.0f, true, 2}, // the titles' metal too (09/12, 1)
            // Its infinite sign: EB Garamond's ∞ (Della Respira has none; Cinzel's, of an even stroke, looked plain), cut as a
            // roof as the figures, 91 texels across (1.43 of
            // the game's 64: larger, the comparison of 08/12, 1): its H 81.4 (the ∞ 736 units across, the H 658 high).
            {kGaramond, 81.4f, 0.0f, kGaramondPairs, std::size(kGaramondPairs), nullptr, 0u, &kTimerHalo, false, U'H', 0.0f, 16.0f, true, 1.0f, 0.84f, 0.12f, 1.0f, true, 2}, // the titles' metal too (09/12)
            // The titles: Della Respira, plain white for now (its metal started again from nothing on its new shape, 08/12),
            // its capitals as high as the game's (their H's light rows 3.5 to 42: 38.5), its
            // metal 0.84 as light, its top and foot darker (0.45, a gradient: the game's titles, lighter across their middle;
            // 08/12, 4),
            // fuller, cut as a roof (the comparison of 08/12, the ridge's 2).
            {kDellaRespiraTitle, 32.9f, 0.0f, kDellaRespiraPairs, std::size(kDellaRespiraPairs), nullptr, 0u, &kTitleHalo, false, U'H', 0.12f, 8.55f, true, kTitleNarrow, 0.84f, 0.12f, kTitleSquash, true, 2},
        };
        constexpr int kFaceCount = 6;

        struct Loaded
        {
            stbtt_fontinfo info;
            float scale = 1.0f; // font units to picture texels
        };
        Loaded &loaded(Face face)
        {
            static Loaded faces[kFaceCount];
            static std::once_flag once;
            std::call_once(once, []
                           {
                               for (int f = 0; f < kFaceCount; ++f)
                               {
                                   stbtt_InitFont(&faces[f].info, kFaces[f].data, stbtt_GetFontOffsetForIndex(kFaces[f].data, 0));
                                   int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                                   // (A font without its reference letter: its box left at 0, the scale left at 1, no division
                                   // by a height read from nothing.)
                                   if (stbtt_GetCodepointBox(&faces[f].info, static_cast<int>(kFaces[f].reference), &x0, &y0, &x1, &y1) && y1 > y0)
                                       faces[f].scale = kFaces[f].capHeight * kScale / static_cast<float>(y1 - y0);
                               }
                           });
            return faces[static_cast<int>(face)];
        }

        // The space between two letters (font units): the font's own pair adjustments.
        int pairAdjust(Face face, char32_t first, char32_t second)
        {
            const FaceInfo &f = kFaces[static_cast<int>(face)];
            const Pair *begin = f.pairs, *end = f.pairs + f.pairCount;
            if (!begin)
                return 0;
            const Pair *it = std::lower_bound(begin, end, std::make_pair(first, second), [](const Pair &p, const std::pair<char32_t, char32_t> &k)
                                              { return p.first != k.first ? p.first < k.first : p.second < k.second; });
            return it != end && it->first == first && it->second == second ? it->adjust : 0;
        }

        // A letter's distance field (inside high), made once.
        struct Field
        {
            std::vector<uint8_t> values;
            int width = 0, height = 0, x = 0, y = 0;
        };
        std::mutex g_fieldsMutex;
        std::map<std::pair<int, int>, Field> g_fields;
        // By the font's glyph (a letter's, or a ligature's).
        const Field &field(Face face, int glyph)
        {
            const auto key = std::make_pair(static_cast<int>(face), glyph);
            {
                std::lock_guard<std::mutex> lock(g_fieldsMutex);
                auto it = g_fields.find(key);
                if (it != g_fields.end())
                    return it->second;
            }
            Field f;
            Loaded &l = loaded(face);
            if (unsigned char *sdf = stbtt_GetGlyphSDF(&l.info, l.scale, glyph, kPad, static_cast<unsigned char>(kEdge), kPerTexel, &f.width,
                                                       &f.height, &f.x, &f.y))
            {
                f.values.assign(sdf, sdf + static_cast<size_t>(f.width) * f.height);
                stbtt_FreeSDF(sdf, nullptr);
            }
            std::lock_guard<std::mutex> lock(g_fieldsMutex);
            return g_fields.emplace(key, std::move(f)).first->second; // a map's elements stay where they are
        }

        // The fonts' letters' fields made beforehand, in the background, once the option is on: a screen's lines are then
        // put together at once (each letter's field made in the draw took a tenth of a second, the screen hung).
        void warm()
        {
            static std::once_flag once;
            std::call_once(once, []
                           {
                               std::thread([]
                                           {
                                               for (const char32_t *row : kMenuRows)
                                                   for (const char32_t *c = row; *c; ++c)
                                                       if (*c != U'\1')
                                                           field(Face::Menu, stbtt_FindGlyphIndex(&loaded(Face::Menu).info, static_cast<int>(*c)));
                                               for (const char32_t *row : kHelpRows)
                                                   for (const char32_t *c = row; *c; ++c)
                                                       field(Face::Help, stbtt_FindGlyphIndex(&loaded(Face::Help).info, static_cast<int>(*c)));
                                               for (const Ligature &lig : kGaramondLigatures)
                                                   field(Face::Menu, lig.glyph);
                                               field(Face::TimerSign, stbtt_FindGlyphIndex(&loaded(Face::TimerSign).info, 0x221E));
                                               for (char32_t c : std::u32string_view(U"0123456789"))
                                                   field(Face::Timer, stbtt_FindGlyphIndex(&loaded(Face::Timer).info, static_cast<int>(c)));
                                               for (const char32_t *row : kTitleRows)
                                                   for (const char32_t *c = row; *c; ++c)
                                                       if (*c != U'\1')
                                                           field(Face::Title, stbtt_FindGlyphIndex(&loaded(Face::Title).info, static_cast<int>(*c)));
                                               for (const char32_t *row : kCapsRows)
                                                   for (const char32_t *c = row; *c; ++c)
                                                       if (*c != U'\1')
                                                           field(Face::Caps, stbtt_FindGlyphIndex(&loaded(Face::Caps).info, static_cast<int>(*c)));
                                           })
                                   .detach();
                           });
        }

        Word make(Face face, const std::vector<Line> &lines, bool shadow, bool underline, uint32_t colour, uint32_t bottom, uint32_t middle)
        {
            Loaded &l = loaded(face);
            const float scale = l.scale, outline = kFaces[static_cast<int>(face)].outline;
            int ascent, descent, gap;
            stbtt_GetFontVMetrics(&l.info, &ascent, &descent, &gap);
            const int above = static_cast<int>(std::ceil(ascent * scale)) + kPad, below = static_cast<int>(std::ceil(-descent * scale)) + kPad;
            // Each line's pen: its first letter's ink (its outline's edge) at its offset from kPad, the advances and the
            // font's pair adjustments after it.
            struct Placed
            {
                std::vector<int> glyphs, pens;
                float end = 0.0f;
            };
            const FaceInfo &info = kFaces[static_cast<int>(face)];
            std::vector<Placed> placed(lines.size());
            int width = 0, height = 0;
            float inkWidth = 0.0f; // the first line's (its outline's edges)
            for (size_t n = 0; n < lines.size(); ++n)
            {
                const std::u32string &text = lines[n].text;
                // Its glyphs: a letter each, two as one where the font has a ligature for them.
                std::vector<int> &glyphs = placed[n].glyphs;
                std::vector<char32_t> firsts, lasts; // each glyph's letters (the pair adjustments go by them)
                for (size_t i = 0; i < text.size(); ++i)
                {
                    // The longest first (ffi before ff).
                    int glyph = 0;
                    size_t taken = 1;
                    for (size_t k = 0; k < info.ligatureCount && !glyph; ++k)
                    {
                        const Ligature &lig = info.ligatures[k];
                        const size_t length = lig.third ? 3u : 2u;
                        if (i + length <= text.size() && text[i] == lig.first && text[i + 1] == lig.second && (!lig.third || text[i + 2] == lig.third))
                            glyph = lig.glyph, taken = length;
                    }
                    firsts.push_back(text[i]);
                    if (glyph)
                        i += taken - 1;
                    else
                        glyph = stbtt_FindGlyphIndex(&l.info, static_cast<int>(text[i]));
                    lasts.push_back(text[i]);
                    glyphs.push_back(glyph);
                }
                // The advances (and pair adjustments) between the glyphs; the ink from the first's left to the last's right.
                std::vector<float> steps;
                for (size_t i = 0; i + 1 < glyphs.size(); ++i)
                {
                    int advance, bearing;
                    stbtt_GetGlyphHMetrics(&l.info, glyphs[i], &advance, &bearing);
                    steps.push_back((advance + pairAdjust(face, lasts[i], firsts[i + 1])) * scale + info.letterSpacing * scale / stbtt_ScaleForMappingEmToPixels(&l.info, 1.0f));
                }
                float inkStart = 0.0f, inkEnd = 0.0f;
                if (!glyphs.empty())
                {
                    int x0, y0, x1, y1;
                    stbtt_GetGlyphBitmapBox(&l.info, glyphs[0], scale, scale, &x0, &y0, &x1, &y1);
                    inkStart = static_cast<float>(x0);
                    float last = 0.0f;
                    for (float step : steps)
                        last += step;
                    stbtt_GetGlyphBitmapBox(&l.info, glyphs.back(), scale, scale, &x0, &y0, &x1, &y1);
                    inkEnd = last + static_cast<float>(x1);
                }
                // A width asked for (the small capitals: the game's line's): the same space added between every two glyphs.
                float track = 0.0f;
                if (lines[n].width > 0 && glyphs.size() > 1u)
                    track = (static_cast<float>(lines[n].width) - 2.0f * outline - (inkEnd - inkStart)) / static_cast<float>(glyphs.size() - 1u);
                if (n == 0u)
                    inkWidth = inkEnd - inkStart + 2.0f * outline + track * static_cast<float>(glyphs.size() > 1u ? glyphs.size() - 1u : 0u);
                float pen = static_cast<float>(kPad + lines[n].dx) + outline - inkStart;
                if (info.tabular)
                {
                    // Fixed cells: as wide as the widest figure's advance, each glyph's ink in its middle (its advance in its
                    // middle put the 4's, the 6's ink a pixel or two off it: the pair off the frame's middle, by its
                    // figures; 08/12); the line's ink taken as its cells (its place does not depend on its figures).
                    float cell = 0.0f;
                    for (char32_t c = U'0'; c <= U'9'; ++c)
                    {
                        int advance, bearing;
                        stbtt_GetCodepointHMetrics(&l.info, static_cast<int>(c), &advance, &bearing);
                        cell = std::max(cell, advance * scale);
                    }
                    const float spacing = info.letterSpacing * scale / stbtt_ScaleForMappingEmToPixels(&l.info, 1.0f);
                    pen = static_cast<float>(kPad + lines[n].dx);
                    for (size_t i = 0; i < glyphs.size(); ++i)
                    {
                        int ix0, iy0, ix1, iy1;
                        stbtt_GetGlyphBitmapBox(&l.info, glyphs[i], scale, scale, &ix0, &iy0, &ix1, &iy1);
                        placed[n].pens.push_back(static_cast<int>(std::lround(pen + cell * 0.5f - (ix0 + ix1) * 0.5f)));
                        pen += cell + (i + 1 < glyphs.size() ? spacing : 0.0f);
                    }
                    if (n == 0u)
                        inkWidth = pen - static_cast<float>(kPad + lines[n].dx);
                }
                else
                    for (size_t i = 0; i < glyphs.size(); ++i)
                    {
                        placed[n].pens.push_back(static_cast<int>(std::lround(pen)));
                        if (i < steps.size())
                            pen += steps[i] + track;
                    }
                if (!glyphs.empty() && !info.tabular)
                {
                    int advance, bearing;
                    stbtt_GetGlyphHMetrics(&l.info, glyphs.back(), &advance, &bearing);
                    pen += advance * scale;
                }
                placed[n].end = pen;
                // The picture as wide as the line's advances, or its last glyph's ink if that reaches further (a sign wider
                // than its advance: the timer's ∞).
                float right = pen;
                if (!glyphs.empty())
                {
                    int x0, y0, x1, y1;
                    stbtt_GetGlyphBitmapBox(&l.info, glyphs.back(), scale, scale, &x0, &y0, &x1, &y1);
                    right = std::max(right, static_cast<float>(placed[n].pens.back() + x1) + outline);
                }
                width = std::max(width, static_cast<int>(std::ceil(right)) + kPad);
                height = std::max(height, above + lines[n].dy + below);
            }
            const int w = std::max(width, 1), h = std::max(height, 1);
            // The letters' distance fields, joined: the nearest letter's at each texel.
            std::vector<uint8_t> joined(static_cast<size_t>(w) * h, 0);
            for (size_t n = 0; n < lines.size(); ++n)
            {
                const int baseline = above + lines[n].dy;
                for (size_t i = 0; i < placed[n].glyphs.size(); ++i)
                {
                    const Field &f = field(face, placed[n].glyphs[i]);
                    for (int y = 0; y < f.height; ++y)
                        for (int x = 0; x < f.width; ++x)
                        {
                            const int xx = placed[n].pens[i] + f.x + x, yy = baseline + f.y + y;
                            if (xx >= 0 && xx < w && yy >= 0 && yy < h)
                            {
                                uint8_t &d = joined[static_cast<size_t>(yy) * w + xx];
                                d = std::max(d, f.values[static_cast<size_t>(y) * f.width + x]);
                            }
                        }
                }
                // Underlined (the menus' chosen line): the font's own underline across the line (its first letter's
                // origin to its last advance), joined to the letters' fields as one of them (the same outline and edges).
                if (underline && !placed[n].pens.empty())
                {
                    const float top = baseline - (kUnderlinePosition + kUnderlineThickness * 0.5f) * scale;
                    const float foot = baseline - (kUnderlinePosition - kUnderlineThickness * 0.5f) * scale;
                    const float left = static_cast<float>(placed[n].pens.front()), right = placed[n].end;
                    for (int y = std::max(0, static_cast<int>(top) - kPad); y < std::min(h, static_cast<int>(foot) + kPad + 1); ++y)
                        for (int x = std::max(0, static_cast<int>(left) - kPad); x < std::min(w, static_cast<int>(right) + kPad + 1); ++x)
                        {
                            const float cx = x + 0.5f, cy = y + 0.5f;
                            const float dx = std::max(left - cx, cx - right), dy = std::max(top - cy, cy - foot);
                            // Signed distance to the bar (inside positive): the nearest edge inside, the corner's outside.
                            const float inside = dx <= 0.0f && dy <= 0.0f ? std::min(-dx, -dy)
                                                                         : -std::sqrt(std::max(dx, 0.0f) * std::max(dx, 0.0f) + std::max(dy, 0.0f) * std::max(dy, 0.0f));
                            const float value = std::clamp(kEdge + inside * kPerTexel, 0.0f, 255.0f);
                            uint8_t &d = joined[static_cast<size_t>(y) * w + x];
                            d = std::max(d, static_cast<uint8_t>(std::lround(value)));
                        }
                }
            }
            // White inside the letter, black out to the outline's edge (the shadow: black, the letter a little fuller,
            // its edge soft), the edges smoothed over a texel.
            auto texture = std::make_shared<bozo::render::Texture>();
            texture->width = static_cast<uint32_t>(w), texture->height = static_cast<uint32_t>(h);
            texture->rgba.resize(static_cast<size_t>(w) * h);
            const float capPixels = info.capHeight * kScale;
            // Fuller with square corners (squareBold): the letters' field's largest value within a square of the fullness
            // about each texel (the shape grown by a square: a serif's end stays square; grown round, a stretched title's
            // serifs were lumps, 08/12).
            std::vector<float> grown;
            constexpr float kSquareShare = 0.7f; // 08/12, B
            if (info.bold > 0.0f && info.squareBold)
            {
                const int r = static_cast<int>(std::lround(info.bold));
                std::vector<float> raw(joined.size()), across(joined.size());
                for (size_t k = 0; k < joined.size(); ++k)
                    raw[k] = (static_cast<float>(joined[k]) - kEdge) / kPerTexel;
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                    {
                        float m = -1e9f;
                        for (int k = std::max(0, x - r); k <= std::min(w - 1, x + r); ++k)
                            m = std::max(m, raw[static_cast<size_t>(y) * w + k]);
                        across[static_cast<size_t>(y) * w + x] = m;
                    }
                grown.resize(joined.size());
                for (int x = 0; x < w; ++x)
                    for (int y = 0; y < h; ++y)
                    {
                        float m = -1e9f;
                        for (int k = std::max(0, y - r); k <= std::min(h - 1, y + r); ++k)
                            m = std::max(m, across[static_cast<size_t>(k) * w + x]);
                        grown[static_cast<size_t>(y) * w + x] = m;
                    }
            }
            // Each texel's depth inside the letters' edge as made fuller (round, or square).
            // Square grown and round grown, 0.7 and 0.3: a serif's end square, a bowl's inside round (grown square alone, an
            // O's inside came out a diamond).
            auto inside = [&](size_t k)
            {
                const float round = (static_cast<float>(joined[k]) - kEdge) / kPerTexel + info.bold;
                return grown.empty() ? round : kSquareShare * grown[k] + (1.0f - kSquareShare) * round;
            };
            // The titles' metal as the game's (metalStyle 1): each texel's depth in its stroke against its stroke's own
            // (the largest ball inside the letter that holds it: its depth at its ridge, 0 at its edge, 1 on its ridge), and
            // how thin that stroke is against the letters' main strokes (a serif's: its lit top and shaded foot made a dark
            // lump at its rounded end, 08/12; the game's serifs are lit metal, flat).
            std::vector<float> depthOf, peakOf;
            float mainStroke = 1.0f;
            if (info.ridge && info.ends > 0.0f)
            {
                depthOf.resize(joined.size());
                for (size_t k = 0; k < joined.size(); ++k)
                    depthOf[k] = std::max(0.0f, inside(k));
                peakOf.assign(joined.size(), 0.0f);
                std::vector<float> ridges;
                for (int y = 1; y + 1 < h; ++y)
                    for (int x = 1; x + 1 < w; ++x)
                    {
                        const float dq = depthOf[static_cast<size_t>(y) * w + x];
                        if (dq < 1.5f)
                            continue;
                        bool top = true;
                        for (int ny = -1; ny <= 1 && top; ++ny)
                            for (int nx = -1; nx <= 1 && top; ++nx)
                                top = depthOf[static_cast<size_t>(y + ny) * w + x + nx] <= dq;
                        if (!top)
                            continue;
                        ridges.push_back(dq);
                        const int r = static_cast<int>(std::ceil(dq));
                        for (int yy = std::max(0, y - r); yy <= std::min(h - 1, y + r); ++yy)
                            for (int xx = std::max(0, x - r); xx <= std::min(w - 1, x + r); ++xx)
                                if ((xx - x) * (xx - x) + (yy - y) * (yy - y) <= dq * dq)
                                {
                                    float &pk = peakOf[static_cast<size_t>(yy) * w + xx];
                                    pk = std::max(pk, dq);
                                }
                    }
                if (!ridges.empty())
                {
                    std::sort(ridges.begin(), ridges.end());
                    mainStroke = std::max(1.0f, ridges[ridges.size() * 9 / 10]);
                }
            }
            for (size_t i = 0; i < texture->rgba.size(); ++i)
            {
                const float d = inside(i); // texels inside the letter's edge
                const float white = shadow ? 0.0f : std::clamp(d + 0.5f, 0.0f, 1.0f);
                float cover = shadow ? std::clamp((d + kShadow) / kShadowSoft + 0.5f, 0.0f, 1.0f)
                                     : std::clamp(d + ((colour & kTitleOutlined) ? kFightOutline : outline) + 0.5f, 0.0f, 1.0f);
                float ink = white; // the letters' share of the colour, the rest black
                if (info.halo && !shadow && !(colour & kTitleBare))
                {
                    // The letters' shape 2.5 fuller, blurred (a Gaussian of 5): its edge's share at each distance outside.
                    const Halo &halo = *info.halo;
                    float shifted = d;
                    if (halo.dx || halo.dy)
                    {
                        const int x = static_cast<int>(i % static_cast<size_t>(w)) - halo.dx, y = static_cast<int>(i / static_cast<size_t>(w)) - halo.dy;
                        shifted = x >= 0 && y >= 0 ? inside(static_cast<size_t>(y) * w + x) : -1e3f;
                    }
                    const float out = std::max(0.0f, -shifted);
                    float under = std::min(1.0f, halo.opacity * 0.5f * std::erfc((out - halo.width) / (1.41421356f * halo.soft)));
                    // Faded out before the letters' fields end (kPad from their edge, the picture's side): a wide halo (the
                    // timer's) still 5 % dark there showed the picture's rectangle.
                    under *= std::clamp((static_cast<float>(kPad) - 2.0f + (static_cast<float>(joined[i]) - kEdge) / kPerTexel) / 10.0f, 0.0f, 1.0f); // the field's own distance
                    cover = white + under * (1.0f - white);
                    ink = cover > 0.0f ? white / cover : 0.0f;
                }
                // The letters' colour (white, or the names' gold: R low byte; from colour at their capitals' top to bottom at
                // their foot) over their black outline (or halo).
                const float row = static_cast<float>(i / static_cast<size_t>(w)), capTop = static_cast<float>(above) - capPixels;
                const float along = std::clamp((row - capTop) / capPixels, 0.0f, 1.0f);
                // Cut as a roof (the titles'): each slope from the letter's edge to its middle lit by its side's facing,
                // the light from the top left (the game's: the slopes facing it near white, the others half as light, a
                // sharp ridge between): the distance's rise across 4 texels (its slope's facing; across as drawn: the face's width).
                float lit = 1.0f;
                if (info.ridge && d > -1.0f)
                {
                    const size_t x = i % static_cast<size_t>(w), y = i / static_cast<size_t>(w);
                    auto at = [&](size_t xx, size_t yy) { return static_cast<float>(joined[std::min(yy, static_cast<size_t>(h - 1)) * w + std::min(xx, static_cast<size_t>(w - 1))]); };
                    const float gx = (at(x + 2u, y) - at(x >= 2u ? x - 2u : 0u, y)) / (4.0f * kPerTexel) / info.across;
                    const float gy = (at(x, y + 2u) - at(x, y >= 2u ? y - 2u : 0u)) / (4.0f * kPerTexel) / info.squash;
                    float facing = std::clamp((0.6f * gx + 0.8f * gy) / std::max(std::sqrt(gx * gx + gy * gy), 0.35f), -1.0f, 1.0f);
                    facing = std::copysign(std::pow(std::fabs(facing), 0.6f), facing);
                    if (info.metalStyle == 2)
                    {
                        // Light only (0 to 1; its colours after, kTitleRamp): each face lit by the two lights (its own shade
                        // of dark, an edge seen on every stroke); a thin dark rim at the letter's very
                        // edge (the game's: its strokes' edges 45 to 80 against 230 and 110 on their faces); the top and
                        // the foot a little darker than the middle (08/12, its metal started again).
                        const float rim = std::clamp(depthOf[i] / kRimDepth, 0.0f, 1.0f);
                        // Its face's normal (the field's slope as the bevel's, 45 degrees) and its light from each.
                        const float nl = std::sqrt(gx * gx + gy * gy + 1.0f), nx = -gx / nl, ny = -gy / nl, nz = 1.0f / nl;
                        const float key = std::max(0.0f, nx * kKeyX + ny * kKeyY + nz * kKeyZ);
                        const float fill = std::max(0.0f, nx * kFillX + ny * kFillY + nz * kFillZ);
                        float v = kAmbient + kKey * key + kFill * fill;
                        // A third light, from the right and above (weaker); a band of light across the letters' middle,
                        // nearly level (a little higher to the right): the palette gives it its colour (the gold's yellower,
                        // the blue's paler, the steel's whiter; their top and foot the palette's darker: 09/12, K).
                        v += kRight * std::max(0.0f, nx * kRightX + ny * kRightY + nz * kRightZ);
                        {
                            const float bc = kBandMiddle - kBandTilt * (static_cast<float>(i % static_cast<size_t>(w)) - 0.5f * static_cast<float>(w)) / capPixels;
                            const float bd = (along - bc) / kBandWide;
                            v *= kBandLow + (1.0f - kBandLow + kBandRise) * std::exp(-bd * bd);
                        }
                        v *= 0.55f + 0.45f * std::min(1.0f, rim * 1.5f);
                        // Brushed: streaks along (long across, short down), two sizes.
                        const float px = static_cast<float>(i % static_cast<size_t>(w)), py = static_cast<float>(i / static_cast<size_t>(w));
                        const float grain = kBrushA * grainAt(px, py, kBrushLong, kBrushThin, 1u) + (1.0f - kBrushA) * grainAt(px, py, kBrushLong * 0.3f, kBrushThin * 0.7f, 2u) - 0.5f;
                        v *= 1.0f + 2.0f * kGrain * grain;
                        // Worn: a glint along the lit faces' top (their light from the key near full), scratches and pits.
                        if (colour & kTitleWorn)
                        {
                            v += kGlint * std::pow(key, 6.0f);
                            v *= 1.0f - kScratch * scratchAt(px, py) - kPits * pitAt(px, py);
                        }
                        if (colour & kTitleMarble)
                            v *= 1.0f - kMarble * marbleAt(px, py);
                        const float band = along < kBandAt ? (kBandAt - along) / kBandAt : (along - kBandAt) / (1.0f - kBandAt);
                        lit = std::clamp(v * (1.0f - kBandDrop * std::pow(band, kRampEnds)), 0.0f, 1.0f);
                        // Its middle tones darker, its brightest kept (more contrast: the game's deep gold; 09/12, C).
                        lit = std::clamp(std::pow(lit, kContrast) * kContrastLift, 0.0f, 1.0f);
                        // Its highlights wider (the game's broad pale faces: 09/12, B).
                        {
                            const float hs = std::clamp((lit - 0.55f) / 0.35f, 0.0f, 1.0f);
                            lit = std::min(1.0f, lit + kHighlights * hs * hs * (3.0f - 2.0f * hs) * (1.0f - lit));
                        }
                    }
                    else if (info.metalStyle == 1)
                    {
                        // As the game's: the lit slope dark at its edge, rounded up to near white past a third of the way
                        // to the ridge; the shaded slope lighter (a third of the way up), darkening to its edge; the ridge
                        // between them a little soft (the game's: 230 on its lit slope, 100 to 125 on the other, 55 to 78 at
                        // its edges).
                        const float t = peakOf[i] > 0.5f ? std::clamp(depthOf[i] / peakOf[i], 0.0f, 1.0f) : 0.0f;
                        const float e = std::clamp(t / 0.30f, 0.0f, 1.0f), edge = e * e * (3.0f - 2.0f * e);
                        const float sw = std::clamp(0.5f + 0.5f * std::clamp(facing * 2.5f, -1.0f, 1.0f), 0.0f, 1.0f);
                        const float litSide = sw * sw * (3.0f - 2.0f * sw);
                        float v = litSide * (0.12f + 0.74f * edge) + (1.0f - litSide) * (0.10f + 0.30f * std::pow(t, 0.8f));
                        // A thin part (a serif: its stroke under 0.75 of the main ones', all of it under 0.45): lit metal,
                        // flat, a little darker at its very edge.
                        const float th = std::clamp((peakOf[i] / mainStroke - 0.45f) / 0.30f, 0.0f, 1.0f), thick = th * th * (3.0f - 2.0f * th);
                        v = thick * v + (1.0f - thick) * (0.68f + 0.18f * edge);
                        lit = std::clamp(v * (1.0f - info.ends * std::pow(std::fabs(2.0f * along - 1.0f), kRampEnds)), 0.0f, 1.0f);
                    }
                    else if (info.ends > 0.0f)
                    {
                        lit = std::clamp(std::pow(0.5f + 0.5f * facing, kRampFacing) *
                                             (1.0f - info.ends * std::pow(std::fabs(2.0f * along - 1.0f), kRampEnds)), 0.0f, 1.0f);
                        // A thin part (a serif: its stroke under 0.75 of the main ones', all of it under 0.45): lit metal,
                        // flat (its lit top and shaded foot made a dark lump at its rounded end, 08/12).
                        const float th = std::clamp((peakOf[i] / mainStroke - 0.45f) / 0.30f, 0.0f, 1.0f), thick = th * th * (3.0f - 2.0f * th);
                        lit = thick * lit + (1.0f - thick) * 0.72f;
                    }
                    else
                    lit = info.ends > 0.0f ? std::clamp(std::pow(0.5f + 0.5f * facing, kRampFacing) *
                                                            (1.0f - info.ends * std::pow(std::fabs(2.0f * along - 1.0f), kRampEnds)), 0.0f, 1.0f)
                                           : (0.76f + 0.30f * facing) * (1.0f - 0.06f * std::sin(3.14159265f * along));
                }
                // A middle colour (the timer's): colour at the top and the foot, middle half-way (a polished metal's light).
                auto channel = [&](int shift)
                {
                    const float top = static_cast<float>((colour >> shift) & 0xFFu), foot = static_cast<float>((bottom >> shift) & 0xFFu);
                    float c = top + (foot - top) * along;
                    if (middle != ~0u)
                        c = top + (static_cast<float>((middle >> shift) & 0xFFu) - top) * (1.0f - std::fabs(2.0f * along - 1.0f));
                    // The titles: their light (0 to 1) to the game's own title's colours (measured on its picture without
                    // the texture pack: kTitleRamp), then the colour asked for (white: as the game's; another, its tint).
                    if (info.ends > 0.0f && info.ridge)
                    {
                        // Every palette's brightest toward white (a strong highlight on metal: the gold's cream, the blue's
                        // pale, the steel's white; 09/12, B).
                        const float hw = std::clamp((lit - 0.75f) / 0.25f, 0.0f, 1.0f), ramp = rampChannel(lit, shift, (colour >> 24) & 0xFu);
                        c = std::min(255.0f, (ramp + (255.0f - ramp) * kToWhite * hw * hw) * c / 255.0f);
                    }
                    else
                        c = std::min(255.0f, c * lit);
                    return static_cast<uint32_t>(std::lround(16.0f + (c - 16.0f) * ink));
                };
                const uint32_t alpha = static_cast<uint32_t>(std::lround(255.0f * cover));
                texture->rgba[i] = (alpha << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
            }
            static std::atomic<uint64_t> serial{0};
            texture->key = 0x5454460000000000ull | ++serial, texture->version = 1;
            Word word;
            word.texture = std::move(texture);
            word.scale = kScale;
            word.baseline = static_cast<float>(above);
            word.anchor = static_cast<float>(kPad);
            word.inkWidth = inkWidth;
            return word;
        }
    }

    bool on() { return g_on.load(std::memory_order_relaxed); }
    void setOn(bool enabled)
    {
        g_on.store(enabled, std::memory_order_relaxed);
        if (enabled)
            warm();
    }

    char32_t menuLetter(float u, float v)
    {
        const int row = static_cast<int>(std::lround((v - 462.0f) / 26.0f));
        const int column = static_cast<int>(std::lround((u - 2.0f) / 22.0f));
        if (row < 0 || row > 8 || column < 0 || std::fabs(u - (2.0f + 22.0f * column)) > 1.5f || std::fabs(v - (462.0f + 26.0f * row)) > 1.5f)
            return 0;
        const char32_t *letters = kMenuRows[row];
        for (int i = 0; i < column; ++i)
            if (!letters[i])
                return 0;
        const char32_t letter = letters[column];
        return letter == U'\1' ? 0 : letter;
    }

    bool menuInk(float u, float v, float &left, float &right)
    {
        const int row = static_cast<int>(std::lround((v - 462.0f) / 26.0f));
        const int column = static_cast<int>(std::lround((u - 2.0f) / 22.0f));
        if (row < 0 || row > 8 || column < 0 || column > 22 || kInkLeft[row][column] < 0.0f)
            return false;
        left = kInkLeft[row][column], right = kInkRight[row][column];
        return true;
    }

    float spaceGap() { return 3.0f; }
    float cellBaseline() { return kCellBaseline; }

    char32_t capsLetter(float u, float v, float &left, float &right)
    {
        const int row = static_cast<int>(std::lround((v - 696.0f) / 20.0f));
        const int column = static_cast<int>(std::lround((u - 2.0f) / 16.0f));
        if (row < 0 || row > 5 || column < 0 || column > 31 || std::fabs(u - (2.0f + 16.0f * column)) > 1.5f || std::fabs(v - (696.0f + 20.0f * row)) > 1.5f)
            return 0;
        const char32_t *letters = kCapsRows[row];
        for (int i = 0; i <= column; ++i)
            if (!letters[i])
                return 0;
        if (letters[column] == U'\1')
            return 0;
        if (kCapsInkLeft[row][column] < 0.0f) // a symbol not measured: its cell's width (16) less its outline
            left = 1.0f, right = 14.0f;
        else
            left = kCapsInkLeft[row][column], right = kCapsInkRight[row][column];
        return letters[column];
    }

    float capsBaseline() { return kCapsBaseline; }

    char32_t timerLetter(float u, float v)
    {
        // The titles' big letters' figures (50 texels apart from x 1, 46 high): 4 to 0 in the row from 139, 1 to 3 at
        // the end of the row from 93.
        const int column = static_cast<int>(std::lround((u - 1.0f) / 50.0f));
        if (std::fabs(u - (1.0f + 50.0f * column)) > 1.5f)
            return 0;
        if (std::fabs(v - 139.0f) <= 1.5f && column >= 0 && column <= 6)
            return U"4567890"[column];
        if (std::fabs(v - 93.0f) <= 1.5f && column >= 7 && column <= 9)
            return U"123"[column - 7];
        // The infinite time's sign: in the row from 185, its two cells from x 401 (one sprite across them, or each).
        if (std::fabs(v - 185.0f) <= 1.5f && column == 8)
            return U'\u221e';
        if (std::fabs(v - 185.0f) <= 1.5f && column == 9)
            return U'\uffff'; // its right half: part of the one before
        return 0;
    }

    char32_t titleLetter(float u, float v, float &left, float &right)
    {
        const int row = static_cast<int>(std::lround((v - 1.0f) / 46.0f)), column = static_cast<int>(std::lround((u - 1.0f) / 50.0f));
        if (row < 0 || row > 9 || column < 0 || column > 9 || std::fabs(u - (1.0f + 50.0f * column)) > 1.5f || std::fabs(v - (1.0f + 46.0f * row)) > 1.5f)
            return 0;
        const char32_t *letters = kTitleRows[row];
        for (int i = 0; i <= column; ++i)
            if (!letters[i])
                return 0;
        if (letters[column] == U'\1' || kTitleInkLeft[row][column] < 0.0f)
            return 0;
        left = kTitleInkLeft[row][column], right = kTitleInkRight[row][column];
        return letters[column];
    }

    float titleBaseline() { return 42.5f; }
    float titleNarrow() { return kTitleNarrow; }
    float across(Face face) { return kFaces[static_cast<int>(face)].across; }
    float capHeight(Face face) { return kFaces[static_cast<int>(face)].capHeight; }
    float squash(Face face) { return kFaces[static_cast<int>(face)].squash; }

    std::u32string sentenceCase(const std::u32string &text)
    {
        // Words kept in capitals (a sigil the game writes as such), besides those with a digit (J1).
        static const std::u32string kKept[] = {U"VS", U"CPU"};
        std::u32string out = text;
        bool first = true;
        size_t i = 0;
        while (i < out.size())
        {
            size_t end = i;
            while (end < out.size() && out[end] != U' ')
                ++end;
            const std::u32string word = out.substr(i, end - i);
            bool keep = std::find(std::begin(kKept), std::end(kKept), word) != std::end(kKept);
            for (char32_t c : word)
                keep = keep || (c >= U'0' && c <= U'9');
            for (size_t k = i; k < end && !keep; ++k)
            {
                char32_t &c = out[k];
                const bool letter = (c >= U'A' && c <= U'Z') || (c >= 0xC0u && c <= 0xDEu && c != 0xD7u) || c == 0x152u;
                if (first && letter)
                {
                    first = false; // the line's first letter stays a capital
                    continue;
                }
                if (c >= U'A' && c <= U'Z')
                    c += 32u;
                else if (c >= 0xC0u && c <= 0xDEu && c != 0xD7u)
                    c += 32u;
                else if (c == 0x152u)
                    c = 0x153u;
                first = first && !letter;
            }
            if (keep)
                first = false;
            i = end + 1u;
        }
        return out;
    }

    char32_t helpLetter(float u, float v, float &left, float &right, float &foot)
    {
        const int column = static_cast<int>(std::floor(u / 20.0f)), row = static_cast<int>(std::floor(v / kHelpPitch));
        if (row < 0 || row > 2 || column < 0 || column > 50)
            return 0;
        const char32_t *letters = kHelpRows[row];
        for (int i = 0; i <= column; ++i)
            if (!letters[i])
                return 0;
        left = 20.0f * column + kHelpInkLeft[row][column];
        right = 20.0f * column + kHelpInkRight[row][column];
        foot = kHelpPitch * row + kHelpInkFoot[row][column];
        return letters[column];
    }

    namespace
    {
        // The pictures made, kept while used: past 1024 (a long session's dialogues, the Chronicle's, the credits': each
        // line a picture of up to a few hundred KB), the least recently used dropped as a new one is made (made again if
        // drawn again). A Word's address is only used within the draw that asked for it.
        using Key = std::tuple<int, std::vector<Line>, bool, bool, uint32_t, uint32_t, uint32_t>;
        struct Kept
        {
            Word word;
            uint64_t used = 0;
            bool ready = false; // made (the big titles' and the timer's: in the background, see text)
        };
        // Never destroyed (the background's thread may still wait on them when the program ends: destroyed under it, the
        // program hung at its exit).
        struct Pictures
        {
            std::mutex mutex;
            std::condition_variable jobsWaiting;
            std::map<Key, Kept> kept;
            std::deque<Key> jobs; // a draw's first, those made beforehand after
            uint64_t clock = 0;
            bool worker = false;
            // The big titles' and the timer's pictures made by a draw, kept in a file (the user folder's fonts_seen.txt)
            // and made again in the background at the next launch: a fight's titles ready before they show.
            std::mutex historyMutex;
            std::string historyPath;
            std::set<Key> inHistory;
        };
        Pictures &pictures()
        {
            static Pictures *p = new Pictures();
            return *p;
        }

        // Every picture is made in the background: a picture takes 2 to 200 ms to make (measured 09/12, letters' fields
        // ready: a menu's line 2 to 10, a help's two lines 21 and their shadow 10, the big titles' metal 50 to 200: COMBAT 1
        // 207 ms, a timer's figures 63), and made in the draw it held the frame that long at each new one (a menu's
        // description at each move, a fight's titles, their echoes' parts, the timer's each second: the picture and the
        // sound stuttered). Until it is ready (a frame or a few) the game's own letters are drawn (the draw finds no
        // picture); the pictures earlier sessions drew are made beforehand at the launch (fonts_seen.txt).
        bool inBackground(Face) { return true; }

        std::string encode(const Key &key)
        {
            const auto &[face, lines, shadow, underline, colour, bottom, middle] = key;
            std::string out = std::to_string(face) + ' ' + std::to_string(shadow) + ' ' + std::to_string(underline) + ' ' + std::to_string(colour) +
                              ' ' + std::to_string(bottom) + ' ' + std::to_string(middle) + ' ' + std::to_string(lines.size());
            for (const Line &l : lines)
            {
                out += ' ' + std::to_string(l.dx) + ',' + std::to_string(l.dy) + ',' + std::to_string(l.width) + ',';
                if (l.text.empty())
                    out += '-';
                for (size_t i = 0; i < l.text.size(); ++i)
                    out += (i ? "." : "") + std::to_string(static_cast<uint32_t>(l.text[i]));
            }
            return out;
        }

        bool decode(const std::string &text, Key &key)
        {
            std::istringstream in(text);
            int face = 0, shadow = 0, underline = 0;
            uint32_t colour = 0, bottom = 0, middle = 0;
            size_t count = 0;
            if (!(in >> face >> shadow >> underline >> colour >> bottom >> middle >> count) || face < 0 || face >= kFaceCount || count > 64u)
                return false;
            std::vector<Line> lines;
            for (size_t n = 0; n < count; ++n)
            {
                std::string item;
                if (!(in >> item))
                    return false;
                Line l;
                int read = 0;
                if (std::sscanf(item.c_str(), "%d,%d,%d,%n", &l.dx, &l.dy, &l.width, &read) != 3)
                    return false;
                std::string letters = item.substr(static_cast<size_t>(read));
                if (letters != "-")
                {
                    std::istringstream codes(letters);
                    for (std::string code; std::getline(codes, code, '.');)
                        l.text.push_back(static_cast<char32_t>(std::strtoul(code.c_str(), nullptr, 10)));
                }
                lines.push_back(std::move(l));
            }
            key = Key(face, std::move(lines), shadow != 0, underline != 0, colour, bottom, middle);
            return true;
        }

        void remember(const Key &key)
        {
            std::lock_guard<std::mutex> lock(pictures().historyMutex);
            if (pictures().historyPath.empty() || !pictures().inHistory.insert(key).second)
                return;
            std::ofstream file(pictures().historyPath, std::ios::app);
            file << encode(key) << '\n';
        }

        void work()
        {
            for (;;)
            {
                Key key;
                {
                    std::unique_lock<std::mutex> lock(pictures().mutex);
                    pictures().jobsWaiting.wait(lock, [] { return !pictures().jobs.empty(); });
                    key = std::move(pictures().jobs.front());
                    pictures().jobs.pop_front();
                }
                const auto &[face, lines, shadow, underline, colour, bottom, middle] = key;
                Word word = make(static_cast<Face>(face), lines, shadow, underline, colour, bottom, middle);
                std::lock_guard<std::mutex> lock(pictures().mutex);
                auto it = pictures().kept.find(key);
                if (it != pictures().kept.end())
                    it->second.word = std::move(word), it->second.ready = true;
            }
        }

        // With pictures().mutex held: room for one more (the least recently used made picture dropped).
        void makeRoom()
        {
            constexpr size_t kKept = 1024u;
            while (pictures().kept.size() >= kKept)
            {
                auto oldest = pictures().kept.end();
                for (auto p = pictures().kept.begin(); p != pictures().kept.end(); ++p)
                    if (p->second.ready && (oldest == pictures().kept.end() || p->second.used < oldest->second.used))
                        oldest = p;
                if (oldest == pictures().kept.end())
                    return;
                pictures().kept.erase(oldest);
            }
        }

        // With pictures().mutex held: asked of the background (once); a draw's ask before those made beforehand.
        void ask(const Key &key, uint64_t used, bool drawn)
        {
            if (pictures().kept.count(key))
                return;
            makeRoom();
            pictures().kept.emplace(key, Kept{Word{}, used, false});
            if (drawn)
                pictures().jobs.push_front(key);
            else
                pictures().jobs.push_back(key);
            if (!pictures().worker)
            {
                pictures().worker = true;
                std::thread(work).detach();
            }
            pictures().jobsWaiting.notify_one();
        }

        // At the first draw with the fonts on: the pictures earlier sessions' draws made (fonts_seen.txt), then the timer's
        // figures in both colours.
        void prepare()
        {
            std::vector<Key> keys;
            {
                std::lock_guard<std::mutex> lock(pictures().historyMutex);
                if (!pictures().historyPath.empty())
                {
                    std::ifstream file(pictures().historyPath);
                    std::vector<std::string> lines;
                    for (std::string line; std::getline(file, line);)
                        lines.push_back(std::move(line));
                    // The latest 400 made beforehand (the pictures kept: 1024 at most, a few hundred KB each); the file
                    // written again with them alone past 2000 lines.
                    constexpr size_t kAhead = 400u, kFile = 2000u;
                    for (size_t n = 0; n < lines.size(); ++n)
                    {
                        Key key;
                        if (decode(lines[n], key) && pictures().inHistory.insert(key).second && n + kAhead >= lines.size())
                            keys.push_back(std::move(key));
                    }
                    if (lines.size() > kFile)
                    {
                        std::ofstream again(pictures().historyPath, std::ios::trunc);
                        for (size_t n = lines.size() - kAhead; n < lines.size(); ++n)
                            again << lines[n] << '\n';
                        pictures().inHistory.clear();
                        for (const Key &key : keys)
                            pictures().inHistory.insert(key);
                    }
                }
            }
            const uint32_t timer = 0xFFFFFFu | kTitleWorn | kTitleMarble;
            for (uint32_t palette : {kTitleGold, kTitleRed})
            {
                keys.emplace_back(static_cast<int>(Face::TimerSign), std::vector<Line>{Line{U"\u221e", 0, 0, 0}}, false, false, timer | palette,
                                  timer | palette, ~0u);
                for (int n = 99; n >= 0; --n)
                {
                    std::u32string figures;
                    for (char c : std::to_string(n))
                        figures.push_back(static_cast<char32_t>(c));
                    keys.emplace_back(static_cast<int>(Face::Timer), std::vector<Line>{Line{figures, 0, 0, 0}}, false, false, timer | palette,
                                      timer | palette, ~0u);
                }
            }
            std::lock_guard<std::mutex> lock(pictures().mutex);
            for (const Key &key : keys)
                ask(key, 0u, false);
        }
    }

    void setHistoryFile(const std::string &path)
    {
        std::lock_guard<std::mutex> lock(pictures().historyMutex);
        pictures().historyPath = path;
    }

    const Word *text(Face face, const std::vector<Line> &lines, bool shadow, bool underline, uint32_t colour, uint32_t bottom, uint32_t middle)
    {
        warm();
        static std::once_flag prepared;
        std::call_once(prepared, prepare);
        if (bottom == ~0u)
            bottom = colour;
        Key key(static_cast<int>(face), lines, shadow, underline, colour, bottom, middle);
        if (inBackground(face))
        {
            bool fresh = false;
            const Word *word = nullptr;
            {
                std::lock_guard<std::mutex> lock(pictures().mutex);
                auto it = pictures().kept.find(key);
                if (it == pictures().kept.end())
                    ask(key, ++pictures().clock, true), fresh = true;
                else
                {
                    it->second.used = ++pictures().clock;
                    if (it->second.ready)
                        word = &it->second.word;
                    else
                    {
                        // Waiting among those made beforehand: now, as a draw's.
                        auto &jobs = pictures().jobs;
                        auto job = std::find(jobs.begin(), jobs.end(), key);
                        if (job != jobs.end() && job != jobs.begin())
                        {
                            jobs.erase(job);
                            jobs.push_front(key);
                        }
                    }
                }
            }
            if (fresh)
                remember(key);
            return word;
        }
        std::lock_guard<std::mutex> lock(pictures().mutex);
        auto it = pictures().kept.find(key);
        if (it == pictures().kept.end())
        {
            makeRoom();
            it = pictures().kept.emplace(key, Kept{make(face, lines, shadow, underline, colour, bottom, middle), 0, true}).first;
        }
        it->second.used = ++pictures().clock;
        return it->second.ready ? &it->second.word : nullptr;
    }
}
