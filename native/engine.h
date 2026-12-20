#pragma once
#include <memory>
#include <cstddef>
#include <cstdint>
#include <string>

namespace noise {
// Set once before constructing models; lib is an already loaded ORT DSO.
void initRuntime(void* lib);
// One ONNX Runtime session plus the model metadata. Expensive to build (tens to hundreds
// of ms); build it once per process and share it. Session::Run is thread-safe, and every
// Engine keeps its own tensors and recurrent state, so many streams can use one Model.
class Model {
public:
    Model(const void* model, size_t bytes);
    ~Model();
    struct Impl;
private:
    std::unique_ptr<Impl> p;
    friend class Engine;
};
class Engine {
public:
    explicit Engine(std::shared_ptr<Model> model);
    ~Engine();
    // Exactly 640 mono float samples at 16 kHz, streaming, 40 ms.
    void process(const float* in, float* out);
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
// Stateful sample-rate conversion + fixed delay adapter for arbitrary read sizes,
// including sizes that split an interleaved frame. Mono speech is duplicated to all
// output channels. Unsupported layouts/formats throw; callers keep the original audio.
struct VoiceGate;
class Stream {
public:
    Stream(std::shared_ptr<Model> model, int rate, int channels);
    ~Stream();
    // androidFormat: 1 = int16, 2 = uint8, 4 = float (interleaved samples, not bytes).
    void process(void* pcm, size_t samples, int androidFormat);
    void setGate(std::shared_ptr<VoiceGate> gate);
    int rate() const;
    int channels() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
