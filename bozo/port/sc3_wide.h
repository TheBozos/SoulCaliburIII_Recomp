// The 16:9 2D (sc3_wide.cpp): what the draws (sc3_material.cpp) and the frame hand it, and the batches it hands back.
#pragma once

#include "sc3_draw.h"
#include "sc3_port.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace sc3::draw
{
    // A builder's draw as the Renderer takes it, kept by its key until the ordering table plays it (sc3_material.cpp).
    struct KeyedBatch
    {
        bozo::render::Material material;
        std::vector<bozo::render::Vertex> vertices;
        std::shared_ptr<const bozo::render::Texture> texture;
        bool secondDepth = false;
        bool late = false; // drawn after the whole frame (drawLate)
        // Called as it is played, on its vertices (the mode menu's description lines, placed from the whole block).
        std::function<void(std::vector<bozo::render::Vertex> &)> whenDrawn;
    };
    // sc3_material.cpp: a batch kept under its key, or for the frame's end; a key with nothing to draw; a context 2 draw
    // that writes the depth (ZBUF_2's mask applies to it); the controller buttons' edges where the rules put them (not
    // moved to the next whole pixel).
    void keyedPush(uint64_t key, KeyedBatch &&batch);
    void keyedTouch(uint64_t key);
    void latePush(const KeyedBatch &batch);
    bool secondDepthOf(const GsMaterial &gs);
    void setExactEdges(bool exact);

    namespace wide
    {
        // The draw's batches under its key, the interface's rules and looks applied (drawKeyed).
        void keyed(uint64_t key, const GsMaterial &material, const GsVertex *vertices, uint32_t count);
        // Each frame's start; the frame's end, before its late batches are drawn (the Modern bands drawn there).
        void wideFrame();
        void lateStart();
        float cameraZoom();
        bool versusScreen();
        bool dumping2d();
        void wide2d(GsVertex *vertices, size_t count, bool textured, uint64_t texture);
        // From the frame: a film playing; the display's fade to black (1 black) and how much of the picture shows (0
        // black, 1 all); START pressed by a player.
        void setFilm(bool playing);
        void setScreenFade(float fade);
        void setScreenShown(float shown);
        void startPressed();
    }
}
