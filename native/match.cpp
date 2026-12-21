#include "match.h"
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <android/log.h>

namespace noise {
namespace {
using Clock=std::chrono::steady_clock;
long long now(){return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();}
struct Request {VoiceVector voice; unsigned id;};
struct Reply {unsigned id,attenuate;};

// The companion compares only fixed-size vectors. No filenames or PCM come from apps.
bool different(const VoiceVector& voice) {
    if(access("/data/adb/noise-call/global.enabled",F_OK)!=0) return false;
    int fd=open("/data/adb/noise-call/profile.bin",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0) return false;
    VoiceVector owner;
    ssize_t n=read(fd,owner.data(),sizeof(owner));close(fd);
    if(n!=sizeof(owner)) return false;
    // Voice.java uses DataOutputStream.writeFloat (big-endian).
    for(auto& f:owner) {
        uint32_t bits;
        memcpy(&bits,&f,sizeof(bits));
        bits=ntohl(bits);
        memcpy(&f,&bits,sizeof(f));
    }
    float score=0,norm=0,ref=0;
    for(size_t i=0;i<owner.size();i++) {
        score+=owner[i]*voice[i];norm+=voice[i]*voice[i];ref+=owner[i]*owner[i];
    }
    return std::abs(norm-1)<.01f && std::abs(ref-1)<.01f && score<.16f;
}

struct Client {Request req{}; size_t used=0; long long last=0;};
// Every app process holds a socket, so each answer is one bit about the stored profile.
// A capture asks every ~800 ms; refuse faster callers per socket, and cap the total
// rate across sockets so many processes cannot pool their queries.
constexpr long long clientInterval=600, globalInterval=150;
void serve(int poller) {
    std::unordered_map<int,Client> clients;
    long long lastAnswer=0;
    epoll_event events[16];
    for(;;) {
        int n=epoll_wait(poller,events,16,-1);
        if(n<0) {if(errno==EINTR) continue;return;}
        for(int i=0;i<n;i++) {
            int fd=events[i].data.fd;
            auto& c=clients[fd];
            auto count=recv(fd,reinterpret_cast<char*>(&c.req)+c.used,sizeof(Request)-c.used,MSG_DONTWAIT);
            if(count<0 && (errno==EINTR||errno==EAGAIN)) continue;
            if(count>0) {
                c.used+=count;
                if(c.used<sizeof(Request)) continue;
                c.used=0;
                long long t=now();
                if(t-c.last>=clientInterval && t-lastAnswer>=globalInterval) {
                    c.last=lastAnswer=t;
                    Reply reply{c.req.id,different(c.req.voice)?1u:0u};
                    if(send(fd,&reply,sizeof(reply),MSG_DONTWAIT|MSG_NOSIGNAL)==sizeof(reply)) continue;
                } else {
                    Reply reply{c.req.id,0};
                    if(send(fd,&reply,sizeof(reply),MSG_DONTWAIT|MSG_NOSIGNAL)==sizeof(reply)) continue;
                }
            }
            epoll_ctl(poller,EPOLL_CTL_DEL,fd,nullptr);
            clients.erase(fd);close(fd);
        }
    }
}
std::mutex inference;
unsigned sequence=0;
bool query(int fd,const VoiceVector& v) {
    Request req{v,++sequence};
    if(send(fd,&req,sizeof(req),MSG_DONTWAIT|MSG_NOSIGNAL)!=sizeof(req)) return false;
    pollfd p{fd,POLLIN,0};
    for(int tries=0;tries<2 && poll(&p,1,80)>0;tries++) {
        Reply r{};
        if(recv(fd,&r,sizeof(r),MSG_DONTWAIT)!=sizeof(r)) return false;
        if(r.id==req.id) return r.attenuate==1;
    }
    return false;
}
}

// One sleeping epoll thread for the companion, independent of app count.
void acceptMatcher(int socket) {
    static int poller=[](){
        int p=epoll_create1(EPOLL_CLOEXEC);
        if(p>=0) {
            try {std::thread(serve,p).detach();}
            catch(...){close(p);return -1;}
        }
        return p;
    }();
    if(poller<0) return;
    int fd=fcntl(socket,F_DUPFD_CLOEXEC,3);
    if(fd<0) return;
    epoll_event ev{};ev.events=EPOLLIN|EPOLLRDHUP;ev.data.fd=fd;
    if(epoll_ctl(poller,EPOLL_CTL_ADD,fd,&ev)) close(fd);
}

struct VoiceGate::Work {
    int fd;
    const char* enabled;
    const void* weights;
    size_t bytes;
    std::atomic<bool> busy{false};
    std::atomic<long long> until{0};
    Work(int f,const char* e,const void* w,size_t b):fd(f),enabled(e),weights(w),bytes(b){}
};
VoiceGate::VoiceGate(int socket,const char* enabled,const void* model,size_t bytes)
    :work(std::make_shared<Work>(socket,enabled,model,bytes)){}
void VoiceGate::process(float* block) noexcept {
    auto& w=*work;
    if(__atomic_load_n(w.enabled,__ATOMIC_RELAXED)!='1') {
        used=0;gain=1;w.until=0;return;
    }
    for(int i=0;i<640;i++) history[used++]=short(std::clamp(block[i],-1.f,.99996f)*32768);
    if(used==history.size()) {
        double power=0;
        for(auto s:history) power+=double(s)*s;
        if(power>history.size()*80.*80 && !w.busy.exchange(true)) {
            try {
                std::thread([job=work,pcm=history]{
                    try {
                        std::unique_lock<std::mutex> lock(inference,std::try_to_lock);
                        if(lock && __atomic_load_n(job->enabled,__ATOMIC_RELAXED)=='1') {
                            auto vector=identify(job->weights,job->bytes,pcm.data(),pcm.size());
                            job->until=query(job->fd,vector)?now()+950:0;
                        }
                    } catch(const std::exception& e) {__android_log_print(ANDROID_LOG_ERROR,"NoiseAnd","Voice model: %s",e.what());job->until=0;}
                    job->busy=false;
                }).detach();
            } catch(...) {w.busy=false;}
        }
        used=history.size()/2;
        std::copy(history.begin()+used,history.end(),history.begin());
    }
    float target=now()<w.until.load()?.32f:1.f;
    float step=(target-gain)/640;
    for(int i=0;i<640;i++) block[i]*=(gain+=step);
    gain=target;
}
}
