// The frame's draw order with no GS: a native mirror of what the game links for a frame. The GIF channel plays the GIF
// list, then the ordering table's buckets in index order (newest first within a bucket), with an earlier view's layer of
// the table entered from inside the list. The VIF1 channel plays the VIF1 list. The two lists stop at each other's sync
// points (0x10F9D0), so a segment of the GIF list and its VIF1 counterpart are drawn together, the uploads and 2D of the
// GIF side first. No chain is built or read: the rewritten builders and hooks append here what the game would have linked.
#include "sc3_draw.h"
#include "sc3_wide.h"

#include <chrono>
#include <cstdlib>
#include <thread>
#include "sc3_meshes.h"
#include "sc3_textures.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace sc3::ot
{
    namespace
    {
        constexpr uint32_t kBuckets = 0x2000u;
        constexpr uint32_t kNoMovie = ~0u;
        constexpr uint32_t kMovieGap = 4u; // frames the film stays drawn after the game last placed it

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            uint32_t v;
            std::memcpy(&v, rdram + address, 4);
            return v;
        }

        struct ListEntry
        {
            Draw draw;
            int32_t layerFirst = -1, layerEnd = -1; // a layer of the table entered from the list
        };

        struct List
        {
            std::vector<std::vector<ListEntry>> segments;
            size_t current = 0;
            void add(ListEntry &&entry)
            {
                if (segments.size() <= current)
                    segments.resize(current + 1u);
                segments[current].push_back(std::move(entry));
            }
            void reset()
            {
                for (std::vector<ListEntry> &segment : segments)
                    segment.clear();
                current = 0;
            }
        };

        struct FrameMirror
        {
            List gif, vif[2]; // the VIF1 list by 0x10EA38's selector (addr::Renderer + 0x8C): 0 is played before 1
            std::vector<std::vector<Draw>> buckets = std::vector<std::vector<Draw>>(kBuckets);
            std::vector<uint32_t> usedBuckets;
            uint64_t draws = 0;
            bool displayCopy = false, movie = false;
            float movieRect[4] = {};
        };

        struct State
        {
            FrameMirror frames[2];
            bool ready = false;
            bool presentsAlone = true;
            uint64_t kicks = 0, drawsSinceReport = 0, batchesSinceReport = 0, emptyKicks = 0;
        } g_state;

        FrameMirror &building(const uint8_t *rdram) { return g_state.frames[word(rdram, addr::Renderer + 0x38u) & 1u]; }

        bozo::render::Screen screen()
        {
            bozo::render::Screen s;
            // The GS lights a pixel by its top left corner, GL by its centre.
            s.originX = 2048.0f - 320.0f - 0.5f;
            s.originY = 2048.0f - 224.0f - 0.5f;
            s.width = 640.0f;
            s.height = 448.0f;
            return s;
        }

        void syncPoint(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            FrameMirror &frame = building(rdram);
            const uint32_t channel = getRegU32(ctx, 5);
            if (channel == 1u)
                ++frame.gif.current;
            else if (channel == 2u)
                ++frame.vif[selectedVif(rdram)].current;
            fn::SyncPoint(rdram, ctx, runtime);
        }

        void displayCopy(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            building(rdram).displayCopy = true;
            fn::DisplayCopy(rdram, ctx, runtime);
        }

        // 0x10D718 (n > 0, &head, &tail): the table's layer before n, entered from the list by a NEXT the caller appends.
        void setLayer(uint8_t *rdram, R5900Context *ctx, Runtime *runtime)
        {
            const int32_t n = getRegS32(ctx, 4);
            if (n > 0 && getRegU32(ctx, 5) != 0u && getRegU32(ctx, 6) != 0u)
            {
                const int32_t layers = static_cast<int16_t>(word(rdram, addr::Renderer + 0x60u) >> 16);
                const int32_t each = static_cast<int32_t>(word(rdram, addr::Renderer + 0x64u));
                const int32_t place = n < layers ? n : layers - 1;
                ListEntry entry;
                entry.layerFirst = (place - 1) * each;
                entry.layerEnd = place * each;
                building(rdram).gif.add(std::move(entry));
            }
            fn::SetLayer(rdram, ctx, runtime);
        }

        void drawBuckets(FrameMirror &frame, bozo::render::Renderer &renderer, uint32_t first, uint32_t end)
        {
            for (uint32_t b = first; b < end && b < kBuckets; ++b)
            {
                std::vector<Draw> &bucket = frame.buckets[b];
                for (size_t i = bucket.size(); i-- > 0;)
                {
                    if (!bucket[i])
                        continue;
                    bucket[i](renderer);
                    ++frame.draws;
                }
                bucket.clear();
            }
        }

        void drawList(FrameMirror &frame, bozo::render::Renderer &renderer, std::vector<ListEntry> &segment)
        {
            for (ListEntry &entry : segment)
                if (entry.draw)
                {
                    entry.draw(renderer);
                    ++frame.draws;
                }
                else
                    drawBuckets(frame, renderer, static_cast<uint32_t>(entry.layerFirst), static_cast<uint32_t>(entry.layerEnd));
        }

        void walk(FrameMirror &frame, bozo::render::Renderer &renderer)
        {
            const size_t segments = std::max({frame.gif.segments.size(), frame.vif[0].segments.size(), frame.vif[1].segments.size()});
            size_t lastOfFirst = 0;
            for (size_t i = 0; i < frame.vif[0].segments.size(); ++i)
                if (!frame.vif[0].segments[i].empty())
                    lastOfFirst = i;
            for (size_t s = 0; s < segments; ++s)
            {
                if (s < frame.gif.segments.size())
                    drawList(frame, renderer, frame.gif.segments[s]);
                if (s < frame.vif[0].segments.size())
                    drawList(frame, renderer, frame.vif[0].segments[s]);
                if (s == lastOfFirst)
                    for (std::vector<ListEntry> &segment : frame.vif[1].segments)
                        drawList(frame, renderer, segment);
            }
            drawBuckets(frame, renderer, 0u, kBuckets);
            frame.gif.reset();
            frame.vif[0].reset();
            frame.vif[1].reset();
        }
    }

    uint32_t selectedVif(const uint8_t *rdram) { return word(rdram, addr::Renderer + 0x8Cu) & 1u; }

    bool linkBucket(uint8_t *rdram, int bucket, Draw draw)
    {
        if (word(rdram, addr::Renderer) != 0u)
            return false;
        bucket = bucket < 0 ? 0 : bucket >= 0x1FFF ? 0x1FFE : bucket;
        building(rdram).buckets[static_cast<uint32_t>(bucket)].push_back(std::move(draw));
        return true;
    }

    bool linkLayerBucket(uint8_t *rdram, int bucket, Draw draw)
    {
        if (word(rdram, addr::Renderer) != 0u)
            return false;
        const int64_t base = (static_cast<int64_t>(word(rdram, addr::Renderer + 0x50u)) - word(rdram, addr::Renderer + 0x54u)) / 16;
        const int64_t place = base + bucket;
        if (bucket < 0 || place < 0 || place >= kBuckets)
            return false;
        building(rdram).buckets[static_cast<uint32_t>(place)].push_back(std::move(draw));
        return true;
    }

    bool appendGif(uint8_t *rdram, Draw draw)
    {
        if (word(rdram, addr::Renderer) != 0u)
            return false;
        ListEntry entry;
        entry.draw = std::move(draw);
        building(rdram).gif.add(std::move(entry));
        return true;
    }

    bool appendVif(uint8_t *rdram, Draw draw)
    {
        if (word(rdram, addr::Renderer) != 0u)
            return false;
        ListEntry entry;
        entry.draw = std::move(draw);
        building(rdram).vif[selectedVif(rdram)].add(std::move(entry));
        return true;
    }

    std::shared_ptr<Draw> gifSlot(uint8_t *rdram)
    {
        auto slot = std::make_shared<Draw>();
        if (!appendGif(rdram, [slot](bozo::render::Renderer &renderer)
                       {
                           if (*slot)
                               (*slot)(renderer);
                       }))
            return nullptr;
        return slot;
    }

    // The gallery (scene 0x1F) left black. The menu leaving for it dims the screen (0x1A2D10: Scene + 0x54 and the display's
    // brightness, display + 0x54, stepped down to 0, Scene + 0xCB8 the step) while the gallery loads, and the gallery, once
    // its two files are in, starts its screen fade-in (0x1A2A20 kind 2, stepped by 0x1A2BA8), which brings the brightness
    // back to 1 each frame it runs. On the console the files take longer than the dimming; read at once here, the fade-in
    // ran first, under the dimming, and the dimming then ended at 0 with nothing to bring it back. In the gallery, a
    // screen at brightness 0 with neither running starts the fade-in again, as the gallery's own call does.
    static void galleryFadeIn(uint8_t *rdram)
    {
        static uint32_t dark = 0;
        const uint32_t display = word(rdram, addr::Display);
        if (word(rdram, addr::Scene) != 0x1Fu || display == 0u || display >= 0x2000000u)
        {
            dark = 0;
            return;
        }
        float brightness = 1.0f;
        std::memcpy(&brightness, rdram + display + 0x54u, 4u);
        const bool fading = word(rdram, addr::Scene + 0x30u) != 0u, dimming = word(rdram, addr::Scene + 0xCB8u) != 0u;
        if (brightness != 0.0f || fading || dimming)
        {
            dark = 0;
            return;
        }
        if (++dark < 3u)
            return;
        dark = 0;
        const float one = 1.0f, step = -1.0f / 30.0f;
        const uint32_t kind = 2u, zero = 0u;
        std::memcpy(rdram + addr::Scene + 0x34u, &zero, 4u);
        std::memcpy(rdram + addr::Scene + 0x38u, &zero, 4u);
        std::memcpy(rdram + addr::Scene + 0x40u, &step, 4u);
        std::memcpy(rdram + addr::Scene + 0x44u, &one, 4u);
        std::memcpy(rdram + addr::Scene + 0x30u, &kind, 4u);
    }

    static void drawPicture(bozo::render::Renderer &renderer, const float rect[4], std::shared_ptr<const bozo::render::Texture> picture)
    {
        bozo::render::Material m;
        m.textured = true;
        m.blend = bozo::render::Material::Blend::Opaque;
        m.depthTest = false;
        m.depthWrite = false;
        // The part of the film shown (its bands left out, movies::filmView), as the backdrop under the frame shows it.
        float view[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        movies::filmView(view);
        const float u0 = view[0], v0 = view[1], u1 = view[2], v1 = view[3];
        bozo::render::Vertex v[6];
        const float corners[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        for (int i = 0; i < 6; ++i)
        {
            // Half a pixel up and left: the frame's screen puts a pixel's corner where the backdrop puts its centre
            // (ot::screen()), and the two must cover each other exactly.
            v[i].x = rect[corners[i][0] != 0.0f ? 2 : 0] - 0.5f;
            v[i].y = rect[corners[i][1] != 0.0f ? 3 : 1] - 0.5f;
            v[i].u = corners[i][0] != 0.0f ? u1 : u0;
            v[i].v = corners[i][1] != 0.0f ? v1 : v0;
            v[i].rgba = 0x80808080u;
        }
        renderer.draw(m, draw::kIdentity, v, 6u, std::move(picture));
    }

    void drawMovie(uint8_t *rdram, float x0, float y0, float x1, float y1)
    {
        FrameMirror &frame = building(rdram);
        frame.movie = true;
        frame.movieRect[0] = x0, frame.movieRect[1] = y0, frame.movieRect[2] = x1, frame.movieRect[3] = y1;
    }

    void dropFrame(uint8_t *rdram)
    {
        FrameMirror &frame = g_state.frames[(word(rdram, addr::Renderer + 0x80u) & 0xFFFFu) & 1u];
        frame.gif.reset();
        frame.vif[0].reset();
        frame.vif[1].reset();
        frame.displayCopy = false;
        frame.movie = false;
        for (std::vector<Draw> &bucket : frame.buckets)
            bucket.clear();
    }

    void stateLoaded()
    {
        for (FrameMirror &frame : g_state.frames)
        {
            frame.gif.reset();
            frame.vif[0].reset();
            frame.vif[1].reset();
            for (std::vector<Draw> &bucket : frame.buckets)
                bucket.clear();
            frame.usedBuckets.clear();
            frame.draws = 0;
            frame.displayCopy = false;
            frame.movie = false;
        }
    }

    // SC3_HOLD_FRAMES=n,n,..: the game stands at those frames' ends for a while, so that the window's capture by frame has that
    // frame's picture and no later one (the game runs faster than the window presents).
    void holdStill()
    {
        static const std::vector<uint64_t> holds = []
        {
            std::vector<uint64_t> list;
            if (const char *text = std::getenv("SC3_HOLD_FRAMES"))
                for (const char *p = text; *p;)
                {
                    char *end = nullptr;
                    list.push_back(std::strtoull(p, &end, 10));
                    p = *end ? end + 1 : end;
                }
            return list;
        }();
        static uint64_t frame = 0;
        if (std::find(holds.begin(), holds.end(), frame++) != holds.end())
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }

    void presentAlone()
    {
        State &s = g_state;
        bozo::render::Renderer &renderer = bozo::render::Renderer::instance();
        if (!s.ready)
        {
            s.ready = true;
            renderer.setEnabled(true);
            renderer.setPresentsAlone(true);
            renderer.beginFrame(screen());
            return;
        }
        twoD::noteScreenWide();
        renderer.endFrame();
        renderer.beginFrame(screen());
    }

    void kick(uint8_t *rdram, R5900Context *, Runtime *)
    {
        State &s = g_state;
        bozo::render::Renderer &renderer = bozo::render::Renderer::instance();
        if (!s.ready)
        {
            s.ready = true;
            renderer.setEnabled(true);
            renderer.setPresentsAlone(true);
            renderer.beginFrame(screen());
        }
        twoD::noteScreenWide();
        FrameMirror &frame = s.frames[(word(rdram, addr::Renderer + 0x80u) & 0xFFFFu) & 1u];
        frame.draws = 0;
        meshes::frameStart();
        draw::frameStart();
        walk(frame, renderer);
        // The film's picture on every frame it plays, at the last place the game gave: the game places it only on some frames
        // (the film's 30 pictures a second), and a frame without it showed the backdrop behind, sized otherwise (the film shook
        // at its sides). Not once the game has stopped placing it (a skip, the film's end): the player may still be on.
        static float lastRect[4] = {1728.0f, 1824.0f, 2368.0f, 2272.0f};
        static uint32_t sinceMovie = kNoMovie;
        if (frame.movie)
        {
            std::copy(frame.movieRect, frame.movieRect + 4, lastRect);
            sinceMovie = 0;
        }
        else if (sinceMovie < kNoMovie)
            ++sinceMovie;
        std::shared_ptr<const bozo::render::Texture> film = movies::fullScreenPicture();
        // A frame the decoder had no picture for while a film plays: its last picture again, for up to 4 frames (the
        // frame showed its backdrop then, the subtitles over the frame hidden by it: they flickered).
        static std::shared_ptr<const bozo::render::Texture> lastFilm;
        static int missed = 0;
        if (film)
            lastFilm = film, missed = 0;
        else if (lastFilm && ++missed <= 4 && movies::fullScreenPlaying())
            film = lastFilm;
        else
            lastFilm.reset();
        // While the film's backdrop shows, the frame is not the whole picture: the window shows the game's frames as they
        // come, not made up between two of them (the frame-rate setting's smoothing mixed two pictures of the film).
        if (s.presentsAlone != !film)
        {
            s.presentsAlone = !film;
            renderer.setPresentsAlone(s.presentsAlone);
        }
        if (sinceMovie > kMovieGap)
            film.reset(), lastFilm.reset();
        frame.movie = false;
        draw::setFilm(film != nullptr);
        // The Modern interface's title band follows the screen's fade: the display's fade to black, and how much of the
        // picture shows (its brightness, the scene's own fade).
        if (const uint32_t display = word(rdram, addr::Display); display != 0u && display < 0x2000000u)
        {
            float fade = 0.0f, bright = 0.0f, sceneFade = 0.0f;
            const uint32_t bits = word(rdram, display + 0xE0u), brightBits = word(rdram, display + 0x54u),
                           sceneBits = word(rdram, addr::Scene + 0x54u);
            std::memcpy(&fade, &bits, 4u), std::memcpy(&bright, &brightBits, 4u), std::memcpy(&sceneFade, &sceneBits, 4u);
            const auto unit = [](float v) { return v == v ? std::clamp(v, 0.0f, 1.0f) : 1.0f; };
            draw::wide::setScreenFade(unit(fade));
            draw::wide::setScreenShown(unit(bright) * unit(sceneFade) * (1.0f - unit(fade)));
        }
        // What the frame put off to its end (the gallery's help band; a film's subtitles: over the film's picture, below).
        if (!film)
            draw::drawLate(renderer);
        galleryFadeIn(rdram);
        // Under the copy to the display, which fades the screen. The window shows the film's backdrop (movies.cpp) under the
        // frame and showed one or the other from frame to frame; the frame's picture and the backdrop are now the same, cut
        // and placed alike, so which one shows no longer matters (the film jumped and its letterbox blinked: issue #45).
        const bool filmShown = film != nullptr;
        if (film)
        {
            drawPicture(renderer, lastRect, std::move(film));
            draw::drawLate(renderer);
        }
        if (frame.displayCopy)
            offscreen::displayCopy(rdram, renderer);
        frame.displayCopy = false;
        // The start-up loading screen over all of it (sc3_loading.cpp), while it is on.
        loading::draw(renderer);
        // A skip of the logos going on: its frames dropped, the window keeps the last picture (the Namco logo) until a
        // film's (the screens the skip goes through not seen, no black between).
        if (!loading::curtain() || filmShown)
            renderer.endFrame();
        renderer.beginFrame(screen());
        twoD::frameDone();
        meshes::frameDone();
        textures::frameDone();
        offscreen::frameDone();
        s.drawsSinceReport += frame.draws;
        s.emptyKicks += frame.draws == 0u ? 1u : 0u;
        if (++s.kicks % 250u == 0u)
        {
            statsLine("[sc3:ot] 250 kicks: %llu draws, %llu kicks with none\n", static_cast<unsigned long long>(s.drawsSinceReport),
                      static_cast<unsigned long long>(s.emptyKicks));
            s.drawsSinceReport = s.emptyKicks = 0;
        }
    }

    // SC3_HIDE_EE=a,b,..: a look at the picture without what those game functions draw (the ones with a hook that asks).
    bool hidden(uint32_t address)
    {
        static const std::vector<uint32_t> list = []
        {
            std::vector<uint32_t> out;
            if (const char *text = std::getenv("SC3_HIDE_EE"))
                for (const char *p = text; *p;)
                {
                    char *end = nullptr;
                    out.push_back(static_cast<uint32_t>(std::strtoul(p, &end, 16)));
                    p = *end ? end + 1 : end;
                }
            return out;
        }();
        return std::find(list.begin(), list.end(), address) != list.end();
    }

    void shutdown()
    {
        for (FrameMirror &frame : g_state.frames)
        {
            for (std::vector<Draw> &bucket : frame.buckets)
                bucket.clear();
            frame.usedBuckets.clear();
        }
    }

    void install(Registry &runtime)
    {
        loads::install(runtime);
        offscreen::install(runtime);
        runtime.registerFunction(addr::SyncPoint, &syncPoint);
        runtime.registerFunction(addr::SetLayer, &setLayer);
        runtime.registerFunction(addr::DisplayCopy, &displayCopy);
    }
}
