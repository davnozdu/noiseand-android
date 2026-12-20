#pragma once
#include <memory>
#include <cstddef>
#include <cstdint>
#include <string>

namespace noise {
// Set once before constructing engines; lib is an already loaded ORT DSO.
void initRuntime(void* lib);
class Engine {
public:
    Engine(const void* model, size_t bytes);
    ~Engine();
    // Exactly 640 mono float samples at 16 kHz, streaming, 40 ms.
    void process(const float* in, float* out);
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
// Stateful sample-rate conversion + fixed delay adapter for arbitrary read sizes.
// Mono speech is duplicated to all output channels. Unsupported formats bypass.
class Stream {
public:
    Stream(const void* model, size_t bytes, int rate, int channels);
    ~Stream();
    void process(void* pcm, size_t samples, int androidFormat);
    int rate() const;
    int channels() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
