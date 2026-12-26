// A call in simulated time: the microphone gives 40 ms at a time, late by a random amount; the line holds
// four blocks of 20 ms. Compares how late the voice is, and how often the line runs dry, with and without Surplus.
#include "surplus.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
struct Result {double early,late;long dry,gaps,trimmed;};
Result call(bool on,double jitter,double hitch,unsigned seed) {
    std::mt19937 rng(seed);std::uniform_real_distribution<double> u(0,1);
    std::deque<double> q;           // capture time of each queued 20 ms block
    noise::Surplus s(320);long dry=0,gaps=0;int made=0;double now=0,lineEmpty=0,early=0,late=0;int ne=0,nl=0;
    double next=40+u(rng)*jitter;
    auto feed=[&](double until){while(next<=until){q.push_back(made*40.);q.push_back(made*40.+20);++made;next=(made+1)*40+u(rng)*jitter+(u(rng)<.0005?hitch:0);}};
    while(q.size()<4){now=next;feed(now);}
    const double end=600000;
    while(now<end) {
        now=std::max(now,lineEmpty-80);  // write blocks until one of four buffers is free
        feed(now);
        if(q.empty()) {double t=std::min(now+30,next);now=t;feed(now);}
        double born=-1;
        if(q.empty()) {++dry;s.dry();} else {
            born=q.front();q.pop_front();
            bool quiet=now<480||std::fmod(now,3000)>2300;
            if(on&&s.skip(q.size()*320,quiet)) continue;
        }
        if(lineEmpty>0&&now>lineEmpty) ++gaps;
        lineEmpty=std::max(lineEmpty,now)+20;
        if(born>=0){double d=lineEmpty-20-born;if(now<5000){early+=d;++ne;}else{late+=d;++nl;}}
    }
    return {early/ne,late/nl,dry,gaps,s.trimmed};
}
int main() {
    int bad=0;
    for(double jitter:{3.,12.,25.}) for(double hitch:{0.,120.}) for(unsigned seed:{1u,2u}) {
        auto a=call(false,jitter,hitch,seed),b=call(true,jitter,hitch,seed);
        printf("jitter %2.0f hitch %3.0f | before: %3.0f ms, dry %ld, gaps %ld | now: %3.0f ms, dry %ld, gaps %ld, trimmed %ld\n",jitter,hitch,a.late,a.dry,a.gaps,b.late,b.dry,b.gaps,b.trimmed);
        if(b.late>a.late+1||b.gaps>a.gaps+3) ++bad;
    }
    return bad;
}
