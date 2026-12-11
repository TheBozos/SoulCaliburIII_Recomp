// The game's round markers drawn by the port (with the modern fonts): the weapon select's points, a fight's round
// pearls and the arena map's markers, painted here at run time in place of the game's small pictures, so that they no
// longer depend on a texture pack (sc3_markers.cpp; the same drawing as docs/fork/tools/sc3_markers.py).
#pragma once

#include "bozo/render/texture.h"

#include <memory>

namespace sc3::markers
{
    // One of ours: the part of the game's page it replaces (u0, v0 to u1, v1, in the game's page texels, as a draw's
    // s / q times its page's width gives them) and its picture (alpha 255 opaque), `perTexel` of its pixels a page texel.
    struct Picture
    {
        std::shared_ptr<const bozo::render::Texture> texture;
        float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f, perTexel = 1.0f;
    };

    // The game's texture `game` (as the draw has it, decoded from the game's own data) one with markers of ours: which
    // of its parts, and the picture. False: not one of them. Its identity read once per texture and version.
    bool find(const bozo::render::Texture &game, Picture &picture);
}
