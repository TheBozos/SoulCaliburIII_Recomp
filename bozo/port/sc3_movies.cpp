// Sofdec answered at mwPly's level. Movies of MOVIE.AFS (partition 1) are decoded here with FFmpeg, on the game's frames, and
// Sofdec's own player is never started: full-screen ones are drawn in the frame where the game draws them (0x217458) and
// held as the renderer's backdrop for frames with no kick, smaller ones (menu previews) a picture the 2D builders ask for by
// handle, their ADX soundtracks go to the mixer through the port's PCM stream. Any other start reports its end straight away.
// A movie the player's movie pack has (movie_pack/<index>_<key>.mp4 beside the executable or in the user folder,
// scripts/sc3_movies_extract.py) shows that file's pictures instead, one for each of the disc's, its sound the disc's: a
// full-screen one any size, a texture one (the menus' previews, a mask movie's alpha in its bottom half) a whole number of
// times the disc's size each way, the 2D drawing it where the game's texture is (twoD's scale).
#include "sc3_draw.h"

#include "bozo/app/app.h"

#include "bozo/audio/port_stream.h"
#include "bozo/libs/cd.h"
#include "bozo/libs/libraries.h"
#include "bozo/render/renderer.h"


#include <cstdlib>
#include <cstring>

#ifdef SC3_HAVE_FFMPEG
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#endif

namespace sc3::movies
{
    namespace
    {
        constexpr uint32_t kMwPlySlotCount = 8u;
        constexpr uint32_t kMwPlySlotSize = 0x304u;
        constexpr uint32_t kMwPlyParameters = 0x08u;
        constexpr uint32_t kMwPlyParametersSize = 0x30u;
        constexpr uint32_t kMwPlyPaused = 0x40u;
        constexpr uint32_t kMwPlyLastEntry = 0x2FCu;
        constexpr uint32_t kFrameObjectSize = 0x90u;
        constexpr int32_t kMwPlyStatPlayEnd = 3;
        constexpr int32_t kMoviePlayStatFinished = 4;
        constexpr uint32_t kMovieStatePointer = 0x70000030u;

        uint32_t readWord(PS2Runtime *runtime, uint32_t address)
        {
            uint32_t word = 0;
            if (const uint8_t *p = runtime->memory.hostPointer(address, 4))
                std::memcpy(&word, p, 4);
            return word;
        }

        // The task's end leaves the job it runs for marked playing unless the job is released here.
        void taskEndReleasesJob(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t movieState = readWord(runtime, kMovieStatePointer);
            if (movieState && readWord(runtime, movieState + 8u) == getRegU32(ctx, 4))
                if (uint8_t *p = runtime->memory.hostPointer(movieState + 8u, 4))
                    std::memset(p, 0, 4);
            fn::MovieTaskEnd(rdram, ctx, runtime);
        }

#ifdef SC3_HAVE_FFMPEG
        PS2Runtime *g_runtime = nullptr;

        constexpr int32_t kMwPlyStatPlaying = 2;
        constexpr uint32_t kMovieAfsPartition = 1u;
        constexpr uint32_t kMwPlyCompoMode = 0x08u;
        constexpr uint32_t kMwPlyCompoAlpha = 3u;
        constexpr uint32_t kMwPlyWork = 0x20u;

        constexpr uint32_t kRate = 48000u;
        constexpr uint32_t kFullScreenWidth = 512u;
        constexpr uint64_t kBackdropKey = 0x5C3B4C4Bu;
        constexpr double kPictureTime = 1001.0 / 30000.0;
        constexpr uint32_t kSector = 2048u;

        struct Picture
        {
            double time = 0.0;
            uint32_t width = 0, height = 0;         // the picture's
            uint32_t gameWidth = 0, gameHeight = 0; // the disc's picture's, what the game is told
            std::vector<uint8_t> rgba;
        };

        // A movie's key in the movie pack: CRC-32 (zlib's) of its first 64 KB and its size (4 bytes, little-endian), as
        // scripts/sc3_movies_extract.py names it: the same movie on another release finds the same file.
        uint32_t crc32(uint32_t crc, const uint8_t *data, size_t size)
        {
            crc = ~crc;
            for (size_t i = 0; i < size; ++i)
            {
                crc ^= data[i];
                for (int k = 0; k < 8; ++k)
                    crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
            }
            return ~crc;
        }

        std::filesystem::path moviePackFile(uint32_t file, uint32_t key)
        {
            if (!options::moviePack())
                return {};
            char name[32];
            std::snprintf(name, sizeof(name), "%02u_%08x.mp4", file, key);
            std::error_code ec;
            for (const std::filesystem::path &folder : {bozo::app::executableDirectory(), bozo::app::userDirectory()})
                if (!folder.empty() && std::filesystem::is_regular_file(folder / "movie_pack" / name, ec))
                    return folder / "movie_pack" / name;
            return {};
        }

        // The movie pack's file, read through its own I/O (the kit's FFmpeg has no file protocol).
        struct PackFile
        {
            std::FILE *file = nullptr;

            bool open(const std::filesystem::path &path)
            {
#ifdef _WIN32
                file = _wfopen(path.c_str(), L"rb");
#else
                file = std::fopen(path.c_str(), "rb");
#endif
                return file != nullptr;
            }
            ~PackFile()
            {
                if (file)
                    std::fclose(file);
            }
            static int read(void *opaque, uint8_t *buffer, int size)
            {
                const size_t got = std::fread(buffer, 1, static_cast<size_t>(size), static_cast<PackFile *>(opaque)->file);
                return got == 0u ? AVERROR_EOF : static_cast<int>(got);
            }
            static int64_t seek(void *opaque, int64_t offset, int whence)
            {
                std::FILE *f = static_cast<PackFile *>(opaque)->file;
                if (whence == AVSEEK_SIZE)
                {
                    const int64_t at = tellAt(f);
                    std::fseek(f, 0, SEEK_END);
                    const int64_t size = tellAt(f);
                    seekTo(f, at, SEEK_SET);
                    return size;
                }
                return seekTo(f, offset, whence & ~AVSEEK_FORCE) == 0 ? tellAt(f) : -1;
            }
            static int64_t tellAt(std::FILE *f)
            {
#ifdef _WIN32
                return _ftelli64(f);
#else
                return ftello(f);
#endif
            }
            static int seekTo(std::FILE *f, int64_t offset, int whence)
            {
#ifdef _WIN32
                return _fseeki64(f, offset, whence);
#else
                return fseeko(f, offset, whence);
#endif
            }
        };

        // The pack's movie: its pictures in order, one asked for each the disc's movie gives.
        class PackMovie
        {
        public:
            ~PackMovie() { close(); }

            bool open(const std::filesystem::path &path)
            {
                if (!m_file.open(path))
                    return false;
                auto *buffer = static_cast<uint8_t *>(av_malloc(256u * 1024u));
                m_io = avio_alloc_context(buffer, 256 * 1024, 0, &m_file, &PackFile::read, nullptr, &PackFile::seek);
                m_format = avformat_alloc_context();
                m_format->pb = m_io;
                if (avformat_open_input(&m_format, nullptr, nullptr, nullptr) != 0 || avformat_find_stream_info(m_format, nullptr) < 0)
                    return false;
                for (unsigned i = 0; i < m_format->nb_streams; ++i)
                    if (m_format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
                    {
                        m_index = static_cast<int>(i);
                        break;
                    }
                if (m_index < 0)
                    return false;
                const AVCodecParameters *parameters = m_format->streams[m_index]->codecpar;
                const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
                m_video = codec ? avcodec_alloc_context3(codec) : nullptr;
                if (!m_video || avcodec_parameters_to_context(m_video, parameters) < 0)
                    return false;
                m_video->thread_count = 0;
                if (avcodec_open2(m_video, codec, nullptr) < 0)
                    return false;
                m_packet = av_packet_alloc();
                return true;
            }

            // Its next picture into `frame`; false at its end.
            bool next(AVFrame *frame)
            {
                while (!m_ended)
                {
                    if (avcodec_receive_frame(m_video, frame) == 0)
                        return true;
                    if (m_flushed)
                        break;
                    if (av_read_frame(m_format, m_packet) < 0)
                    {
                        avcodec_send_packet(m_video, nullptr);
                        m_flushed = true;
                        continue;
                    }
                    if (m_packet->stream_index == m_index)
                        avcodec_send_packet(m_video, m_packet);
                    av_packet_unref(m_packet);
                }
                m_ended = true;
                return false;
            }

        private:
            void close()
            {
                av_packet_free(&m_packet);
                avcodec_free_context(&m_video);
                if (m_format)
                    avformat_close_input(&m_format);
                if (m_io)
                {
                    av_freep(&m_io->buffer);
                    avio_context_free(&m_io);
                }
            }

            PackFile m_file;
            AVIOContext *m_io = nullptr;
            AVFormatContext *m_format = nullptr;
            AVCodecContext *m_video = nullptr;
            AVPacket *m_packet = nullptr;
            int m_index = -1;
            bool m_flushed = false, m_ended = false;
        };

        // The full-screen film's black bands: the rows dark in every picture shown since the film began (an all-dark
        // picture, a fade, tells nothing). With the game's 16:9 setting on, the film is shown without them, enlarged in
        // proportion about its centre, its sides cut (which also hides the shaking columns at the left edge of the films'
        // pictures); in 4:3 it keeps them.
        struct FilmBands
        {
            uint32_t width = 0, height = 0, top = 0, bottom = 0; // bottom: past the last lit row
            bool lit = false;

            void see(const std::vector<uint32_t> &rgba, uint32_t w, uint32_t h)
            {
                if (w != width || h != height)
                    *this = FilmBands{}, width = w, height = h;
                if (rgba.size() < static_cast<size_t>(w) * h)
                    return;
                const auto rowLit = [&](uint32_t y)
                {
                    const uint32_t *row = rgba.data() + static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < w; ++x)
                        if ((row[x] & 0xFFu) > 40u || ((row[x] >> 8) & 0xFFu) > 40u || ((row[x] >> 16) & 0xFFu) > 40u)
                            return true;
                    return false;
                };
                uint32_t first = 0;
                while (first < h && !rowLit(first))
                    ++first;
                if (first == h)
                    return;
                uint32_t end = h;
                while (end > first && !rowLit(end - 1u))
                    --end;
                if (!lit)
                    top = first, bottom = end, lit = true;
                else
                    top = std::min(top, first), bottom = std::max(bottom, end);
            }

            // u0 v0 u1 v1; only bands of at most 15 % in all are left out (a title lit in a strip stays whole).
            void view(float out[4], bool wide) const
            {
                out[0] = 0.0f, out[1] = 0.0f, out[2] = 1.0f, out[3] = 1.0f;
                if (!wide || !lit || bottom <= top || height == 0u || static_cast<float>(bottom - top) < static_cast<float>(height) * 0.85f)
                    return;
                out[1] = static_cast<float>(top) / static_cast<float>(height);
                out[3] = static_cast<float>(bottom) / static_cast<float>(height);
                const float half = 0.5f * (out[3] - out[1]);
                out[0] = 0.5f - half;
                out[2] = 0.5f + half;
            }
        };
        std::mutex g_filmMutex;
        FilmBands g_film;
        // Where the game last placed the film (0x217458's GS rectangle) and its 16:9 setting then.
        float g_filmRect[4] = {1728.0f, 1824.0f, 2368.0f, 2272.0f};
        bool g_filmWide = false;

        class SfdPlayer
        {
        public:
            ~SfdPlayer() { stop(); }

            bool start(const std::string &iso, uint32_t file, bool loop)
            {
                std::string error;
                uint32_t lbn = 0, bytes = 0;
                std::vector<uint8_t> head(kSector);
                if (!m_disc.open(iso, error) || !m_disc.findFile("MOVIE.AFS", lbn, bytes) || !m_disc.read(lbn, 1, head.data()) ||
                    std::memcmp(head.data(), "AFS", 4) != 0)
                    return false;
                uint32_t files = 0, entry[2] = {};
                std::memcpy(&files, head.data() + 4, 4);
                const uint32_t at = 8u + 8u * file;
                const uint32_t sectors = (at + 8u + kSector - 1u) / kSector;
                head.resize(sectors * kSector);
                if (file >= files || !m_disc.read(lbn, sectors, head.data()))
                    return false;
                std::memcpy(entry, head.data() + at, 8);
                if (entry[1] == 0u)
                    return false;
                m_base = static_cast<uint64_t>(lbn) * kSector + entry[0];
                m_size = entry[1];
                m_file = file;
                {
                    const uint64_t first = std::min<uint64_t>(m_size, 64u * 1024u);
                    const uint32_t skip = static_cast<uint32_t>(m_base % kSector);
                    std::vector<uint8_t> start(((skip + first + kSector - 1u) / kSector) * kSector);
                    m_pack.clear();
                    if (m_disc.read(static_cast<uint32_t>(m_base / kSector), static_cast<uint32_t>(start.size() / kSector), start.data()))
                    {
                        const uint32_t size = static_cast<uint32_t>(m_size);
                        const uint8_t sizeBytes[4] = {static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size >> 16),
                                                      static_cast<uint8_t>(size >> 24)};
                        const uint32_t key = crc32(crc32(0u, start.data() + skip, static_cast<size_t>(first)), sizeBytes, 4u);
                        m_pack = moviePackFile(file, key);
                        std::fprintf(stderr, "[sc3:movies] file %u key %08x%s%s\n", file, key, m_pack.empty() ? "" : ": ",
                                     m_pack.empty() ? "" : m_pack.string().c_str());
                    }
                }
                m_loop = loop;
                {
                    std::lock_guard<std::mutex> lock(g_filmMutex);
                    g_film = FilmBands{};
                }
                m_thread = std::thread([this] { decode(); });
                return true;
            }

            void stop()
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_quit = true;
                    m_active = false;
                    clearBackdropLocked();
                }
                m_wake.notify_all();
                if (m_thread.joinable())
                    m_thread.join();
                report();
            }

            // At the frame ends: the clock moves on, the picture of that time is the current one. A deterministic run, and a
            // full-screen film, wait for the decoder to be ahead; in real time a preview (a movie in a texture) does not: the
            // mode menu starts one at each move of the cursor, and the game waited for 8 pictures and half a second of sound
            // each time (frames of 20 to 30 ms, the game's sound starved: it crackled while the cursor was held).
            void update(double field, bool realTime)
            {
                const double now = static_cast<double>(++m_ticks) * field;
                std::unique_lock<std::mutex> lock(m_mutex);
                if (!m_active)
                    return;
                const auto ready = [&] { return m_quit || m_decoderDone || fullLocked(); };
                if (!realTime || !m_opened || m_fullScreen)
                    m_wake.wait(lock, ready);
                m_now = now;
                advanceLocked();
                if (m_fullScreen)
                    showBackdropLocked();
                updateEndLocked();
            }

            // Mixes up to `count` frames of its soundtrack into `out`; the frames it had.
            size_t mixAudio(int32_t *out, size_t count)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_active)
                    return 0;
                const size_t available = std::min(count, m_audio.size() / 2u);
                for (size_t i = 0; i < available * 2u; ++i)
                    out[i] += m_audio[i];
                m_audio.erase(m_audio.begin(), m_audio.begin() + static_cast<std::ptrdiff_t>(available * 2u));
                updateEndLocked();
                m_wake.notify_all();
                return available;
            }

            bool active()
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                updateEndLocked();
                return m_active;
            }

            bool frameInfo(bool alphaMovie, uint32_t &width, uint32_t &height, uint32_t &number)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_active || m_current.empty())
                    return false;
                width = m_gameWidth;
                height = alphaMovie ? m_gameHeight / 2u : m_gameHeight;
                number = m_number;
                return true;
            }

            std::shared_ptr<const bozo::render::Texture> fullScreenPicture()
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return m_active && m_fullScreen && m_backdropShown ? m_picture : nullptr;
            }

            bool fullScreenPlaying()
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return m_active && m_fullScreen;
            }

            // RGBA rows, alpha 0x80 = 1.0 or a mask movie's luma from the picture's bottom half. Nothing is copied while `known` is
            // still the current picture's number.
            bool picture(bool alphaMovie, uint32_t known, std::vector<uint32_t> &rgba, uint32_t &width, uint32_t &height, uint32_t &number,
                         uint32_t &scale)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_active || m_fullScreen || m_current.empty())
                    return false;
                const uint32_t rows = alphaMovie ? m_height / 2u : m_height;
                width = m_width;
                height = rows;
                number = m_number;
                scale = m_gameWidth != 0u ? std::max(1u, m_width / m_gameWidth) : 1u;
                if (known == m_number)
                    return true;
                rgba.resize(static_cast<size_t>(m_width) * rows);
                for (uint32_t y = 0; y < rows; ++y)
                    for (uint32_t x = 0; x < m_width; ++x)
                    {
                        const uint8_t *src = m_current.data() + (static_cast<size_t>(y) * m_width + x) * 4u;
                        const uint8_t *mask = src + static_cast<size_t>(rows) * m_width * 4u;
                        const uint32_t luma = (mask[0] * 77u + mask[1] * 150u + mask[2] * 29u) >> 8;
                        const uint32_t alpha = alphaMovie ? (luma * 0x80u + 127u) / 255u : 0x80u;
                        rgba[static_cast<size_t>(y) * m_width + x] = src[0] | (src[1] << 8) | (src[2] << 16) | (alpha << 24);
                    }
                return true;
            }

        private:
            void report()
            {
                if (m_reported)
                    return;
                m_reported = true;
                std::fprintf(stderr, "[sc3:movies] file %u %ux%u%s%s: %u pictures, clock %.2f s (%.2f/s)\n", m_file, m_width, m_height,
                             m_fullScreen ? " full screen" : " texture", m_loop ? " loop" : "", m_number, m_now,
                             m_now > 0.0 ? m_number / m_now : 0.0);
            }

            bool fullLocked() const
            {
                const size_t audioFrames = m_audio.size() / 2u;
                return (m_frames.size() >= 8u && (!m_hasAudio || audioFrames >= kRate / 2u)) || m_frames.size() >= 48u || audioFrames >= kRate * 8u;
            }

            void advanceLocked()
            {
                bool popped = false;
                while (!m_frames.empty() && m_frames.front().time <= m_now)
                {
                    m_current.swap(m_frames.front().rgba);
                    m_width = m_frames.front().width;
                    m_height = m_frames.front().height;
                    m_gameWidth = m_frames.front().gameWidth;
                    m_gameHeight = m_frames.front().gameHeight;
                    m_frames.pop_front();
                    ++m_number;
                    popped = true;
                }
                if (popped)
                    m_wake.notify_all();
            }

            void updateEndLocked()
            {
                if (m_active && m_decoderDone && m_frames.empty() && m_audio.empty())
                {
                    m_active = false;
                    clearBackdropLocked();
                }
            }

            void showBackdropLocked()
            {
                bozo::render::Renderer &renderer = bozo::render::Renderer::instance();
                if (!renderer.enabled() || (m_backdropShown && m_backdropNumber == m_number))
                    return;
                auto picture = std::make_shared<bozo::render::Texture>();
                picture->key = kBackdropKey;
                picture->version = ++m_backdropVersion;
                picture->width = m_current.empty() ? 640u : m_width;
                picture->height = m_current.empty() ? 448u : m_height;
                picture->rgba.assign(static_cast<size_t>(picture->width) * picture->height, 0xFF000000u);
                if (!m_current.empty())
                {
                    std::memcpy(picture->rgba.data(), m_current.data(), picture->rgba.size() * 4u);
                    for (uint32_t &c : picture->rgba)
                        c |= 0xFF000000u;
                }
                // The frame's screen (640 x 448 from GS 1728, 1824), the picture where the game places it and, enlarged
                // past that place, its part in view (FilmBands) filling it, as the frame draws it (ot::drawPicture).
                bozo::render::Screen screen;
                screen.originX = 0.0f;
                screen.originY = 0.0f;
                screen.width = 640.0f;
                screen.height = 448.0f;
                float view[4], rect[4];
                {
                    std::lock_guard<std::mutex> lock(g_filmMutex);
                    g_film.see(picture->rgba, picture->width, picture->height);
                    g_film.view(view, g_filmWide);
                    std::copy(g_filmRect, g_filmRect + 4, rect);
                }
                const float width = (rect[2] - rect[0]) / (view[2] - view[0]), height = (rect[3] - rect[1]) / (view[3] - view[1]);
                m_picture = picture;
                renderer.setBackdrop(std::move(picture), screen, rect[0] - 1728.0f - view[0] * width, rect[1] - 1824.0f - view[1] * height,
                                     width, height, true);
                m_backdropShown = true;
                m_backdropNumber = m_number;
            }

            void clearBackdropLocked()
            {
                if (!m_backdropShown)
                    return;
                m_backdropShown = false;
                m_picture.reset();
                bozo::render::Renderer::instance().clearBackdrop();
            }

            static int readPacket(void *opaque, uint8_t *buffer, int size)
            {
                auto *self = static_cast<SfdPlayer *>(opaque);
                const uint64_t left = self->m_size - self->m_position;
                if (left == 0u)
                    return AVERROR_EOF;
                const uint64_t at = self->m_base + self->m_position;
                const uint32_t skip = static_cast<uint32_t>(at % kSector);
                const uint32_t wanted = static_cast<uint32_t>(std::min<uint64_t>(left, static_cast<uint64_t>(size)));
                const uint32_t sectors = (skip + wanted + kSector - 1u) / kSector;
                self->m_read.resize(static_cast<size_t>(sectors) * kSector);
                if (!self->m_disc.read(static_cast<uint32_t>(at / kSector), sectors, self->m_read.data()))
                    return AVERROR_EOF;
                std::memcpy(buffer, self->m_read.data() + skip, wanted);
                self->m_position += wanted;
                return static_cast<int>(wanted);
            }

            static int64_t seekPacket(void *opaque, int64_t offset, int whence)
            {
                auto *self = static_cast<SfdPlayer *>(opaque);
                if (whence == AVSEEK_SIZE)
                    return static_cast<int64_t>(self->m_size);
                int64_t target = offset;
                if ((whence & ~AVSEEK_FORCE) == SEEK_CUR)
                    target += static_cast<int64_t>(self->m_position);
                else if ((whence & ~AVSEEK_FORCE) == SEEK_END)
                    target += static_cast<int64_t>(self->m_size);
                if (target < 0 || static_cast<uint64_t>(target) > self->m_size)
                    return -1;
                self->m_position = static_cast<uint64_t>(target);
                return target;
            }

            bool waitForRoom()
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_wake.notify_all();
                m_wake.wait(lock, [this] { return m_quit || !fullLocked(); });
                return !m_quit;
            }

            void decodePass()
            {
                m_position = 0;
                AVFormatContext *format = avformat_alloc_context();
                auto *ioBuffer = static_cast<uint8_t *>(av_malloc(64u * 1024u));
                AVIOContext *io = avio_alloc_context(ioBuffer, 64 * 1024, 0, this, &SfdPlayer::readPacket, nullptr, &SfdPlayer::seekPacket);
                format->pb = io;
                AVCodecContext *video = nullptr, *audio = nullptr;
                SwsContext *scaler = nullptr;
                SwrContext *resampler = nullptr;
                int videoIndex = -1, audioIndex = -1;
                if (avformat_open_input(&format, nullptr, nullptr, nullptr) == 0 && avformat_find_stream_info(format, nullptr) >= 0)
                {
                    for (unsigned i = 0; i < format->nb_streams; ++i)
                    {
                        const AVCodecParameters *parameters = format->streams[i]->codecpar;
                        if (parameters->codec_type == AVMEDIA_TYPE_VIDEO && videoIndex < 0)
                            videoIndex = static_cast<int>(i);
                        else if (parameters->codec_id == AV_CODEC_ID_ADPCM_ADX && audioIndex < 0)
                            audioIndex = static_cast<int>(i);
                    }
                    const auto openDecoder = [&](int index) -> AVCodecContext *
                    {
                        if (index < 0)
                            return nullptr;
                        const AVCodecParameters *parameters = format->streams[index]->codecpar;
                        const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
                        AVCodecContext *context = codec ? avcodec_alloc_context3(codec) : nullptr;
                        if (context && (avcodec_parameters_to_context(context, parameters) < 0 || avcodec_open2(context, codec, nullptr) < 0))
                            avcodec_free_context(&context);
                        return context;
                    };
                    video = openDecoder(videoIndex);
                    audio = openDecoder(audioIndex);
                    if (audio)
                    {
                        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                        if (swr_alloc_set_opts2(&resampler, &stereo, AV_SAMPLE_FMT_S16, kRate, &audio->ch_layout, audio->sample_fmt,
                                                audio->sample_rate, 0, nullptr) < 0 ||
                            swr_init(resampler) < 0)
                            swr_free(&resampler);
                    }
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_hasAudio = resampler != nullptr;
                    m_opened = true;
                    if (video)
                        m_fullScreen = static_cast<uint32_t>(video->width) >= kFullScreenWidth;
                }
                // The pack's pictures.
                std::unique_ptr<PackMovie> pack;
                if (video && !m_pack.empty())
                {
                    pack = std::make_unique<PackMovie>();
                    if (!pack->open(m_pack))
                    {
                        std::fprintf(stderr, "[sc3:movies] file %u: cannot read %s, the disc's pictures shown\n", m_file, m_pack.string().c_str());
                        pack.reset();
                    }
                }
                AVFrame *packFrame = pack ? av_frame_alloc() : nullptr;
                AVPacket *packet = av_packet_alloc();
                AVFrame *frame = av_frame_alloc();
                const auto drainVideo = [&]
                {
                    while (avcodec_receive_frame(video, frame) == 0)
                    {
                        Picture out;
                        out.gameWidth = static_cast<uint32_t>(frame->width);
                        out.gameHeight = static_cast<uint32_t>(frame->height);
                        if (pack && !pack->next(packFrame))
                            pack.reset(); // shorter than the disc's: the disc's pictures to the end
                        // A texture movie's picture: the disc's size times a whole number each way, or the disc's pictures.
                        if (pack && !m_fullScreen &&
                            (packFrame->width % frame->width != 0 || packFrame->height % frame->height != 0 ||
                             packFrame->width / frame->width != packFrame->height / frame->height || packFrame->width / frame->width > 8))
                        {
                            std::fprintf(stderr, "[sc3:movies] file %u: %dx%d is not a whole multiple of the disc's %dx%d, the disc's pictures shown\n",
                                         m_file, packFrame->width, packFrame->height, frame->width, frame->height);
                            pack.reset();
                        }
                        const AVFrame *shown = pack ? packFrame : frame;
                        scaler = sws_getCachedContext(scaler, shown->width, shown->height, static_cast<AVPixelFormat>(shown->format), shown->width,
                                                      shown->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
                        out.width = static_cast<uint32_t>(shown->width);
                        out.height = static_cast<uint32_t>(shown->height);
                        out.rgba.resize(static_cast<size_t>(out.width) * out.height * 4u);
                        uint8_t *planes[1] = {out.rgba.data()};
                        const int strides[1] = {static_cast<int>(out.width * 4u)};
                        sws_scale(scaler, shown->data, shown->linesize, 0, shown->height, planes, strides);
                        out.time = static_cast<double>(m_decoded++) * kPictureTime;
                        std::lock_guard<std::mutex> lock(m_mutex);
                        m_frames.push_back(std::move(out));
                        m_wake.notify_all();
                    }
                };
                const auto drainAudio = [&]
                {
                    while (avcodec_receive_frame(audio, frame) == 0)
                    {
                        const int capacity = swr_get_out_samples(resampler, frame->nb_samples);
                        std::vector<int16_t> pcm(static_cast<size_t>(std::max(capacity, 0)) * 2u);
                        uint8_t *planes[1] = {reinterpret_cast<uint8_t *>(pcm.data())};
                        const int produced = swr_convert(resampler, planes, capacity, const_cast<const uint8_t **>(frame->extended_data), frame->nb_samples);
                        if (produced <= 0)
                            continue;
                        std::lock_guard<std::mutex> lock(m_mutex);
                        m_audio.insert(m_audio.end(), pcm.begin(), pcm.begin() + produced * 2);
                    }
                };
                while (video && waitForRoom() && av_read_frame(format, packet) >= 0)
                {
                    if (packet->stream_index == videoIndex && avcodec_send_packet(video, packet) >= 0)
                        drainVideo();
                    else if (resampler && packet->stream_index == audioIndex && avcodec_send_packet(audio, packet) >= 0)
                        drainAudio();
                    av_packet_unref(packet);
                }
                if (video && !m_quit)
                {
                    avcodec_send_packet(video, nullptr);
                    drainVideo();
                }
                if (!video)
                    std::fprintf(stderr, "[sc3:movies] file %u: cannot decode the SFD\n", m_file);
                av_frame_free(&frame);
                av_frame_free(&packFrame);
                pack.reset();
                av_packet_free(&packet);
                sws_freeContext(scaler);
                swr_free(&resampler);
                avcodec_free_context(&video);
                avcodec_free_context(&audio);
                avformat_close_input(&format);
                if (io)
                {
                    av_freep(&io->buffer);
                    avio_context_free(&io);
                }
            }

            void decode()
            {
                do
                {
                    const uint64_t before = m_decoded;
                    decodePass();
                    if (m_decoded == before)
                        break;
                } while (m_loop && !m_quit);
                std::lock_guard<std::mutex> lock(m_mutex);
                m_decoderDone = true;
                m_wake.notify_all();
            }

            bozo::libs::DiscImage m_disc;
            std::vector<uint8_t> m_read;
            std::thread m_thread;
            std::mutex m_mutex;
            std::condition_variable m_wake;
            uint64_t m_base = 0, m_size = 0, m_position = 0, m_decoded = 0, m_ticks = 0, m_backdropVersion = 0;
            double m_now = 0.0;
            std::deque<Picture> m_frames;
            std::deque<int16_t> m_audio;
            std::vector<uint8_t> m_current;
            std::shared_ptr<const bozo::render::Texture> m_picture;
            std::filesystem::path m_pack; // the movie pack's file for it, if any
            uint32_t m_gameWidth = 0, m_gameHeight = 0;
            uint32_t m_width = 0, m_height = 0, m_number = 0, m_file = 0, m_backdropNumber = 0;
            bool m_loop = false, m_opened = false, m_fullScreen = false, m_decoderDone = false, m_hasAudio = false, m_backdropShown = false, m_reported = false, m_active = true;
            std::atomic<bool> m_quit{false};
        };

        std::map<uint32_t, std::shared_ptr<SfdPlayer>> g_players;
        uint64_t g_audioTicks = 0, g_audioPushed = 0;

        std::shared_ptr<SfdPlayer> find(uint32_t handle)
        {
            const auto it = g_players.find(handle);
            return it != g_players.end() ? it->second : nullptr;
        }

        // What the soundtracks owe the stream by the clock, plus a lead that outlasts a slow frame on the host's clock and the
        // mixer's block in a deterministic run. Silence is not pushed: the stream adds nothing when it has none.
        void pushAudio(PS2Runtime *runtime, bool realTime, double field)
        {
            const double now = static_cast<double>(++g_audioTicks) * field;
            const uint64_t target = static_cast<uint64_t>(now * kRate) + (realTime ? kRate / 5u : std::max<uint64_t>(kRate / 60u, static_cast<uint64_t>(field * kRate)));
            if (target <= g_audioPushed)
                return;
            const size_t count = static_cast<size_t>(std::min<uint64_t>(target - g_audioPushed, kRate / 2u));
            std::vector<int32_t> sum(count * 2u, 0);
            size_t frames = 0;
            for (const auto &entry : g_players)
                frames = std::max(frames, entry.second->mixAudio(sum.data(), count));
            std::vector<int16_t> pcm(frames * 2u);
            for (size_t i = 0; i < pcm.size(); ++i)
                pcm[i] = static_cast<int16_t>(std::clamp(sum[i], -32768, 32767));
            bozo::port::audioStream(runtime).push(pcm.data(), frames);
            g_audioPushed += count;
        }

        void stopPlayer(uint32_t handle)
        {
            const auto it = g_players.find(handle);
            if (it == g_players.end())
                return;
            const std::shared_ptr<SfdPlayer> player = std::move(it->second);
            g_players.erase(it);
            player->stop();
        }

        void start(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            stopPlayer(getRegU32(ctx, 4));
            ctx->pc = getRegU32(ctx, 31);
        }

        void startFromAfs(R5900Context *ctx, PS2Runtime *runtime, bool loop)
        {
            const uint32_t handle = getRegU32(ctx, 4);
            stopPlayer(handle);
            static const bool noOneShots = std::getenv("SC3_NO_MOVIES") != nullptr;
            // File 4 in scene 0x1E: the THX film at start-up.
            const bool thx = !loop && getRegU32(ctx, 6) == 4u && readWord(runtime, addr::Scene) == 0x1Eu;
            if (getRegU32(ctx, 5) == kMovieAfsPartition && (loop || !noOneShots) && (!thx || options::thxFilm()))
            {
                auto player = std::make_shared<SfdPlayer>();
                if (player->start(bozo::port::libraries(runtime).cd.disc.path(), getRegU32(ctx, 6), loop))
                {
                    g_players[handle] = std::move(player);
                    std::fprintf(stderr, "[sc3:movies] handle 0x%x plays file %u\n", handle, getRegU32(ctx, 6));
                }
            }
            ctx->pc = getRegU32(ctx, 31);
        }

        void startAfs(uint8_t *, R5900Context *ctx, PS2Runtime *runtime) { startFromAfs(ctx, runtime, false); }
        void startAfsLp(uint8_t *, R5900Context *ctx, PS2Runtime *runtime) { startFromAfs(ctx, runtime, true); }

        void getStat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const auto player = find(getRegU32(ctx, 4));
            setReturnS32(ctx, player && player->active() ? kMwPlyStatPlaying : kMwPlyStatPlayEnd);
            ctx->pc = getRegU32(ctx, 31);
        }

        void playStat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const auto player = find(getRegU32(ctx, 4));
            setReturnS32(ctx, !player ? kMoviePlayStatFinished : player->active() ? kMwPlyStatPlaying : kMwPlyStatPlayEnd);
            ctx->pc = getRegU32(ctx, 31);
        }

        // The game takes a frame object with no pixels: a smaller movie's pictures go to the renderer by handle (picture
        // below), a full-screen one's where 0x217458 places its sprite (fullScreenDraw), never through its GIF image
        // packets. The object's buffer is the player's unused work area.
        void getCurFrm(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t handle = getRegU32(ctx, 4);
            const auto player = find(handle);
            uint8_t *object = runtime->memory.hostPointer(getRegU32(ctx, 5), kFrameObjectSize);
            if (object)
                std::memset(object, 0, kFrameObjectSize);
            uint32_t width = 0, height = 0, number = 0;
            const uint32_t buffer = (readWord(runtime, handle + kMwPlyWork) + 63u) & ~63u;
            if (object && player && player->frameInfo(readWord(runtime, handle + kMwPlyCompoMode) == kMwPlyCompoAlpha, width, height, number))
            {
                const uint32_t fields[][2] = {{0x00u, buffer}, {0x04u, number}, {0x0Cu, width}, {0x10u, height}, {0x14u, width}, {0x18u, height}, {0x24u, number}};
                for (const auto &field : fields)
                    std::memcpy(object + field[0], &field[1], 4);
            }
            ctx->pc = getRegU32(ctx, 31);
        }

        void isNextFrmReady(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, find(getRegU32(ctx, 4)) ? 1 : 0);
            ctx->pc = getRegU32(ctx, 31);
        }

        void stopCall(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            stopPlayer(getRegU32(ctx, 4));
            ctx->pc = getRegU32(ctx, 31);
        }
#else
        void stopPlayer(uint32_t) {}

        void start(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = getRegU32(ctx, 31); }

        void getCurFrm(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (uint8_t *object = runtime->memory.hostPointer(getRegU32(ctx, 5), kFrameObjectSize))
                std::memset(object, 0, kFrameObjectSize);
            ctx->pc = getRegU32(ctx, 31);
        }

        void isNextFrmReady(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, 0);
            ctx->pc = getRegU32(ctx, 31);
        }

        void getStat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, kMwPlyStatPlayEnd);
            ctx->pc = getRegU32(ctx, 31);
        }

        void playStat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, kMoviePlayStatFinished);
            ctx->pc = getRegU32(ctx, 31);
        }
#endif

        void answered(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = getRegU32(ctx, 31); }

        // 0x217458 (pixels, width, height, packets): the picture's sprite as 0x216860 places it, a 16:9 band on a 4:3
        // screen unless the display settings' +0x50 is set.
        void fullScreenDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const int32_t w = getRegS32(ctx, 5), h = getRegS32(ctx, 6);
            const bool wide = readWord(runtime, readWord(runtime, addr::ScreenMode) + 0x50u) != 0u;
            const float fw = static_cast<float>(w);
            float x0, y0, x1, y1;
            if (h >= 401 && !wide)
            {
                x0 = static_cast<float>(static_cast<int32_t>(2048.0f - (fw * 0.5f + 0.5f)));
                y0 = static_cast<float>(static_cast<int32_t>(2048.0f - (fw * 0.5625f * 0.5f + 0.5f)));
                x1 = x0 + static_cast<float>(static_cast<int32_t>(fw + 0.5f));
                y1 = y0 + static_cast<float>(static_cast<int32_t>(fw * 0.5625f + 0.5f));
            }
            else if (h < 401 && wide)
            {
                const float scaled = fw * (369.6f / static_cast<float>(h));
                x0 = static_cast<float>(static_cast<int32_t>(2048.0f - (scaled * 0.5f + 0.5f)));
                y0 = 1823.0f;
                x1 = x0 + static_cast<float>(static_cast<int32_t>(scaled + 0.5f));
                y1 = y0 + 448.0f;
            }
            else
            {
                x0 = static_cast<float>(2048 - w / 2);
                y0 = static_cast<float>(2048 - h / 2);
                x1 = x0 + fw;
                y1 = y0 + static_cast<float>(h);
            }
#ifdef SC3_HAVE_FFMPEG
            {
                std::lock_guard<std::mutex> lock(g_filmMutex);
                g_filmWide = wide;
                g_filmRect[0] = x0, g_filmRect[1] = y0, g_filmRect[2] = x1, g_filmRect[3] = y1;
            }
#endif
            ot::drawMovie(rdram, x0, y0, x1, y1);
            fn::MovieFullScreenDraw(rdram, ctx, runtime);
        }

        // A handle holds what the game gave and the overrides read: no decoder is ever made behind it, which is what
        // keeps Sofdec's own create and destroy, with their timer and IPU set-up, from being reached.
        void create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t parameters = getRegU32(ctx, 4);
            uint32_t created = 0u;
            for (uint32_t i = 0u; parameters != 0u && i < kMwPlySlotCount && created == 0u; ++i)
            {
                const uint32_t handle = addr::MwPlySlots + i * kMwPlySlotSize;
                uint32_t used = 0u;
                std::memcpy(&used, rdram + handle, 4);
                if (used == 1u)
                    continue;
                std::memset(rdram + handle, 0, kMwPlySlotSize);
                std::memcpy(rdram + handle + kMwPlyParameters, rdram + parameters, kMwPlyParametersSize);
                const uint32_t usedNow = 1u, noEntry = ~0u;
                std::memcpy(rdram + handle, &usedNow, 4);
                std::memcpy(rdram + handle + kMwPlyLastEntry, &noEntry, 4);
                created = handle;
            }
            setReturnU32(ctx, created);
            ctx->pc = getRegU32(ctx, 31);
        }

        void destroy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t handle = getRegU32(ctx, 4);
            stopPlayer(handle);
            if (handle != 0u)
                std::memset(rdram + handle, 0, kMwPlySlotSize);
            ctx->pc = getRegU32(ctx, 31);
        }

        void pause(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t paused = getRegU32(ctx, 5);
            std::memcpy(rdram + getRegU32(ctx, 4) + kMwPlyPaused, &paused, 4);
            ctx->pc = getRegU32(ctx, 31);
        }

        void isPause(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t paused = 0u;
            std::memcpy(&paused, rdram + getRegU32(ctx, 4) + kMwPlyPaused, 4);
            setReturnU32(ctx, paused);
            ctx->pc = getRegU32(ctx, 31);
        }
    }

    void tick(PS2Runtime *runtime)
    {
#ifdef SC3_HAVE_FFMPEG
        if (g_players.empty())
        {
            g_audioTicks = g_audioPushed = 0;
            return;
        }
        g_runtime = runtime;
        const bool realTime = bozo::port::host(runtime).realTime();
        const double field = clock::fieldSeconds(runtime);
        for (const auto &entry : g_players)
            entry.second->update(field, realTime);
        pushAudio(runtime, realTime, field);
#else
        (void)runtime;
#endif
    }

    bool picture(PS2Runtime *runtime, uint32_t handle, uint32_t known, std::vector<uint32_t> &rgba, uint32_t &width, uint32_t &height, uint32_t &number,
                 uint32_t &scale)
    {
#ifdef SC3_HAVE_FFMPEG
        const auto player = find(handle);
        return player && player->picture(readWord(runtime, handle + kMwPlyCompoMode) == kMwPlyCompoAlpha, known, rgba, width, height, number, scale);
#else
        (void)runtime, (void)handle, (void)known, (void)rgba, (void)width, (void)height, (void)number, (void)scale;
        return false;
#endif
    }

    void stateLoaded()
    {
#ifdef SC3_HAVE_FFMPEG
        while (!g_players.empty())
            stopPlayer(g_players.begin()->first);
        g_audioTicks = g_audioPushed = 0;
#endif
    }

    std::string unsaveable()
    {
#ifdef SC3_HAVE_FFMPEG
        if (!g_players.empty())
            return "a movie is playing";
#endif
        return {};
    }

    void filmView(float view[4])
    {
        view[0] = 0.0f, view[1] = 0.0f, view[2] = 1.0f, view[3] = 1.0f;
#ifdef SC3_HAVE_FFMPEG
        std::lock_guard<std::mutex> lock(g_filmMutex);
        g_film.view(view, g_filmWide);
#endif
    }

    bool fullScreenPlaying()
    {
#ifdef SC3_HAVE_FFMPEG
        for (const auto &entry : g_players)
            if (entry.second->fullScreenPlaying())
                return true;
#endif
        return false;
    }

    std::shared_ptr<const bozo::render::Texture> fullScreenPicture()
    {
#ifdef SC3_HAVE_FFMPEG
        for (const auto &entry : g_players)
            if (auto picture = entry.second->fullScreenPicture())
                return picture;
#endif
        return nullptr;
    }

    void shutdown()
    {
#ifdef SC3_HAVE_FFMPEG
        for (const auto &entry : g_players)
            entry.second->stop();
        g_players.clear();
        g_runtime = nullptr;
#endif
    }

    void install(Registry &runtime)
    {
        for (uint32_t address : addr::MwPlyStarts)
            runtime.registerFunction(address, &start);
        runtime.registerFunction(addr::MwPlyGetStat, &getStat);
        runtime.registerFunction(addr::MoviePlayStat, &playStat);
        runtime.registerFunction(addr::MovieTaskEnd, &taskEndReleasesJob);
        runtime.registerFunction(addr::MwPlyCreate, &create);
        runtime.registerFunction(addr::MwPlyDestroy, &destroy);
        runtime.registerFunction(addr::MwPlyPause, &pause);
        runtime.registerFunction(addr::MwPlyIsPause, &isPause);
        for (uint32_t setting : addr::MwPlyDecoderSettings)
            runtime.registerFunction(setting, &answered);
        runtime.registerFunction(addr::MwPlyGetCurFrm, &getCurFrm);
        runtime.registerFunction(addr::MovieFullScreenDraw, &fullScreenDraw);
        runtime.registerFunction(addr::MwPlyRelCurFrm, &answered);
        runtime.registerFunction(addr::MwPlyIsNextFrmReady, &isNextFrmReady);
#ifdef SC3_HAVE_FFMPEG
        twoD::setMoviePictures([](uint32_t handle, uint32_t known, std::vector<uint32_t> &rgba, uint32_t &width, uint32_t &height, uint32_t &number,
                                  uint32_t &scale) { return g_runtime && picture(g_runtime, handle, known, rgba, width, height, number, scale); });
        runtime.registerFunction(addr::MwPlyStartAfs, &startAfs);
        runtime.registerFunction(addr::MwPlyStartAfsLp, &startAfsLp);
        runtime.registerFunction(addr::MwPlyStop, &stopCall);
#else
        runtime.registerFunction(addr::MwPlyStartAfs, &start);
        runtime.registerFunction(addr::MwPlyStartAfsLp, &start);
        runtime.registerFunction(addr::MwPlyStop, &start);
#endif
    }
}
