#pragma once
#ifdef __ANDROID__
#include <sched.h>
#include <unistd.h>
#include <fstream>
#include <string>
namespace noise {
// The model works for a few milliseconds at a time, too short for the scheduler to raise the
// clock by itself. While it does, the thread stands on the fastest cores; afterwards it gets
// its own cores back. Where that is not allowed, everything goes on as before.
class Fast {
    cpu_set_t before;
    bool moved=false;
    static cpu_set_t find() {
        cpu_set_t all;CPU_ZERO(&all);
        long best=0;bool slower=false;
        for(int i=0;i<CPU_SETSIZE&&i<sysconf(_SC_NPROCESSORS_CONF);i++) {
            long f=0;
            std::ifstream("/sys/devices/system/cpu/cpu"+std::to_string(i)+"/cpufreq/cpuinfo_max_freq")>>f;
            if(f<=0) continue;
            if(best&&f!=best) slower=true;
            if(f>best) {best=f;CPU_ZERO(&all);}
            if(f==best) CPU_SET(i,&all);
        }
        if(!slower) CPU_ZERO(&all);
        return all;
    }
public:
    Fast() {
        static const cpu_set_t fast=find();
        if(CPU_COUNT(&fast)==0||sched_getaffinity(0,sizeof(before),&before)) return;
        cpu_set_t want;CPU_AND(&want,&fast,&before);
        moved=CPU_COUNT(&want)&&!CPU_EQUAL(&want,&before)&&!sched_setaffinity(0,sizeof(want),&want);
    }
    ~Fast() {if(moved) sched_setaffinity(0,sizeof(before),&before);}
    Fast(const Fast&)=delete;
    Fast& operator=(const Fast&)=delete;
};
}
#else
namespace noise {struct Fast {Fast(){}};}
#endif
