#pragma once
#include <array>
#include <memory>
#include <cstddef>
#include <vector>
#include "turns.h"
namespace noise {
using VoiceVector=std::array<float,512>;
VoiceVector identify(const void* weights,size_t size,const short* pcm,int count);
void acceptMatcher(int socket);
struct VoiceGate {
    VoiceGate(int socket,const char* enabled,const void* model,size_t bytes);
    ~VoiceGate();
    void process(float* block) noexcept;
private:
    struct Work;
    std::shared_ptr<Work> work;
    Turns turns;
    // The last blocks of speech, the oldest at next.
    std::vector<short> history=std::vector<short>(voiceMost*640);
    int next=0;
    // NOISEAND_GATE of the app itself: full, a stranger is not heard at all; open, everybody is; otherwise a stranger is turned down.
    // An app may change it while it records. Those that never set it before the capture are not asked again: getenv is not safe
    // beside a setenv of theirs.
    bool wishes=false;
    char mode=0;
    long blocks=0,muted=0;
    float gain=1;
};
}
