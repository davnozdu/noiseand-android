// Standalone on-device AIDL/FMQ integration test; no audio-service modification.
#include "fmq_helper.hpp"
#include <aidl/android/hardware/audio/effect/IEffect.h>
#include <aidl/android/hardware/audio/effect/Descriptor.h>
#include <aidl/android/media/audio/common/PcmType.h>
#include <dlfcn.h>
#include <fstream>
#include <vector>
#include <memory>
#include <stdexcept>
#include <cstdio>
#include <thread>
#include <chrono>
#include <ctime>
using namespace aidl::android::hardware::audio::effect;
using namespace aidl::android::media::audio::common;
using Sync=aidl::android::hardware::common::fmq::SynchronizedReadWrite;
void check(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
int main(int argc,char** argv) {
    try {
        check(argc>=4,"Usage: noise-aidl-test effect.so input.f32 output.f32 [rate] [channels]");
        void* lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);if(!lib)throw std::runtime_error(dlerror());
        using Create=int(*)(const AudioUuid*,std::shared_ptr<IEffect>*);
        using Query=int(*)(const AudioUuid*,Descriptor*);
        auto create=(Create)dlsym(lib,"createEffect");auto query=(Query)dlsym(lib,"queryEffect");
        check(create&&query,"Missing effect factory exports");
        if(argc>6) {
            AudioUuid aec{0x0f8d0d2a,0x59e5,0x45fe,0xb6e4,{0x24,0x8c,0x8a,0x79,0x91,0x09}};
            Descriptor stock;check(query(&aec,&stock)==0,"Stock AEC query forwarding failed");
            std::shared_ptr<IEffect> instance;check(create(&aec,&instance)==0&&instance,"Stock AEC creation forwarding failed");
            bool qualcomm=false;
            for(int i=0;i<16;i++){Dl_info info{};void* fn=(*reinterpret_cast<void***>(instance.get()))[i];dladdr(fn,&info);fprintf(stderr,"vtable[%d]=%s\n",i,info.dli_sname?info.dli_sname:"?");
                if(info.dli_sname&&strstr(info.dli_sname,"qti"))qualcomm=true;}
            check(qualcomm,"Stock AEC create did not return the Qualcomm implementation");
            Descriptor actual;check(instance->getDescriptor(&actual).isOk(),"Stock AEC getDescriptor failed");
            // The Qualcomm implementation reports its identity through queryEffect();
            // getDescriptor() on a fresh instance is an empty default descriptor.
            fprintf(stderr,"Stock query: %s\nStock instance: %s\n",stock.toString().c_str(),actual.toString().c_str());
            check(stock.common.id.uuid==aec,"Stock AEC identity changed");
            using Destroy=int(*)(const std::shared_ptr<IEffect>&);
            auto destroy=(Destroy)dlsym(lib,"destroyEffect");check(destroy&&destroy(instance)==0,"Stock AEC destroy failed");
            fprintf(stderr,"Stock AEC forwarding: PASS\n");
        }
        AudioUuid uuid{0x1d97bb0b,0x9e2f,0x4403,0x9ae3,{0x58,0xc2,0x55,0x43,0x06,0xf8}};
        Descriptor desc;check(query(&uuid,&desc)==0,"queryEffect failed");
        check(desc.common.flags.type==Flags::Type::PRE_PROC,"Incorrect effect type");
        std::shared_ptr<IEffect> effect;check(create(&uuid,&effect)==0&&effect,"createEffect failed");
        int rate=argc>4?std::stoi(argv[4]):16000,ch=argc>5?std::stoi(argv[5]):1;
        Parameter::Common common;common.session=12345;common.ioHandle=23;
        common.input.base.sampleRate=common.output.base.sampleRate=rate;
        common.input.base.channelMask.set<AudioChannelLayout::indexMask>((1<<ch)-1);
        common.output.base.channelMask=common.input.base.channelMask;
        common.input.base.format.type=AudioFormatType::PCM;
        common.input.base.format.pcm=PcmType::FLOAT_32_BIT;
        common.output.base.format=common.input.base.format;
        common.input.frameCount=common.output.frameCount=rate/100;
        IEffect::OpenEffectReturn queues;
        check(effect->open(common,std::nullopt,&queues).isOk(),"Effect open failed");
        ::android::AidlMessageQueue<IEffect::Status,Sync> status(queues.statusMQ,false);
        ::android::AidlMessageQueue<float,Sync> in(queues.inputDataMQ,false),out(queues.outputDataMQ,false);
        check(status.isValid()&&in.isValid()&&out.isValid(),"Invalid FMQ descriptor");
        ::android::hardware::EventFlag* flag=nullptr;
        check(::android::hardware::EventFlag::createEventFlag(status.getEventFlagWord(),&flag)==0,"EventFlag failed");
        check(effect->command(CommandId::START).isOk(),"START failed");
        std::ifstream file(argv[2],std::ios::binary);
        std::vector<char> bytes{std::istreambuf_iterator<char>(file),{}};
        check(!bytes.empty()&&bytes.size()%(4*ch)==0,"Invalid input");
        std::vector<float> input(bytes.size()/4),output(input.size());memcpy(input.data(),bytes.data(),bytes.size());
        size_t pos=0,step=0;
        while(pos<input.size()) {
            size_t n=std::min(input.size()-pos,size_t(1+(step++*137)%1001)*ch);
            check(in.write(input.data()+pos,n),"FMQ input write failed");flag->wake(1u<<11);
            uint32_t events=0;
            check(flag->wait(0x02,&events,2000000000LL,true)==0,"FMQ response timeout");
            IEffect::Status reply;
            check(status.read(&reply,1),"FMQ status missing");
            check(reply.status==0&&reply.fmqConsumed==int(n)&&reply.fmqProduced==int(n),"Incorrect consumed/produced count");
            check(out.read(output.data()+pos,n),"FMQ output missing");pos+=n;
        }
        std::ofstream result(argv[3],std::ios::binary);result.write((const char*)output.data(),output.size()*4);
        check(bool(result),"Output write failed");
        check(effect->command(CommandId::STOP).isOk(),"STOP failed");
        auto idle=clock();std::this_thread::sleep_for(std::chrono::seconds(2));
        double idleMs=double(clock()-idle)/CLOCKS_PER_SEC*1000;
        check(idleMs<50,"Worker consuming CPU while idle");
        check(effect->close().isOk(),"close failed");
        ::android::hardware::EventFlag::deleteEventFlag(&flag);
        printf("{\"fmq\":\"pass\",\"samples\":%zu,\"rate\":%d,\"channels\":%d,\"idle_cpu_ms_per_2s\":%.3f}\n",input.size(),rate,ch,idleMs);
        return 0;
    }catch(const std::exception& e){fprintf(stderr,"FMQ test: %s\n",e.what());return 1;}
}
