// Copyright 2026 NoiseAnd contributors. SPDX-License-Identifier: Apache-2.0
#include "fmq_helper.hpp"
#include "engine.h"
#include <aidl/android/hardware/audio/effect/BnEffect.h>
#include <aidl/android/hardware/audio/effect/Descriptor.h>
#include <aidl/android/media/audio/common/AudioChannelLayout.h>
#include <aidl/android/media/audio/common/AudioUuid.h>
#include <android/log.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <unistd.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <memory>
#include <vector>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <chrono>
#include <unordered_set>

#define NI(...) __android_log_print(ANDROID_LOG_INFO,"NoiseAndAidl",__VA_ARGS__)
#define NE(...) __android_log_print(ANDROID_LOG_ERROR,"NoiseAndAidl",__VA_ARGS__)

namespace aidl::android::hardware::audio::effect {
using aidl::android::media::audio::common::AudioUuid;
using aidl::android::media::audio::common::AudioChannelLayout;
namespace {
// Replaces the Qualcomm NS entry, retaining its implementation UUID so apps
// requesting NoiseSuppressor do not add a second, independent suppressor.
const AudioUuid kUuid={0x1d97bb0b,0x9e2f,0x4403,0x9ae3,{0x58,0xc2,0x55,0x43,0x06,0xf8}};
const AudioUuid kType={0x58b4b260,0x8e06,0x11e0,0xaa8e,{0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
struct Model {
    const void* data=nullptr;
    size_t bytes=0;
    void* runtime=nullptr;
    Model() {
        const char* base=getenv("NOISEAND_TEST_DIR");
        // Override only exists for the standalone FMQ integration test process.
        std::string lib=base?std::string(base)+"/libonnxruntime.so":"/vendor/lib64/soundfx/libnoiseand_ort.so";
        std::string path=base?std::string(base)+"/fast_int8.onnx":"/vendor/lib64/soundfx/noiseand-model.onnx";
        runtime=dlopen(lib.c_str(),RTLD_NOW|RTLD_LOCAL);
        if(!runtime) throw std::runtime_error(dlerror());
        noise::initRuntime(runtime);
        int fd=open(path.c_str(),O_RDONLY|O_CLOEXEC);
        if(fd<0) throw std::runtime_error("Cannot open NoiseAnd model");
        struct stat st{};
        if(fstat(fd,&st)||st.st_size<100000){close(fd);throw std::runtime_error("Invalid model file");}
        bytes=size_t(st.st_size);data=mmap(nullptr,bytes,PROT_READ,MAP_PRIVATE,fd,0);close(fd);
        if(data==MAP_FAILED){data=nullptr;throw std::runtime_error("Cannot map model");}
    }
};
Model& model(){static Model m;return m;}
// Retain the stock AEC and any future vendor effects from the same library.
// The module stages the original binary under this distinct pathname before
// replacing the NS library. It never writes the vendor partition.
struct Stock {
    using Query=int(*)(const AudioUuid*,Descriptor*);
    using Create=int(*)(const AudioUuid*,std::shared_ptr<IEffect>*);
    using Destroy=int(*)(const std::shared_ptr<IEffect>&);
    Query query=nullptr;Create create=nullptr;Destroy destroy=nullptr;
    Stock() {
        const char* base=getenv("NOISEAND_TEST_DIR");
        std::string path=base?std::string(base)+"/stock_voiceprocessing.so":"/vendor/lib64/soundfx/libnoiseand_stock_voiceprocessing.so";
        void* lib=dlopen(path.c_str(),RTLD_NOW|RTLD_LOCAL);
        if(!lib){NE("Stock effect load failed: %s",dlerror());return;}
        query=(Query)dlsym(lib,"queryEffect");create=(Create)dlsym(lib,"createEffect");destroy=(Destroy)dlsym(lib,"destroyEffect");
    }
};
Stock& stock(){static Stock s;return s;}
std::mutex factoryMutex;
std::unordered_set<IEffect*> ownEffects;
int channels(const AudioChannelLayout& mask) {
    if(mask.getTag()==AudioChannelLayout::layoutMask)return __builtin_popcount(uint32_t(mask.get<AudioChannelLayout::layoutMask>()));
    if(mask.getTag()==AudioChannelLayout::indexMask)return __builtin_popcount(uint32_t(mask.get<AudioChannelLayout::indexMask>()));
    return 0;
}
Descriptor makeDescriptor() {
    Descriptor d;
    d.common.id.type=kType;d.common.id.uuid=kUuid;
    d.common.name="NoiseAnd Fast-DPDFNet";d.common.implementor="NoiseAnd / Ceva / fast-dpdfnet";
    d.common.flags.type=Flags::Type::PRE_PROC;
    d.common.flags.insert=Flags::Insert::LAST;
    d.common.flags.hwAcceleratorMode=Flags::HardwareAccelerator::NONE;
    d.common.flags.volume=Flags::Volume::NONE;
    d.common.flags.deviceIndication=true;
    d.common.flags.audioSourceIndication=true;
    d.common.flags.bypass=false;
    return d;
}
ndk::ScopedAStatus bad(){return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);}
ndk::ScopedAStatus illegal(){return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);}
class NoiseEffect final:public BnEffect {
    std::mutex lifecycle,mutex;
    std::atomic<bool> running{false};
    std::thread worker;
    State state=State::INIT;
    Parameter::Common common{};
    int sr=16000,ch=1;
    bool failed=false;
    std::unique_ptr<noise::Stream> stream;
    ally::FmqQueue<IEffect::Status> status;
    ally::FmqQueue<float> input,output;
    static constexpr uint32_t ready=(1u<<11)|1u,quit=1u<<31;
    static constexpr size_t capacity=65536;
    uint64_t processed=0;
    double procMs=0;
    bool valid(const Parameter::Common& p) {
        int c=channels(p.input.base.channelMask),o=channels(p.output.base.channelMask);
        int rate=p.input.base.sampleRate;
        return c>=1&&c<=8&&c==o&&rate>=8000&&rate<=96000&&rate==p.output.base.sampleRate;
    }
    void configure(const Parameter::Common& p) {
        bool changed=sr!=p.input.base.sampleRate||ch!=channels(p.input.base.channelMask);
        common=p;sr=p.input.base.sampleRate;ch=channels(p.input.base.channelMask);
        if(changed) {stream.reset();failed=false;if(state==State::PROCESSING)prepare();}
    }
    void prepare() {
        try {
            auto& m=model();stream=std::make_unique<noise::Stream>(m.data,m.bytes,sr,ch);failed=false;
            NI("START session=%d io=%d rate=%d channels=%d",common.session,common.ioHandle,sr,ch);
        }catch(const std::exception& e){stream.reset();failed=true;NE("Bypass: %s",e.what());}
    }
    void descriptors(OpenEffectReturn* result) {
        result->statusMQ=status.dup_descriptor();result->inputDataMQ=input.dup_descriptor();result->outputDataMQ=output.dup_descriptor();
    }
    void stopWorker(std::unique_lock<std::mutex>& lock) {
        if(running.exchange(false)) {
            status.wake(quit);
            auto old=std::move(worker);
            lock.unlock();if(old.joinable())old.join();lock.lock();
        }
    }
    void loop() {
        std::vector<float> raw(capacity),clean(capacity);
        while(running.load()) {
            std::unique_lock<std::mutex> lock(mutex);
            if(!running.load())break;
            size_t n=std::min(input.available_to_read(),output.available_to_write());n-=n%size_t(ch);
            if(!n) {lock.unlock();status.wait(ready|quit,0);continue;}
            if(!input.read(raw.data(),n))continue;
            auto t=std::chrono::steady_clock::now();
            const float* result=raw.data();
            if(state==State::PROCESSING&&stream&&!failed) {
                std::copy_n(raw.data(),n,clean.data());
                try {stream->process(clean.data(),n,4);result=clean.data();}
                catch(const std::exception& e){NE("Runtime bypass: %s",e.what());failed=true;stream.reset();}
            }
            IEffect::Status reply{};
            if(output.write(result,n)) {
                reply.status=0;reply.fmqConsumed=int32_t(n);reply.fmqProduced=int32_t(n);
            }else {reply.status=-1;reply.fmqConsumed=int32_t(n);reply.fmqProduced=0;}
            processed+=n;procMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
            status.write(&reply,1);status.wake(0x02);
        }
    }
public:
    ~NoiseEffect()override{close();}
    ndk::ScopedAStatus open(const Parameter::Common& p,const std::optional<Parameter::Specific>&,OpenEffectReturn* result)override {
        if(!result||!valid(p))return bad();
        std::lock_guard<std::mutex> life(lifecycle);std::lock_guard<std::mutex> lock(mutex);
        if(state!=State::INIT)return illegal();
        configure(p);
        if(!status.init(1,true)||!input.init(capacity,false)||!output.init(capacity,false)) {
            status.reset();input.reset();output.reset();return illegal();
        }
        descriptors(result);state=State::IDLE;running=true;
        worker=std::thread([this]{loop();});
        NI("OPEN session=%d io=%d rate=%d ch=%d",p.session,p.ioHandle,sr,ch);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus close()override {
        std::lock_guard<std::mutex> life(lifecycle);std::unique_lock<std::mutex> lock(mutex);
        stopWorker(lock);stream.reset();status.reset();input.reset();output.reset();state=State::INIT;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDescriptor(Descriptor* d)override{*d=makeDescriptor();return ndk::ScopedAStatus::ok();}
    ndk::ScopedAStatus getState(State* s)override{std::lock_guard<std::mutex> lock(mutex);*s=state;return ndk::ScopedAStatus::ok();}
    ndk::ScopedAStatus command(CommandId id)override {
        std::lock_guard<std::mutex> lock(mutex);
        if(state==State::INIT)return illegal();
        if(id==CommandId::START){if(state!=State::IDLE)return illegal();prepare();state=State::PROCESSING;processed=0;procMs=0;}
        else if(id==CommandId::STOP){state=State::IDLE;stream.reset();NI("STOP samples=%llu processing_ms=%.3f bypass=%d",(unsigned long long)processed,procMs,failed);}
        else if(id==CommandId::RESET){stream.reset();failed=false;if(state==State::PROCESSING)prepare();}
        else return bad();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setParameter(const Parameter& p)override {
        std::lock_guard<std::mutex> lock(mutex);
        if(p.getTag()==Parameter::common){auto c=p.get<Parameter::common>();if(!valid(c))return bad();configure(c);}
        else if(p.getTag()==Parameter::specific&&p.get<Parameter::specific>().getTag()!=Parameter::Specific::noiseSuppression)return bad();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getParameter(const Parameter::Id& id,Parameter* p)override {
        std::lock_guard<std::mutex> lock(mutex);
        if(id.getTag()==Parameter::Id::commonTag){p->set<Parameter::common>(common);return ndk::ScopedAStatus::ok();}
        if(id.getTag()!=Parameter::Id::noiseSuppressionTag)return bad();
        auto nsid=id.get<Parameter::Id::noiseSuppressionTag>();
        if(nsid.getTag()!=NoiseSuppression::Id::commonTag)return bad();
        NoiseSuppression ns;
        auto tag=nsid.get<NoiseSuppression::Id::commonTag>();
        if(tag==NoiseSuppression::level)ns.set<NoiseSuppression::level>(NoiseSuppression::Level::HIGH);
        else if(tag==NoiseSuppression::type)ns.set<NoiseSuppression::type>(NoiseSuppression::Type::SINGLE_CHANNEL);
        else return bad();
        Parameter::Specific specific;specific.set<Parameter::Specific::noiseSuppression>(ns);
        p->set<Parameter::specific>(specific);return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus reopen(OpenEffectReturn* out)override {
        std::lock_guard<std::mutex> lock(mutex);if(state==State::INIT)return illegal();descriptors(out);return ndk::ScopedAStatus::ok();
    }
};
}
}
using namespace aidl::android::hardware::audio::effect;
using aidl::android::media::audio::common::AudioUuid;
#define EXPORT extern "C" __attribute__((visibility("default")))
EXPORT binder_status_t queryEffect(const AudioUuid* uuid,Descriptor* out) {
    if(!uuid||!out)return STATUS_BAD_VALUE;
    if(*uuid!=kUuid){auto fn=stock().query;return fn?fn(uuid,out):STATUS_NAME_NOT_FOUND;}
    *out=makeDescriptor();return STATUS_OK;
}
EXPORT binder_status_t createEffect(const AudioUuid* uuid,std::shared_ptr<IEffect>* out) {
    if(!uuid||!out)return STATUS_BAD_VALUE;
    if(*uuid!=kUuid){auto fn=stock().create;return fn?fn(uuid,out):STATUS_NAME_NOT_FOUND;}
    try{
        auto effect=ndk::SharedRefBase::make<NoiseEffect>();
        {std::lock_guard<std::mutex> lock(factoryMutex);ownEffects.insert(effect.get());}
        *out=effect;return STATUS_OK;
    }
    catch(...){return STATUS_NO_MEMORY;}
}
EXPORT binder_status_t destroyEffect(const std::shared_ptr<IEffect>& effect) {
    if(!effect)return STATUS_BAD_VALUE;
    bool own=false;{std::lock_guard<std::mutex> lock(factoryMutex);own=ownEffects.erase(effect.get())!=0;}
    if(own){effect->close();return STATUS_OK;}
    auto fn=stock().destroy;return fn?fn(effect):STATUS_NAME_NOT_FOUND;
}
