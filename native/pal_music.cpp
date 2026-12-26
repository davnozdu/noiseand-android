// pal_music: plays denoised speech into the live cellular uplink through PAL incall-music.
// stdin: signed 16-bit little-endian mono PCM at 16 kHz, written in real time by CallProbe.
// The stream is upsampled to 48 kHz stereo. A small jitter buffer absorbs the difference
// between the microphone clock and the DSP clock. A short block first waits up to 30 ms for
// the producer (CallProbe hands over 40 ms at a time), so no silence is inserted on mere
// scheduling jitter; inserted silence would only build latency that later has to be dropped.
// An overfull buffer is trimmed back to the prefill level in one step. Exits when stdin closes or PAL rejects a write. No audio is
// stored. Must run from /data/local/tmp: only that path gets a linker namespace that can
// open /vendor/lib64/libpalclient.so.
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <vector>
#include "resampler.h"
#include "surplus.h"
#include "third_party/pal/PalDefs.h"

namespace {
typedef int32_t (*fn_init)();
typedef int32_t (*fn_open)(struct pal_stream_attributes*, uint32_t, struct pal_device*, uint32_t,
                           struct modifier_kv*, pal_stream_callback, uint64_t, pal_stream_handle_t**);
typedef int32_t (*fn_h)(pal_stream_handle_t*);
typedef ssize_t (*fn_write)(pal_stream_handle_t*, struct pal_buffer*);
typedef int32_t (*fn_setbuf)(pal_stream_handle_t*, pal_buffer_config_t*, pal_buffer_config_t*);

constexpr size_t block16 = 320;        // 20 ms at 16 kHz
constexpr size_t prefill = 4 * block16;     // start after 80 ms
constexpr size_t highWater = 25 * block16;  // above 500 ms, trim back to prefill
constexpr size_t capacity = 16000;

std::mutex lock;
std::condition_variable ready;
std::vector<int16_t> ring(capacity);
size_t head = 0, fill = 0;
bool eof = false;

// The raw MIC capture has no AGC: speech peaks reach -0.5 dBFS on CPH2745. The normal voice
// path levels it in the DSP; here 6 dB of headroom and a soft knee above -4.4 dBFS keep loud
// words from clipping (heard as rasp) while quiet speech stays linear.
float limit(float x) {
    float y = 0.5f * x, a = std::fabs(y);
    if (a <= 0.6f) return y;
    return std::copysign(0.6f + 0.35f * std::tanh((a - 0.6f) / 0.35f), y);
}

void reader() {
    int16_t buf[640];
    for (;;) {
        ssize_t n = read(0, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        std::lock_guard<std::mutex> g(lock);
        if (n <= 0) { eof = true; ready.notify_all(); return; }
        for (ssize_t i = 0; i < n / 2; i++) {
            if (fill == capacity) { head = (head + 1) % capacity; --fill; }
            ring[(head + fill) % capacity] = buf[i];
            ++fill;
        }
        ready.notify_all();
    }
}
}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    void* h = dlopen("libpalclient.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) h = dlopen("/vendor/lib64/libpalclient.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { printf("music: dlopen failed: %s\n", dlerror()); return 1; }
    auto palInit = (fn_init)dlsym(h, "pal_init");
    auto palOpen = (fn_open)dlsym(h, "pal_stream_open");
    auto palStart = (fn_h)dlsym(h, "pal_stream_start");
    auto palStop = (fn_h)dlsym(h, "pal_stream_stop");
    auto palClose = (fn_h)dlsym(h, "pal_stream_close");
    auto palWrite = (fn_write)dlsym(h, "pal_stream_write");
    auto palSetBuf = (fn_setbuf)dlsym(h, "pal_stream_set_buffer_size");
    if (!palOpen || !palStart || !palStop || !palClose || !palWrite) { printf("music: missing PAL symbols\n"); return 1; }
    if (palInit) palInit();

    pal_stream_attributes attr; memset(&attr, 0, sizeof(attr));
    attr.type = PAL_STREAM_VOICE_CALL_MUSIC;
    attr.direction = PAL_AUDIO_OUTPUT;
    attr.out_media_config.sample_rate = 48000;
    attr.out_media_config.bit_width = 16;
    attr.out_media_config.aud_fmt_id = PAL_AUDIO_FMT_PCM_S16_LE;
    attr.out_media_config.ch_info.channels = 2;
    attr.out_media_config.ch_info.ch_map[0] = PAL_CHMAP_CHANNEL_FL;
    attr.out_media_config.ch_info.ch_map[1] = PAL_CHMAP_CHANNEL_FR;
    pal_stream_handle_t* stream = nullptr;
    int32_t r = palOpen(&attr, 0, nullptr, 0, nullptr, nullptr, 0, &stream);
    if (r || !stream) { printf("music: open failed %d\n", r); return 2; }
    if (palSetBuf) {
        pal_buffer_config_t in{}, out{};
        out.buf_count = 4; out.buf_size = 3840;  // 20 ms of 48 kHz stereo
        palSetBuf(stream, &in, &out);
    }
    if ((r = palStart(stream))) { printf("music: start failed %d\n", r); palClose(stream); return 2; }
    printf("music: ready\n");

    std::thread(reader).detach();
    noise::Resampler up(16000, 48000);
    std::vector<int16_t> frame(block16), out;
    out.reserve(960 * 2 + 16);
    long blocks = 0, underruns = 0, drops = 0;
    bool started = false;
    noise::Surplus surplus(block16);
    size_t left = 0;
    int result = 0;
    for (;;) {
        size_t got = 0;
        {
            std::unique_lock<std::mutex> g(lock);
            if (!started) {
                ready.wait(g, [] { return eof || fill >= prefill; });
                started = true;
            }
            if (fill < block16 && !eof)
                ready.wait_for(g, std::chrono::milliseconds(30), [] { return eof || fill >= block16; });
            if (eof && fill == 0) break;
            if (fill > highWater) { size_t d = fill - prefill; head = (head + d) % capacity; fill -= d; ++drops; }
            got = std::min(fill, block16);
            for (size_t i = 0; i < got; i++) frame[i] = ring[(head + i) % capacity];
            head = (head + got) % capacity; fill -= got;
            left = fill;
        }
        if (got < block16) { ++underruns; surplus.dry(); std::fill(frame.begin() + got, frame.end(), 0); }
        else {
            int peak = 0;
            for (int16_t s : frame) peak = std::max(peak, std::abs(int(s)));
            if (surplus.skip(left, peak < 100)) continue;
        }
        out.clear();
        for (int16_t s : frame) up.push(limit(s / 32768.0f), [&](float v) {
            int16_t y = int16_t(std::lrint(std::clamp(v, -1.0f, 0.99997f) * 32768));
            out.push_back(y); out.push_back(y);
        });
        size_t off = 0, bytes = out.size() * 2;
        while (off < bytes) {
            pal_buffer b{}; b.buffer = reinterpret_cast<uint8_t*>(out.data()) + off; b.size = bytes - off;
            ssize_t w = palWrite(stream, &b);
            if (w <= 0) { printf("music: write failed %zd\n", w); result = 3; break; }
            off += size_t(w);
        }
        if (result) break;
        if (++blocks % 250 == 0)
            printf("music: blocks=%ld underruns=%ld drops=%ld trimmed=%ld queued_ms=%zu\n", blocks, underruns, drops, surplus.trimmed, left / 16);
    }
    palStop(stream);
    palClose(stream);
    printf("music: closed blocks=%ld underruns=%ld drops=%ld\n", blocks, underruns, drops);
    return result;
}
