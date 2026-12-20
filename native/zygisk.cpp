#include <sys/types.h>
#include "third_party/zygisk.hpp"
#include "engine.h"
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <memory>
#include <cstring>
#include <chrono>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,"NoiseAnd",__VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR,"NoiseAnd",__VA_ARGS__)
namespace {
const void* model=nullptr;
size_t modelSize=0;
jfieldID handle=nullptr,formatField=nullptr;
jmethodID getSampleRateMid=nullptr,getChannelCountMid=nullptr,getFormatMid=nullptr,getSourceMid=nullptr;
static int intFieldOrGetter(JNIEnv* env,jobject obj,jfieldID field,jmethodID getter) {
    if(getter) return env->CallIntMethod(obj,getter);
    return field?env->GetIntField(obj,field):0;
}
struct State {
    std::mutex mutex;
    std::unique_ptr<noise::Stream> stream;
    std::vector<float> scratch;
    bool failed=false;
    uint64_t samples=0;
    double processingMs=0;
};
std::mutex statesMutex;
std::unordered_map<jlong,std::shared_ptr<State>> states;
using ArrayRead=jint(*)(JNIEnv*,jobject,jarray,jint,jint,jboolean);
using DirectRead=jint(*)(JNIEnv*,jobject,jobject,jint,jboolean);
ArrayRead readByte=nullptr,readShort=nullptr,readFloat=nullptr;
DirectRead readDirect=nullptr;
jint (*startOrig)(JNIEnv*,jobject,jint,jint)=nullptr;
void (*stopOrig)(JNIEnv*,jobject)=nullptr;
void (*releaseOrig)(JNIEnv*,jobject)=nullptr;

std::shared_ptr<State> stateFor(JNIEnv* env,jobject obj) {
    if(!model || env->ExceptionCheck()) return {};
    jlong id=env->GetLongField(obj,handle);
    if(!id) return {};
    std::lock_guard<std::mutex> guard(statesMutex);
    auto it=states.find(id);if(it!=states.end()) return it->second;
    if(states.size()>=8) return {};
    auto state=std::make_shared<State>();
    int rate=intFieldOrGetter(env,obj,nullptr,getSampleRateMid),ch=intFieldOrGetter(env,obj,nullptr,getChannelCountMid);
    int fmt=intFieldOrGetter(env,obj,formatField,getFormatMid);
    int source=intFieldOrGetter(env,obj,nullptr,getSourceMid);
    bool mic=source==0||source==1||source==5||source==6||source==7||source==9||source==10;
    if(!mic||(fmt!=2&&fmt!=3&&fmt!=4)||rate<8000||rate>96000||ch<1||ch>8) {
        state->failed=true;LOGI("Bypass unsupported rate=%d channels=%d format=%d",rate,ch,fmt);
    } else try {
        state->stream=std::make_unique<noise::Stream>(model,modelSize,rate,ch);
        state->scratch.reserve(size_t(rate)*ch/5);
        LOGI("Capture ready pid=%d rate=%d channels=%d format=%d",getpid(),rate,ch,fmt);
    } catch(const std::exception& e){state->failed=true;LOGE("Engine bypass: %s",e.what());}
    states.emplace(id,state);return state;
}
void forget(JNIEnv* env,jobject obj) {
    jlong id=env->GetLongField(obj,handle);
    std::lock_guard<std::mutex> guard(statesMutex);
    auto it=states.find(id);
    if(it!=states.end()) {
        auto s=it->second;
        std::lock_guard<std::mutex> stateGuard(s->mutex);
        LOGI("Capture finished samples=%llu processing_ms=%.2f bypass=%d",(unsigned long long)s->samples,s->processingMs,s->failed);
        states.erase(it);
    }
}
bool run(State& state,void* pcm,size_t bytes,int fmt) {
    if(state.failed||!state.stream) return false;
    int size=fmt==4?4:fmt==2?2:1;
    if(bytes%size) return false;
    int internalFmt=fmt==2?1:fmt==3?2:4;
    try {
        auto t=std::chrono::steady_clock::now();
        state.stream->process(pcm,bytes/size,internalFmt);
        state.processingMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
        state.samples+=bytes/size;
        return true;
    } catch(const std::exception& e) {
        state.failed=true;LOGE("Capture bypass after error: %s",e.what());return false;
    }
}
template<int Unit> jint arrayHook(ArrayRead orig,JNIEnv* env,jobject obj,jarray data,jint off,jint len,jboolean blocking) {
    jint n=orig(env,obj,data,off,len,blocking);
    if(n<=0||env->ExceptionCheck()) return n;
    auto state=stateFor(env,obj);if(!state) return n;
    std::lock_guard<std::mutex> guard(state->mutex);
    if(state->failed) return n;
    size_t bytes=size_t(n)*Unit;
    try {state->scratch.resize((bytes+3)/4);}catch(...){state->failed=true;return n;}
    void* pcm=state->scratch.data();
    if constexpr(Unit==1) env->GetByteArrayRegion(static_cast<jbyteArray>(data),off,n,static_cast<jbyte*>(pcm));
    if constexpr(Unit==2) env->GetShortArrayRegion(static_cast<jshortArray>(data),off,n,static_cast<jshort*>(pcm));
    if constexpr(Unit==4) env->GetFloatArrayRegion(static_cast<jfloatArray>(data),off,n,static_cast<jfloat*>(pcm));
    if(env->ExceptionCheck()) return n;
    int fmt=intFieldOrGetter(env,obj,formatField,getFormatMid);
    if(run(*state,pcm,bytes,fmt)) {
        if constexpr(Unit==1) env->SetByteArrayRegion(static_cast<jbyteArray>(data),off,n,static_cast<jbyte*>(pcm));
        if constexpr(Unit==2) env->SetShortArrayRegion(static_cast<jshortArray>(data),off,n,static_cast<jshort*>(pcm));
        if constexpr(Unit==4) env->SetFloatArrayRegion(static_cast<jfloatArray>(data),off,n,static_cast<jfloat*>(pcm));
    }
    return n;
}
jint byteHook(JNIEnv* e,jobject o,jarray a,jint off,jint n,jboolean b){return arrayHook<1>(readByte,e,o,a,off,n,b);}
jint shortHook(JNIEnv* e,jobject o,jarray a,jint off,jint n,jboolean b){return arrayHook<2>(readShort,e,o,a,off,n,b);}
jint floatHook(JNIEnv* e,jobject o,jarray a,jint off,jint n,jboolean b){return arrayHook<4>(readFloat,e,o,a,off,n,b);}
jint directHook(JNIEnv* e,jobject o,jobject data,jint len,jboolean b) {
    jint n=readDirect(e,o,data,len,b);
    if(n<=0||e->ExceptionCheck()) return n;
    void* address=e->GetDirectBufferAddress(data);if(!address) return n;
    auto state=stateFor(e,o);if(!state) return n;
    std::lock_guard<std::mutex> guard(state->mutex);
    if(state->failed) return n;
    try {state->scratch.resize((size_t(n)+3)/4);}catch(...){state->failed=true;return n;}
    memcpy(state->scratch.data(),address,n);
    if(run(*state,state->scratch.data(),n,intFieldOrGetter(e,o,formatField,getFormatMid))) memcpy(address,state->scratch.data(),n);
    return n;
}
jint startHook(JNIEnv* e,jobject o,jint a,jint b) {
    forget(e,o);stateFor(e,o);
    return startOrig(e,o,a,b);
}
void stopHook(JNIEnv* e,jobject o){stopOrig(e,o);forget(e,o);}
void releaseHook(JNIEnv* e,jobject o){forget(e,o);releaseOrig(e,o);}

class NoiseModule:public zygisk::ModuleBase {
    zygisk::Api* api=nullptr;JNIEnv* env=nullptr;
public:
    void onLoad(zygisk::Api* a,JNIEnv* e)override{api=a;env=e;}
    void preServerSpecialize(zygisk::ServerSpecializeArgs*)override{api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);}
    void preAppSpecialize(zygisk::AppSpecializeArgs* args)override {
        // PROCESS_ON_DENYLIST here means KernelSU hides module mounts from this uid
        // (kernel_umount is on by default for every app). It says nothing about Zygisk
        // injection, and this module never relies on mounts, so it is not a reason to skip.
        if(args->uid<10000) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        int dir=api->getModuleDir();
        if(dir<0) {api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;}
        int libfd=openat(dir,"lib/libonnxruntime.so",O_RDONLY|O_CLOEXEC);
        int fd=openat(dir,"models/active.onnx",O_RDONLY|O_CLOEXEC);close(dir);
        if(libfd<0||fd<0) {
            LOGE("Cannot open runtime/model errno=%d",errno);
            if(libfd>=0)close(libfd);if(fd>=0)close(fd);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        android_dlextinfo info{};info.flags=ANDROID_DLEXT_USE_LIBRARY_FD;info.library_fd=libfd;
        void* lib=android_dlopen_ext("libnoiseand_ort.so",RTLD_NOW|RTLD_LOCAL,&info);close(libfd);
        struct stat st{};
        if(!lib||fstat(fd,&st)||st.st_size<100000) {
            LOGE("Runtime load failed: %s",dlerror());close(fd);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        modelSize=size_t(st.st_size);model=mmap(nullptr,modelSize,PROT_READ,MAP_PRIVATE,fd,0);close(fd);
        if(model==MAP_FAILED) {model=nullptr;api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;}
        try{noise::initRuntime(lib);}catch(const std::exception& e) {
            LOGE("Runtime init failed: %s",e.what());api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        jclass cls=env->FindClass("android/media/AudioRecord");
        if(cls) {
            // Public getters are stable across framework versions; private fields get renamed
            // (mChannelCount does not exist on Android 17).
            getSampleRateMid=env->GetMethodID(cls,"getSampleRate","()I");
            getChannelCountMid=env->GetMethodID(cls,"getChannelCount","()I");
            getSourceMid=env->GetMethodID(cls,"getAudioSource","()I");
            // Android 17 changed getFormat() to return an AudioFormat object; read the
            // encoding from the private field when the old int getter is gone.
            getFormatMid=env->GetMethodID(cls,"getFormat","()I");
            if(!getFormatMid) {
                env->ExceptionClear();
                formatField=env->GetFieldID(cls,"mAudioFormat","I");
            }
            handle=env->GetFieldID(cls,"mNativeAudioRecordHandle","J");
            env->DeleteLocalRef(cls);
        } else {LOGE("FindClass AudioRecord failed");}
        if(env->ExceptionCheck()) env->ExceptionClear();
        if(!handle||!getSampleRateMid||!getChannelCountMid||!(getFormatMid||formatField)||!getSourceMid) {
            LOGE("Unsupported AudioRecord API rate=%d ch=%d fmt=%d src=%d h=%d",!!getSampleRateMid,!!getChannelCountMid,!!(getFormatMid||formatField),!!getSourceMid,!!handle);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        JNINativeMethod methods[]={
            {const_cast<char*>("native_read_in_byte_array"),const_cast<char*>("([BIIZ)I"),(void*)byteHook},
            {const_cast<char*>("native_read_in_short_array"),const_cast<char*>("([SIIZ)I"),(void*)shortHook},
            {const_cast<char*>("native_read_in_float_array"),const_cast<char*>("([FIIZ)I"),(void*)floatHook},
            {const_cast<char*>("native_read_in_direct_buffer"),const_cast<char*>("(Ljava/lang/Object;IZ)I"),(void*)directHook},
            {const_cast<char*>("native_start"),const_cast<char*>("(II)I"),(void*)startHook},
            {const_cast<char*>("native_stop"),const_cast<char*>("()V"),(void*)stopHook},
            {const_cast<char*>("native_release"),const_cast<char*>("()V"),(void*)releaseHook},
        };
        api->hookJniNativeMethods(env,"android/media/AudioRecord",methods,7);
        readByte=(ArrayRead)methods[0].fnPtr;readShort=(ArrayRead)methods[1].fnPtr;readFloat=(ArrayRead)methods[2].fnPtr;
        readDirect=(DirectRead)methods[3].fnPtr;startOrig=(decltype(startOrig))methods[4].fnPtr;
        stopOrig=(decltype(stopOrig))methods[5].fnPtr;releaseOrig=(decltype(releaseOrig))methods[6].fnPtr;
        LOGI("Hooks installed pid=%d byte=%d short=%d float=%d direct=%d",getpid(),!!readByte,!!readShort,!!readFloat,!!readDirect);
    }
};
}
REGISTER_ZYGISK_MODULE(NoiseModule)
