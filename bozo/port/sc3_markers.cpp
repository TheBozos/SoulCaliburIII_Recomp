// The game's round markers drawn by the port (sc3_markers.h): painted here once, in the texture pack's own units (its
// HD page, 3 or 4 of its texels a game texel), checked in game: perfect circles, their edge smoothed (4 x 4 samples a pixel).
//  - the weapon select's points (16 x 16, fe3870246d82ebd8): a thin black outline, a flat khaki ring, a thin dark ring, an orange ball lit
//    from above with a soft glint (the game's own look, 04/12);
//  - a fight's round pearls (512 x 32, f8ee1bc78d819edf; the won one purple, the others dark): a thin black outline, a
//    plain grey setting, a glass gem that works as a lens (a ring of light, stronger low on the right, dark glass
//    between it and the setting, a little black in its middle, a sharp glint high on the left);
//  - the arena map's markers (the titles' big letters' "·", 8cec30bd92fa7140): a grey ball in a dark ring.
#include "sc3_markers.h"

#include "bozo/render/texture_replace.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <utility>

namespace sc3::markers
{
    namespace
    {
        struct Rgb
        {
            float r, g, b;
        };
        Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
        Rgb scale(Rgb a, float k) { return {a.r * k, a.g * k, a.b * k}; }
        float clamp01(float v) { return std::min(1.0f, std::max(0.0f, v)); }
        constexpr Rgb hex(unsigned v) { return {static_cast<float>(v >> 16), static_cast<float>((v >> 8) & 0xFF), static_cast<float>(v & 0xFF)}; }

        // A marker, in the pack's page units: its middle, its outer radius; a black outline (width, 0: none); a ring
        // (width, its lit and its dark colour; glass: plain grey); a thin dark ring (width, 0: none); the ball's or gem's
        // low, high and glint colours; glass: the lens gem (a fight's pearls).
        struct Marker
        {
            float cx, cy, r;
            float outline;
            float ring;
            Rgb ringLit, ringDark;
            float line;
            Rgb lineColour;
            Rgb low, high, glint;
            bool glass;
        };

        // The colour at (dx, dy) from the middle, inside the outer radius.
        Rgb colour(const Marker &m, float dx, float dy)
        {
            const float d = std::sqrt(dx * dx + dy * dy);
            float edge = m.r, shrink = 1.0f;
            if (m.outline > 0.0f)
            {
                if (d > edge - m.outline)
                    return hex(0x08080A);
                shrink = (edge - m.outline) / edge;
                edge -= m.outline;
            }
            if (m.ring > 0.0f)
            {
                const float width = m.ring * shrink;
                if (d > edge - width)
                {
                    if (m.glass)
                        return hex(0xA0A8AE);
                    const float t = clamp01(0.5f - (dx + dy) / (2.0f * edge));
                    Rgb c = mix(m.ringDark, m.ringLit, t);
                    if (width >= 3.5f)
                    {
                        const float u = std::fabs(d - (edge - width * 0.45f)) / (width * 0.22f);
                        const float k = clamp01(1.0f - u) * 0.35f * t;
                        c = mix(c, {255.0f, 255.0f, 255.0f}, k);
                    }
                    return c;
                }
                edge -= width;
            }
            if (m.line > 0.0f)
            {
                if (d > edge - m.line)
                    return m.lineColour;
                edge -= m.line;
            }
            const float nx = dx / edge, ny = dy / edge;
            if (!m.glass)
            {
                Rgb c = mix(m.low, m.high, clamp01(0.5f - ny * 0.6f));
                const float rr = std::sqrt(nx * nx + ny * ny);
                c = scale(c, 1.0f - 0.18f * clamp01((rr - 0.75f) / 0.25f));
                const float ex = (nx + 0.12f) / 0.46f, ey = (ny + 0.46f) / 0.30f;
                const float spot = std::pow(clamp01(1.0f - std::sqrt(ex * ex + ey * ey)), 1.2f);
                return mix(c, m.glint, spot);
            }
            Rgb c = mix(m.low, m.high, 0.28f);
            const float d2 = std::sqrt((nx + 0.05f) * (nx + 0.05f) + (ny + 0.07f) * (ny + 0.07f));
            constexpr float kLens = 0.70f;
            const float side = clamp01(0.5f + (nx * 0.6f + ny * 0.8f) * 0.75f);
            c = scale(c, 1.0f - clamp01((d2 - kLens) / 0.10f) * (0.35f + 0.35f * side));
            const float dm = std::sqrt((nx + 0.04f) * (nx + 0.04f) + (ny + 0.22f) * (ny + 0.22f));
            c = scale(c, 1.0f - 0.62f * std::pow(clamp01(1.0f - dm / (kLens * 0.80f)), 1.1f));
            const float lensRing = 0.55f * clamp01(1.0f - std::fabs(d2 - kLens) / (0.05f + 0.07f * side)) * (0.25f + 0.75f * side);
            c = mix(c, mix(m.high, m.glint, 0.30f), lensRing);
            const float ex = (nx + 0.28f) / 0.28f, ey = (ny + 0.38f) / 0.18f;
            const float glint = 0.42f * std::pow(clamp01(1.0f - std::sqrt(ex * ex + ey * ey)), 0.6f);
            return mix(c, m.glint, glint);
        }

        // The picture of the page's part x0, y0 to x1, y1 (the pack's units), `per` pixels a unit, with its markers.
        std::shared_ptr<const bozo::render::Texture> paint(const std::vector<Marker> &markers, float x0, float y0, float x1, float y1, float per,
                                                           uint64_t key)
        {
            constexpr int kSamples = 4;
            auto texture = std::make_shared<bozo::render::Texture>();
            texture->width = static_cast<uint32_t>(std::lround((x1 - x0) * per));
            texture->height = static_cast<uint32_t>(std::lround((y1 - y0) * per));
            texture->rgba.assign(static_cast<size_t>(texture->width) * texture->height, 0u);
            for (uint32_t py = 0; py < texture->height; ++py)
                for (uint32_t px = 0; px < texture->width; ++px)
                {
                    float r = 0.0f, g = 0.0f, b = 0.0f;
                    int covered = 0;
                    for (int sy = 0; sy < kSamples; ++sy)
                        for (int sx = 0; sx < kSamples; ++sx)
                        {
                            const float x = x0 + (static_cast<float>(px) + (static_cast<float>(sx) + 0.5f) / kSamples) / per;
                            const float y = y0 + (static_cast<float>(py) + (static_cast<float>(sy) + 0.5f) / kSamples) / per;
                            for (const Marker &m : markers)
                            {
                                const float dx = x - m.cx, dy = y - m.cy;
                                if (dx * dx + dy * dy > m.r * m.r)
                                    continue;
                                const Rgb c = colour(m, dx, dy);
                                r += c.r, g += c.g, b += c.b, ++covered;
                                break;
                            }
                        }
                    if (covered == 0)
                        continue;
                    const auto byte = [](float v) { return static_cast<uint32_t>(std::lround(std::min(255.0f, std::max(0.0f, v)))); };
                    const float n = static_cast<float>(covered);
                    const uint32_t alpha = byte(255.0f * n / (kSamples * kSamples));
                    texture->rgba[static_cast<size_t>(py) * texture->width + px] = byte(r / n) | byte(g / n) << 8 | byte(b / n) << 16 | alpha << 24;
                }
            texture->key = key, texture->version = 1;
            return texture;
        }

        enum class Kind
        {
            None,
            Weapon,
            Rounds,
            Map,
        };
        constexpr uint64_t kWeapon = 0xfe3870246d82ebd8ull, kRounds = 0xf8ee1bc78d819edfull, kMap = 0x8cec30bd92fa7140ull;

        // The page's part ours replaces, in its texels (u0, v0, u1, v1), and the pack's units a texel.
        Picture make(Kind kind)
        {
            Picture p;
            if (kind == Kind::Weapon)
            {
                // 16 x 16, drawn whole (texels -0.2 to 16.2); the pack's 4 a texel.
                const Marker m{32.0f, 32.0f, 24.0f, 1.0f, 4.5f, hex(0xA69C74), hex(0x766E50), 2.6f, hex(0x2C2215),
                               hex(0xD86C2C), hex(0xF89C4C), hex(0xFFE698), false};
                p.u0 = 0.0f, p.v0 = 0.0f, p.u1 = 16.0f, p.v1 = 16.0f;
                p.texture = paint({m}, 0.0f, 0.0f, 64.0f, 64.0f, 2.0f, 0x524E440000000001ull);
                p.perTexel = 4.0f * 2.0f;
            }
            else if (kind == Kind::Rounds)
            {
                // 512 x 32; the pearls at texels 455 to 476 (won) and 479 to 499 (not), drawn from 476.5 to 501.8 for the
                // ones not won; the pack's 3 a texel.
                const Marker won{1396.5f, 40.5f, 29.5f, 1.5f, 4.5f, hex(0xC8D2D8), hex(0x485058), 0.0f, hex(0x100C16),
                                 hex(0x24068C), hex(0xA078FF), hex(0xF4F0FF), true};
                const Marker not_won{1466.5f, 40.5f, 29.5f, 1.5f, 4.5f, hex(0xC8D2D8), hex(0x485058), 0.0f, hex(0x101012),
                                     hex(0x101216), hex(0x9CA4B0), hex(0xECF0F4), true};
                p.u0 = 452.0f, p.v0 = 0.0f, p.u1 = 508.0f, p.v1 = 32.0f;
                p.texture = paint({won, not_won}, 1356.0f, 0.0f, 1524.0f, 96.0f, 2.0f, 0x524E440000000002ull);
                p.perTexel = 3.0f * 2.0f;
            }
            else if (kind == Kind::Map)
            {
                // The titles' "·" cell (51, 415 to 101, 461); the pack's 4 a texel.
                const Marker m{306.5f, 1753.5f, 26.8f, 0.0f, 0.0f, {}, {}, 3.5f, hex(0x303030), hex(0xA8A8A8), hex(0xDCDCDC), hex(0xFFFFFF), false};
                p.u0 = 51.0f, p.v0 = 415.0f, p.u1 = 101.0f, p.v1 = 461.0f;
                p.texture = paint({m}, 204.0f, 1660.0f, 404.0f, 1844.0f, 1.5f, 0x524E440000000003ull);
                p.perTexel = 4.0f * 1.5f;
            }
            return p;
        }
    }

    bool find(const bozo::render::Texture &game, Picture &picture)
    {
        // Only pages of the right size (the weapon's, the fight's) or the fonts' pages are read (their identity a hash of
        // their texels: once per texture and version).
        const bool small = game.width == 16u && game.height == 16u, band = game.width == 512u && game.height == 32u;
        const bool font = (game.key >> 32) == 0x001340efull;
        if (!small && !band && !font)
            return false;
        static std::mutex lock;
        static std::map<uint64_t, std::pair<uint64_t, Kind>> seen; // key: (version, kind)
        static Picture pictures[4];
        std::lock_guard<std::mutex> hold(lock);
        auto it = seen.find(game.key);
        if (it == seen.end() || it->second.first != game.version)
        {
            if (seen.size() > 4096u)
                seen.clear();
            const uint64_t id = bozo::render::textureIdentity(game);
            const Kind kind = id == kWeapon ? Kind::Weapon : id == kRounds ? Kind::Rounds : id == kMap ? Kind::Map : Kind::None;
            it = seen.insert_or_assign(game.key, std::make_pair(game.version, kind)).first;
        }
        const Kind kind = it->second.second;
        if (kind == Kind::None)
            return false;
        Picture &p = pictures[static_cast<int>(kind)];
        if (!p.texture)
            p = make(kind);
        picture = p;
        return true;
    }
}
