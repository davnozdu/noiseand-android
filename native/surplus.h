#pragma once
#include <algorithm>
#include <cstddef>
namespace noise {
// Silence put in when a call begins, or after a hitch, would delay the voice until its end.
// What the queue never went below for a while is not needed: one block of it is left out in
// a pause of speech. If the queue then runs dry, more is kept from there on.
class Surplus {
    static constexpr int first=25,usual=100;  // blocks of 20 ms watched before each step
    size_t block,keep,low=size_t(-1);
    int seen=0,settled=0;
    bool cut=false;
public:
    long trimmed=0;
    explicit Surplus(size_t b):block(b),keep(b){}
    void dry() {
        if(cut) keep=std::min(keep+block,4*block);
        cut=false;low=size_t(-1);seen=0;
    }
    // left: what the queue holds after this block was taken. True: leave this block out.
    bool skip(size_t left,bool quiet) {
        low=std::min(low,left);++seen;++settled;
        if(seen<(settled<500?first:usual)) return false;
        if(low<keep+block) {low=size_t(-1);seen=0;return false;}
        if(!quiet) return false;
        low=size_t(-1);seen=0;cut=true;++trimmed;
        return true;
    }
};
}
