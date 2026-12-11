// Modern fonts (test): the mode menu's and its books' lines written with TrueType fonts (sc3_fonts.cpp).
#pragma once

#include "bozo/render/texture.h"

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace sc3::fonts
{
    // The game's two fonts: the menus' (labels, the books' lists: EB Garamond SemiBold) and the help's (the help band, the books'
    // descriptions: BIZ UDPMincho Regular).
    enum class Face
    {
        Menu,
        Help,
        Caps,  // the small capitals (the title's APPUYEZ SUR LA TOUCHE START and copyright, a fight's names and PAUSE J1)
        Timer,     // a fight's timer (the titles' big figures): Della Respira, wider, chiselled gold
        TimerSign, // its infinite sign: EB Garamond's ∞, larger than the game's
        Title,     // the titles' big letters (CHOIX DU MODE, a book's Solo): Della Respira, narrower, fuller, chiselled
    };
    // A line of a picture: its text, its first letter's ink and its baseline from the first line's, in picture texels.
    // Its ink's width (the outline's edges) if asked for (0: the font's own): the glyphs spaced out (or in) evenly.
    struct Line
    {
        std::u32string text;
        int dx = 0, dy = 0, width = 0;
        bool operator<(const Line &o) const { return std::tie(text, dx, dy, width) < std::tie(o.text, o.dx, o.dy, o.width); }
        bool operator==(const Line &o) const { return std::tie(text, dx, dy, width) == std::tie(o.text, o.dx, o.dy, o.width); }
    };
    // A picture: `scale` of its texels a font page texel; the first line's baseline's row; where a line's ink starts.
    struct Word
    {
        std::shared_ptr<const bozo::render::Texture> texture;
        float scale = 1.0f, baseline = 0.0f, anchor = 0.0f, inkWidth = 0.0f; // inkWidth: the first line's, its outline's edges
    };

    // The Game tab's "Modern fonts (test)" (SC3_TTF_FONTS, sc3.ini's ttf_fonts), off by default.
    bool on();
    void setOn(bool enabled);
    // The menus' page: the character in the cell at texel (u, v) (its top-left corner), 0 if none or not a letter; its
    // ink's first and last columns in the cell; the inks' gap from which there is a space between two letters; the
    // capitals' foot's row in the cell.
    char32_t menuLetter(float u, float v);
    bool menuInk(float u, float v, float &left, float &right);
    float spaceGap();
    float cellBaseline();
    // The small capitals (the menus' page, rows from 696): the character in the cell at texel (u, v) (its top-left
    // corner), 0 if none; its ink's first and last columns in the cell; the capitals' foot's row in the cell.
    char32_t capsLetter(float u, float v, float &left, float &right);
    float capsBaseline();
    // A fight's timer's figures (the titles' big letters, in the menus' page): the figure in the cell at texel (u, v)
    // (its top-left corner), 0 if none.
    char32_t timerLetter(float u, float v);
    // The titles' big letters (the menus' page, cells 50 by 46 from 1, 1): the character in the cell at texel (u, v)
    // (its top-left corner), 0 if none; its ink's first and last columns in the cell; the capitals' foot's row in the
    // cell; the pictures' width as drawn (of the font's).
    char32_t titleLetter(float u, float v, float &left, float &right);
    float titleBaseline();
    float titleNarrow();
    // A face's pictures' width as drawn, of the font's (the titles' 0.8, the timer's figures' 1.25, the others' 1).
    float across(Face face);
    // A face's capitals' height, in the game's font page's texels.
    float capHeight(Face face);
    // A face's pictures' height as drawn, of the font's (the titles' 0.8, the others' 1).
    float squash(Face face);
    // The help's page: the character in the cell holding texel (u, v) (a sprite's middle), 0 if none; its ink's first and
    // last columns and its foot's row, in the page's texels.
    char32_t helpLetter(float u, float v, float &left, float &right, float &foot);
    // The lines' picture (made once, kept): white letters (with the face's outline), or their shadow (black); underlined
    // with the font's own underline or not.
    // colour: the letters' (R low byte), white by default; bottom: their colour at their capitals' foot (a gradient from
    // colour at their top; ~0: none).
    // middle: their colour half-way down (colour at the top and the foot; ~0: none).
    // The titles' palettes (the colour's high byte; its low bytes still the tint): the steel's (the mode menu's), the fight's
    // gold (PARFAIT, VICTOIRE) and blue (COMBAT 1, COMBATTRE!!), measured on the game's own; and bare: no soft halo (the
    // game draws its own shadow of the picture, a black copy lower down).
    constexpr uint32_t kTitleGold = 0x01000000u, kTitleBlue = 0x02000000u, kTitleRed = 0x03000000u, kTitleBare = 0x10000000u;
    // Worn: scratches and pits on the metal, a bright glint on its lit faces (the fight's and versus screen's); outlined:
    // a thick black outline round the letters (theirs).
    constexpr uint32_t kTitleWorn = 0x20000000u, kTitleOutlined = 0x40000000u, kTitleMarble = 0x80000000u; // marble: veins through the metal
    // The big titles' and the timer's pictures (slow to make) are made in the background: nullptr until ready (the draw
    // then leaves the game's own letters). Those a draw asked for are kept in this file and made at the next launch
    // beforehand (the user folder's fonts_seen.txt; set before the first draw).
    void setHistoryFile(const std::string &path);
    const Word *text(Face face, const std::vector<Line> &lines, bool shadow, bool underline, uint32_t colour = 0xFFFFFFu, uint32_t bottom = ~0u,
                     uint32_t middle = ~0u);
    // A line of capitals as a sentence: its first letter a capital, the others small (words with a digit, J1, and the
    // game's sigils, VS, CPU, kept).
    std::u32string sentenceCase(const std::u32string &text);
}
