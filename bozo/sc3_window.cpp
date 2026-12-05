// sc3: Soulcalibur III on BozoEngine in a window, in real time. The free host as sc3-headless runs it, on the host's
// clock, each frame presented in an SDL3 window through OpenGL 3.3 (bozo::app::runWindow). The pads: the PC's devices
// through input.ini (bozo::app::DevicePad), or the frame-keyed scripts given.
//
//   sc3 [--iso image] [--elf SLUS_212.16] [--card-dir dir] [--width w --height h] [--fullscreen] [--no-vsync]
//       [--render-scale s] [--capture-dir dir] [--capture-frames n,n,...] [--quit-after n] [--pad-script [n=]file]...
//       [--print] [--no-sound] [--audio-latency ms] [--wav file] [--save-state file --save-state-at n]
//       [--load-state file [--load-state-at n]]  F5 saves, F7 loads, F6 / Shift+F6 pick the slot
//
// The user folder is SoulCaliburIII_Recomp (PS2X_USER_DIR overrides it): input.ini, video.ini, sc3.ini (the settings'
// Game tab, bozo/sc3_settings.h), the memory cards (mc0, mc1) and the logs.
#include "sc3_main.h"
#include "sc3_settings.h"

#include "bozo/app/app.h"
#include "bozo/app/audio_device.h"
#include "bozo/app/determinism.h"
#include "bozo/app/device_pad.h"
#include "bozo/app/input_bindings.h"
#include "bozo/app/video_settings.h"
#include "bozo/app/window.h"
#include "bozo/audio/wav.h"
#include "bozo/ee/dispatcher.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>

// A crash that skips the crash handler: std::terminate (an uncaught C++ exception) and abort() end the process without
// the unhandled-exception filter, no report, the log cut mid-line (seen at the end of a Tales of Souls ending). Both
// name what happened on stderr, then raise an exception the filter does catch: a report with the stack, in crashes/.
namespace
{
    [[noreturn]] void reportAndRaise()
    {
        RaiseException(0xE0530301u, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        std::_Exit(3);
    }

    void onTerminate()
    {
        std::string what = "no exception";
        if (const std::exception_ptr current = std::current_exception())
        {
            try
            {
                std::rethrow_exception(current);
            }
            catch (const std::exception &e)
            {
                what = std::string("std::exception: ") + e.what();
            }
            catch (...)
            {
                what = "an exception that is no std::exception";
            }
        }
        std::fprintf(stderr, "\nsc3: std::terminate (%s)\n", what.c_str());
        std::fflush(stderr);
        reportAndRaise();
    }

    void onAbort(int)
    {
        static constexpr char kMessage[] = "\nsc3: abort()\n";
        _write(2, kMessage, sizeof kMessage - 1);
        reportAndRaise();
    }
}
#endif

int main(int argc, char **argv)
{
    bozo::app::Identity identity;
    identity.title = "Soulcalibur III";
    identity.folder = "SoulCaliburIII_Recomp";
    identity.xdgFolder = "soulcalibur3_recomp";
    identity.bootElf = sc3::region::kBootElf;
    identity.dataFolder = "game";
    bozo::app::setIdentity(identity);
    bozo::app::startLogging();
    bozo::app::installCrashHandler();
#if defined(_WIN32)
    std::set_terminate(onTerminate);
    std::signal(SIGABRT, onAbort);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    bozo::host::FreeOptions opt;
    opt.profileIo = true;
    opt.framePeriodCycles = sc3::clock::kNtscFieldCycles;
    opt.elf = BOZO_RUN_DEFAULT_ELF;
    sc3::useSymbolMap(opt, argv[0]);
    opt.realTime = true;
    opt.quiet = true;
    bozo::app::WindowOptions window;
    window.title = "Soulcalibur III (BozoEngine)";
    bozo::app::AudioOptions audio;
    // A slow disc read on the host (50 ms seen at character select) stalls a frame. With the engine's 32 ms target and
    // 64 ms limit the queue ran dry during the stall (a crackle), then went past the limit when the frame after brought
    // its sound, and what was pushed next was dropped (the music jumped ahead). A 64 ms target rides out such a stall,
    // and a 250 ms limit keeps the burst: the ratio brings the queue back without anything dropped.
    audio.latencyMs = 64.0;
    audio.maxQueueMs = 250.0;
    bool sound = true;
    std::string wavPath;
    int width = 0, height = 0;
    bool fullscreen = false;
    float renderScale = 0.0f;
    for (int k = 1; k < argc; ++k)
    {
        const std::string a = argv[k];
        auto value = [&]() -> std::string { return k + 1 < argc ? argv[++k] : ""; };
        if (a == "--elf")
            opt.elf = value();
        else if (a == "--iso")
            opt.iso = value();
        else if (a == "--card-dir")
            opt.cardDir = value();
        else if (a == "--pad-script")
        {
            std::string v = value();
            int player = 1;
            if (v.size() > 2 && v[1] == '=' && v[0] >= '1' && v[0] <= '4')
            {
                player = v[0] - '0';
                v = v.substr(2);
            }
            (player == 1 ? opt.padScript : opt.playerScripts[static_cast<size_t>(player - 2)]) = v;
        }
        else if (a == "--width")
            width = std::stoi(value());
        else if (a == "--height")
            height = std::stoi(value());
        else if (a == "--fullscreen")
            fullscreen = true;
        else if (a == "--no-vsync")
            window.vsync = false;
        else if (a == "--render-scale")
            renderScale = std::stof(value());
        else if (a == "--capture-dir")
            window.captureDir = value();
        else if (a == "--capture-frames")
        {
            std::stringstream list(value());
            for (std::string item; std::getline(list, item, ',');)
                if (!item.empty())
                    window.captureFrames.push_back(std::stoull(item));
        }
        else if (a == "--quit-after")
            window.quitAfterFrames = std::stoull(value());
        else if (a == "--print")
            opt.printGameOutput = true;
        else if (a == "--no-sound")
            sound = false;
        else if (a == "--audio-latency")
            audio.latencyMs = std::stod(value());
        else if (a == "--wav")
            wavPath = value();
        else if (!sc3::stateOption(a, value, opt))
        {
            std::fprintf(stderr, "usage: sc3 [--iso image] [--elf path] [--card-dir dir] [--width w] [--height h] [--fullscreen] "
                                 "[--no-vsync] [--render-scale s] [--capture-dir dir] [--capture-frames n,n,...] [--quit-after n] "
                                 "[--pad-script [n=]file]... [--print] [--no-sound] [--audio-latency ms] [--wav file] "
                                 "[--save-state file --save-state-at n] [--load-state file [--load-state-at n]]\n");
            return 2;
        }
    }
    bozo::app::video::loadAtStartup(window.width, window.height);
    {
        bozo::app::video::Settings &v = bozo::app::video::edited();
        if (width > 0 && height > 0)
            v.width = width, v.height = height;
        if (fullscreen)
            v.mode = bozo::app::video::WindowMode::Borderless;
        if (renderScale > 0.0f)
            v.renderScale = renderScale;
    }
    window.videoSettings = true;
    sc3::settings::install();
    std::error_code ec;
    if (opt.elf.empty() || !std::filesystem::is_regular_file(opt.elf, ec))
    {
        std::string searched;
        const std::filesystem::path found = bozo::app::findGameData(&searched);
        if (found.empty())
        {
            std::fprintf(stderr, "sc3: no ELF (--elf); looked for the game data at\n%s", searched.c_str());
            return 2;
        }
        opt.elf = found.string();
    }
    if (opt.cardDir.empty() && !bozo::app::userDirectory().empty())
    {
        const std::string_view folder = sc3::region::kCardFolder;
        opt.cardDir = (folder.empty() ? bozo::app::userDirectory() : bozo::app::userDirectory() / folder).string();
    }
    if (opt.iso.empty())
        opt.iso = sc3::findDiscImage(opt.elf);
    if (opt.iso.empty())
    {
        std::fprintf(stderr, "sc3: no disc image (--iso, SC3_ISO, or one .iso beside the ELF)\n");
        return 2;
    }
    bozo::det::setEnabled(false);

    sc3::useDefaultPacks(argv[0]);
    bozo::port::Registry registry;
    if (!sc3::installPort("sc3", registry))
        return 2;

    opt.gameTag = sc3::kGameTag;
    bozo::host::FreeHost host(opt);
    host.onStateMessage = [](bool, const std::string &message)
    {
        std::fprintf(stderr, "[state] %s\n", message.c_str());
        bozo::app::notify(message);
    };
#ifdef SC3_NATIVE_SOUND
    sc3::audio::attach(host.libraries());
#endif
    bozo::ee::Dispatcher d(host);
    sc3::addStateSection(host, &d.runtime());
    d.setFunctions(sc3_function_table, sc3_function_count, sc3_resume_table, sc3_resume_count);
    std::string error;
    if (!host.setUp(d, sc3_external_table, sc3_external_count, &registry, error))
    {
        std::fprintf(stderr, "sc3: %s\n", error.c_str());
        return 2;
    }
    bozo::app::DevicePad pad;
    bool scripted = !opt.padScript.empty();
    for (const std::string &script : opt.playerScripts)
        scripted = scripted || !script.empty();
    if (!scripted)
        host.libraries().pad.input = &pad;
    std::fprintf(stderr, "sc3: %s, %zu overrides, ELF %s, disc %s, user folder %s, memory cards in %s\n", bozo::port::port()->title,
                 registry.functions().size(), opt.elf.c_str(), opt.iso.c_str(), bozo::app::userDirectory().string().c_str(),
                 opt.cardDir.empty() ? "memory" : opt.cardDir.c_str());

    bozo::app::AudioDevice device(audio);
    bozo::audio::WavWriter wav;
    if (!wavPath.empty() && !wav.open(wavPath))
        std::fprintf(stderr, "sc3: cannot write %s\n", wavPath.c_str());
    if (sound)
        device.open();
    if (device.isOpen() || wav.isOpen())
        host.onAudio = [&](uint64_t, const int16_t *samples, size_t count) {
            device.push(samples, count);
            wav.write(samples, count);
        };

    bozo::app::Game game;
    game.run = [&] {
        const uint64_t frames = host.run();
        device.close();
        wav.close();
        sc3::reportAcknowledged(host.stats());
        sc3::reportEnd("sc3", host, frames);
        sc3::shutdown();
        return host.endReason().rfind("FAULT", 0) == 0 ? 1 : 0;
    };
    game.stop = [&] { host.requestStop(); };
    game.saveState = [&](int slot) { host.requestSave(bozo::app::stateSlotPath(slot)); };
    game.loadState = [&](int slot) { host.requestLoad(bozo::app::stateSlotPath(slot)); };
    game.framesEnded = [&] {
        // The game's 16:9 setting stretches the picture to 16:9 (the window reads its shape at each present).
        window.aspect = sc3::twoD::screenWide() ? 16.0f / 9.0f : 4.0f / 3.0f;
        return host.framesEnded();
    };
    return bozo::app::runWindow(window, game, &pad);
}
