#pragma once
#include <array>
#include <memory>
#include <cstddef>
namespace noise {
using VoiceVector=std::array<float,512>;
VoiceVector identify(const void* weights,size_t size,const short* pcm,int count);
void acceptMatcher(int socket);
struct VoiceGate {
    VoiceGate(int socket,const char* enabled,const void* model,size_t bytes);
    void process(float* block) noexcept;
private:
    struct Work;
    std::shared_ptr<Work> work;
    std::array<short,25600> history{};
    size_t used=0;
    float gain=1;
};
}
