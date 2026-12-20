// Long-capture regression for Stream's fixed-delay queue. Replays the exact sample
// scheduling of Stream::Impl (Resampler::step, 640-sample model blocks, one pop per
// input sample before its push) without running the model, and checks that the queue
// neither underflows nor overflows. The old floating phase accumulator underflowed
// after 2.1 h at 96 kHz, 3.2 h at 44.1 kHz and 3.6 h at 48 kHz.
//
// Usage: noise-resampler-test [hours=6]
#include "resampler.h"
#include <cstdio>
#include <cstdlib>

int main(int argc,char** argv) {
    double hours=argc>1?atof(argv[1]):6;
    int failures=0;
    for(int rate:{8000,11025,16000,22050,44100,48000,96000}) {
        noise::Resampler down(rate,16000),up(16000,rate);
        int64_t count=int64_t(noise::streamPrefill(rate)),lo=count,hi=count,fill=0;
        int64_t total=int64_t(hours*3600*rate);
        bool ok=true;
        for(int64_t i=0;i<total&&ok;i++) {
            if(--count<0) {printf("rate=%d UNDERFLOW after %.3f h\n",rate,i/double(rate)/3600);ok=false;break;}
            lo=std::min(lo,count);
            auto block=[&] {
                if(++fill<640) return;
                fill=0;
                for(int k=0;k<640;k++) {
                    if(rate==16000) ++count;else up.step([&](int){++count;});
                }
            };
            if(rate==16000) block();else down.step([&](int){block();});
            hi=std::max(hi,count);
            if(count>int64_t(noise::streamQueueSize)) {printf("rate=%d OVERFLOW after %.3f h\n",rate,i/double(rate)/3600);ok=false;}
        }
        if(ok) printf("rate=%d ok %.1f h queue min=%lld max=%lld\n",rate,hours,(long long)lo,(long long)hi);
        failures+=!ok;
    }
    return failures?1:0;
}
