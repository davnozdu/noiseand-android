#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace noise {
// Windowed-sinc polyphase resampler. FIR histories persist across arbitrary read
// boundaries; no heap allocation after construction.
//
// Output instants are tracked as an exact rational (pos = posNum / to input samples).
// A floating accumulator (pos += from/to) picks up a systematic rounding bias once pos
// grows large and drifts by whole samples after a few hours, which eventually starves
// the fixed-delay queue in Stream.
struct Resampler {
    static constexpr int phases=256;
    int64_t from,to,posNum=0,index=-1;
    int taps;
    std::vector<float> hist,coeff;
    // Taps scale with the decimation factor so the transition band stays the same
    // width in output terms (48 taps up to 3:1, 96 taps for 96k -> 16k).
    Resampler(int f,int t):from(f),to(t),taps(std::max(48,16*int((f+t-1)/t))),hist(size_t(taps)),coeff(size_t(taps)*phases) {
        double cutoff=std::min(1.0,double(t)/f)*0.90;
        for(int p=0;p<phases;p++) {
            double sum=0;
            for(int k=0;k<taps;k++) {
                double x=k-(taps-1)/2.0+double(p)/phases;
                double sinc=std::abs(x)<1e-12?cutoff:std::sin(M_PI*cutoff*x)/(M_PI*x);
                double w=0.42-0.5*std::cos(2*M_PI*k/(taps-1))+0.08*std::cos(4*M_PI*k/(taps-1));
                coeff[size_t(p)*taps+k]=float(sinc*w);sum+=sinc*w;
            }
            for(int k=0;k<taps;k++) coeff[size_t(p)*taps+k]/=float(sum);
        }
    }
    // Scheduling only: advances one input sample and calls onPhase(phase) for every
    // output instant that falls before the next input. Exposed for the drift test.
    template<class OnPhase> void step(OnPhase onPhase) {
        ++index;
        while(posNum<(index+1)*to) {
            onPhase(std::clamp(int(((posNum-index*to)*phases)/to),0,phases-1));
            posNum+=from;
        }
    }
    template<class Emit> void push(float sample,Emit emit) {
        hist[size_t((index+1)%taps)]=sample;
        step([&](int phase) {
            const float* c=&coeff[size_t(phase)*taps];
            float v=0;
            for(int k=0;k<taps;k++) v+=hist[size_t((index-k+taps*2)%taps)]*c[k];
            emit(v);
        });
    }
};
// Stream keeps one whole 640-sample model block (at the capture rate) queued so every
// call returns exactly its input length.
inline size_t streamPrefill(int rate) {return size_t((int64_t(rate)*640+15999)/16000);}
constexpr size_t streamQueueSize=16384;
}
