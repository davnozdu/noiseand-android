#pragma once
#include <algorithm>
#include <cstddef>
#include <iterator>
namespace noise {
// Whose turn it is to speak, told by blocks of 40 ms. No sound, threads or models here: tests/check_turns.py runs the same code
// on recorded talks. Whoever begins to speak is let through; after 0.8 s of speech the voice is compared, then every 0.6 s
// by as much speech as there is. A pause, the owner's voice or somebody nearer to the microphone opens the gate again.
constexpr int voiceFirst=20,voiceStep=15,voiceRecent=30,voiceMost=80,voicePause=15;

// The answer of the companion about n blocks of speech: 1 a stranger, -1 the owner, 0 not clear.
// all: likeness of the whole of them, recent: of the last voiceRecent, both without what all voices have in common.
inline int verdict(int n,float all,float recent) {
    constexpr int at[]={20,30,40,60,80};
    constexpr float limit[]={.06f,.10f,.15f,.21f,.25f};
    size_t i=1;
    while(i+1<std::size(at) && n>at[i]) i++;
    float t=std::clamp(float(n-at[i-1])/(at[i]-at[i-1]),0.f,1.f);
    float bound=limit[i-1]+t*(limit[i]-limit[i-1]);
    if(n>voiceRecent && recent>=.22f) return -1;
    if(all<bound) return 1;
    return all>=bound+.06f?-1:0;
}

class Turns {
    float peak=0,level=0;
    int quiet=voicePause,since=0,loud=0,stale=0;
    unsigned turn=0;
    bool shut=false;
    void anew() {speech=0;since=0;shut=false;level=0;loud=0;turn++;}
public:
    // Blocks of speech in this turn, at most voiceMost.
    int speech=0;
    unsigned id() const {return turn;}
    bool closed() const {return shut;}
    enum Next {Skip,Keep,Compare,Fresh}; // Fresh: keep this block and drop those before it
    Next block(float rms) {
        peak=std::max(peak*.9945f,rms);
        if(shut && ++stale>75) shut=false; // nobody answers any more
        if(!(rms>std::max(40.f/32768,.04f*peak))) {
            if(++quiet==voicePause) anew();
            return Skip;
        }
        quiet=0;
        bool fresh=false;
        if(shut) {
            if(level>0 && rms>level*3.5f) loud++;
            else {loud=0;level=level>0?.95f*level+.05f*rms:rms;}
            if(loud>=3) {anew();fresh=true;}
        }
        speech=std::min(speech+1,voiceMost);since++;
        if(fresh) return Fresh;
        if(speech<voiceFirst || (since<voiceStep && speech!=voiceFirst)) return Keep;
        since=0;
        return Compare;
    }
    // about: id() when it was asked. An answer about an earlier turn says nothing.
    void answer(unsigned about,int said) {
        if(about!=turn) return;
        stale=0;
        if(said>0) shut=true;
        if(said<0) {shut=false;level=0;loud=0;}
    }
};
}
