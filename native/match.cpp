#include "match.h"
#include "common_voice.h"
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
#include <cstdlib>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <android/log.h>

namespace noise {
namespace {
using Clock=std::chrono::steady_clock;
long long now(){return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();}
struct Request {VoiceVector all,recent; unsigned id,blocks;};
struct Reply {unsigned id; int said;};

float likeness(const VoiceVector& voice,const VoiceVector& owner) {
    float score=0,norm=0,ref=0,length=0;
    for(size_t i=0;i<owner.size();i++) {
        float v=voice[i]-commonVoice[i],o=owner[i]-commonVoice[i];
        score+=o*v;norm+=v*v;ref+=o*o;length+=voice[i]*voice[i];
    }
    return std::abs(length-1)<.01f && norm>1e-4f && ref>1e-4f?score/std::sqrt(norm*ref):NAN;
}
// The companion compares only fixed-size vectors. No filenames or PCM come from apps.
int judge(const Request& req) {
    if(access("/data/adb/noise-call/global.enabled",F_OK)!=0) return -1;
    int fd=open("/data/adb/noise-call/profile.bin",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0) return -1;
    VoiceVector owner;
    ssize_t n=read(fd,owner.data(),sizeof(owner));close(fd);
    if(n!=sizeof(owner)) return -1;
    float ref=0;
    // Voice.java uses DataOutputStream.writeFloat (big-endian).
    for(auto& f:owner) {
        uint32_t bits;
        memcpy(&bits,&f,sizeof(bits));
        bits=ntohl(bits);
        memcpy(&f,&bits,sizeof(f));
        ref+=f*f;
    }
    if(!(std::abs(ref-1)<.01f) || req.blocks<unsigned(voiceFirst) || req.blocks>unsigned(voiceMost)) return -1;
    float all=likeness(req.all,owner),recent=likeness(req.recent,owner);
    return std::isfinite(all) && std::isfinite(recent)?verdict(req.blocks,all,recent):-1;
}

struct Client {Request req{}; size_t used=0; long long last=0;};
// Every app process holds a socket, and each answer tells a little about the stored profile.
// A capture asks every 600 ms of speech; refuse faster callers per socket, and cap the total
// rate across sockets so many processes cannot pool their queries.
constexpr long long clientInterval=450, globalInterval=150;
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
                    Reply reply{c.req.id,judge(c.req)};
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
int query(int fd,Request& req) {
    req.id=++sequence;
    if(send(fd,&req,sizeof(req),MSG_DONTWAIT|MSG_NOSIGNAL)!=sizeof(req)) return 0;
    pollfd p{fd,POLLIN,0};
    for(int tries=0;tries<2 && poll(&p,1,80)>0;tries++) {
        Reply r{};
        if(recv(fd,&r,sizeof(r),MSG_DONTWAIT)!=sizeof(r)) return 0;
        if(r.id==req.id) return r.said;
    }
    return 0;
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
    // Written by the comparing thread before done, read by the capture after it.
    std::atomic<bool> done{false};
    unsigned turn=0;
    int said=0;
    std::atomic<int> asked{0},strangers{0};
    Work(int f,const char* e,const void* w,size_t b):fd(f),enabled(e),weights(w),bytes(b){}
};
VoiceGate::VoiceGate(int socket,const char* enabled,const void* model,size_t bytes)
    :work(std::make_shared<Work>(socket,enabled,model,bytes)),wishes(getenv("NOISEAND_GATE")!=nullptr){}
VoiceGate::~VoiceGate() {
    __android_log_print(ANDROID_LOG_INFO,"NoiseAnd","Voice gate asked=%d strangers=%d lowered_ms=%ld of=%ld",work->asked.load(),work->strangers.load(),muted*40,blocks*40);
}
void VoiceGate::process(float* block) noexcept {
    auto& w=*work;
    if(wishes) if(const char* wish=getenv("NOISEAND_GATE")) mode=wish[0];
    if(__atomic_load_n(w.enabled,__ATOMIC_RELAXED)!='1' || mode=='o') {
        if(turns.speech||turns.closed()) turns=Turns();
        gain=1;return;
    }
    if(w.done.load(std::memory_order_acquire)) {
        turns.answer(w.turn,w.said);
        w.done.store(false,std::memory_order_relaxed);
        w.busy.store(false,std::memory_order_release);
    }
    float power=0;
    for(int i=0;i<640;i++) power+=block[i]*block[i];
    auto what=turns.block(std::sqrt(power/640));
    if(what!=Turns::Skip) {
        for(int i=0;i<640;i++) history[next*640+i]=short(std::clamp(block[i],-1.f,.99996f)*32768);
        next=(next+1)%voiceMost;
    }
    if(what==Turns::Compare && !w.busy.exchange(true,std::memory_order_acquire)) {
        try {
            const int n=turns.speech;
            std::vector<short> pcm(n*640);
            for(int i=0;i<n;i++) std::copy_n(history.begin()+(next-n+i+voiceMost)%voiceMost*640,640,pcm.begin()+i*640);
            std::thread([job=work,pcm=std::move(pcm),n,turn=turns.id()]{
                int said=0;
                try {
                    std::lock_guard<std::mutex> lock(inference);
                    if(__atomic_load_n(job->enabled,__ATOMIC_RELAXED)=='1') {
                        Request req{};
                        req.blocks=n;
                        req.all=identify(job->weights,job->bytes,pcm.data(),pcm.size());
                        req.recent=n>voiceRecent?identify(job->weights,job->bytes,pcm.data()+(n-voiceRecent)*640,voiceRecent*640):req.all;
                        said=query(job->fd,req);
                    }
                } catch(const std::exception& e) {__android_log_print(ANDROID_LOG_ERROR,"NoiseAnd","Voice model: %s",e.what());said=-1;}
                job->turn=turn;job->said=said;
                job->asked++;if(said>0) job->strangers++;
                job->done.store(true,std::memory_order_release);
            }).detach();
        } catch(...) {w.busy=false;}
    }
    float target=!turns.closed()?1.f:mode=='f'?0.f:.32f;
    float step=(target-gain)/640;
    for(int i=0;i<640;i++) block[i]*=(gain+=step);
    gain=target;
    blocks++;muted+=turns.closed();
}
}
