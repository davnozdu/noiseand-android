#include <sys/types.h>
#include "third_party/zygisk.hpp"
#include "engine.h"
#include "match.h"
#include "boost.h"
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include <memory>
#include <cstring>
#include <chrono>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,"NoiseAnd",__VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR,"NoiseAnd",__VA_ARGS__)
namespace {
// Mapped in preAppSpecialize (lazy, shared page cache). ONNX Runtime itself is only
// loaded, and the session only built, the first time this process starts a capture.
const void* modelData=nullptr;
size_t modelSize=0;
int matcher=-1;
const void* speakerData=nullptr;
size_t speakerSize=0;
const char* globalMode=nullptr;
void setupPersonal(zygisk::Api* api,int dir) {
    int control=openat(dir,"models/global.mode",O_RDONLY|O_CLOEXEC);
    if(control<0) return;
    struct stat st{};
    bool valid=!fstat(control,&st) && st.st_size>=1;
    auto mode=valid?mmap(nullptr,1,PROT_READ,MAP_SHARED,control,0):MAP_FAILED;
    close(control);
    if(mode==MAP_FAILED) return;
    int fd=openat(dir,"call/speaker.onnx",O_RDONLY|O_CLOEXEC);
    if(fd>=0) {
        if(!fstat(fd,&st) && st.st_size>100000) {
            void* ptr=mmap(nullptr,st.st_size,PROT_READ,MAP_PRIVATE,fd,0);
            if(ptr!=MAP_FAILED) {
                int sock=api->connectCompanion();
                if(sock>=0 && api->exemptFd(sock)) {
                    matcher=sock;
                    speakerData=ptr;
                    speakerSize=st.st_size;
                    globalMode=static_cast<const char*>(mode);
                } else {
                    if(sock>=0) close(sock);
                    munmap(ptr,st.st_size);
                }
            }
        }
        close(fd);
    }
    if(!globalMode) munmap(mode,1);
}
int ortFd=-1;          // module's libonnxruntime.so, kept open for the deferred dlopen
void* ortLib=nullptr;  // set when ORT had to be loaded eagerly
jfieldID handle=nullptr,formatField=nullptr;
jmethodID getSampleRateMid=nullptr,getChannelCountMid=nullptr,getFormatMid=nullptr,getSourceMid=nullptr;

enum class Load {Idle,Loading,Ready,Failed};
std::mutex modelMutex;
std::condition_variable modelLoaded;
Load loadState=Load::Idle;
std::shared_ptr<noise::Model> sharedModel;

void* openRuntime() {
    if(ortLib) return ortLib;
    if(ortFd<0) return nullptr;
    android_dlextinfo info{};info.flags=ANDROID_DLEXT_USE_LIBRARY_FD;info.library_fd=ortFd;
    void* lib=android_dlopen_ext("libnoiseand_ort.so",RTLD_NOW|RTLD_LOCAL,&info);
    if(!lib) {const char* e=dlerror();LOGE("Runtime load failed: %s",e?e:"unknown");}
    return lib;
}
void loadModel() {
    std::shared_ptr<noise::Model> model;
    auto t=std::chrono::steady_clock::now();
    try {
        void* lib=openRuntime();
        if(!lib) throw std::runtime_error("ONNX Runtime unavailable");
        noise::initRuntime(lib);
        model=std::make_shared<noise::Model>(modelData,modelSize);
        LOGI("Model ready pid=%d ms=%.1f",getpid(),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count());
    } catch(const std::exception& e) {LOGE("Model load failed: %s",e.what());}
    {
        std::lock_guard<std::mutex> guard(modelMutex);
        if(ortFd>=0) {close(ortFd);ortFd=-1;}
        sharedModel=model;
        loadState=model?Load::Ready:Load::Failed;
    }
    modelLoaded.notify_all();
}
// The session is built once per process on a background thread. wait=true blocks until
// it is ready; wait=false never blocks (the capture passes audio through unchanged until
// the load finishes).
std::shared_ptr<noise::Model> acquireModel(bool wait) {
    std::unique_lock<std::mutex> lock(modelMutex);
    if(loadState==Load::Idle) {
        loadState=Load::Loading;
        try {std::thread(loadModel).detach();}
        catch(const std::exception& e) {loadState=Load::Failed;LOGE("Cannot start model loader: %s",e.what());}
    }
    if(wait) modelLoaded.wait(lock,[]{return loadState!=Load::Loading;});
    return loadState==Load::Ready?sharedModel:nullptr;
}

struct State {
    std::mutex mutex;
    std::unique_ptr<noise::Stream> stream;
    std::vector<float> scratch;
    int format=0;
    bool failed=false;
    uint64_t samples=0,skipped=0;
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
void (*finalizeOrig)(JNIEnv*,jobject)=nullptr;

int callInt(JNIEnv* env,jobject obj,jmethodID mid) {
    jint v=env->CallIntMethod(obj,mid);
    if(env->ExceptionCheck()) {env->ExceptionClear();return -1;}
    return v;
}
jlong handleOf(JNIEnv* env,jobject obj) {
    if(env->ExceptionCheck()) return 0;
    return env->GetLongField(obj,handle);
}
std::shared_ptr<State> stateFor(JNIEnv* env,jobject obj,bool waitForModel=false) {
    if(!modelData) return {};
    jlong id=handleOf(env,obj);
    if(!id) return {};
    {
        std::lock_guard<std::mutex> guard(statesMutex);
        auto it=states.find(id);if(it!=states.end()) return it->second;
        if(states.size()>=8) return {};
    }
    auto model=acquireModel(waitForModel);
    if(!model) return {};
    // Built outside statesMutex: the getters call into Java.
    auto state=std::make_shared<State>();
    int rate=callInt(env,obj,getSampleRateMid),ch=callInt(env,obj,getChannelCountMid);
    int fmt=getFormatMid?callInt(env,obj,getFormatMid):env->GetIntField(obj,formatField);
    int source=callInt(env,obj,getSourceMid);
    state->format=fmt;
    bool mic=source==0||source==1||source==5||source==6||source==7||source==9||source==10;
    if(!mic||(fmt!=2&&fmt!=3&&fmt!=4)||rate<8000||rate>96000||ch<1||ch>8) {
        state->failed=true;LOGI("Bypass unsupported source=%d rate=%d channels=%d format=%d",source,rate,ch,fmt);
    } else try {
        state->stream=std::make_unique<noise::Stream>(model,rate,ch);
        if(matcher>=0) {
            try {state->stream->setGate(std::make_shared<noise::VoiceGate>(matcher,globalMode,speakerData,speakerSize));}
            catch(...) {LOGE("Voice matching unavailable");}
        }
        state->scratch.reserve(size_t(rate)*ch/5);
        LOGI("Voice gate source=%d connected=%d enabled=%d",source,matcher>=0,globalMode && __atomic_load_n(globalMode,__ATOMIC_RELAXED)=='1');
        LOGI("Capture ready pid=%d rate=%d channels=%d format=%d",getpid(),rate,ch,fmt);
    } catch(const std::exception& e){state->failed=true;LOGE("Engine bypass: %s",e.what());}
    std::lock_guard<std::mutex> guard(statesMutex);
    if(states.size()>=8) return {};
    return states.emplace(id,state).first->second;  // keeps a concurrent winner, if any
}
void forget(JNIEnv* env,jobject obj) {
    jlong id=handleOf(env,obj);
    if(!id) return;
    std::shared_ptr<State> s;
    {
        std::lock_guard<std::mutex> guard(statesMutex);
        auto it=states.find(id);
        if(it==states.end()) return;
        s=std::move(it->second);states.erase(it);
    }
    // statesMutex is released first so other captures are not blocked behind a read
    // that is still inside the model on this state.
    std::lock_guard<std::mutex> stateGuard(s->mutex);
    LOGI("Capture finished samples=%llu skipped=%llu processing_ms=%.2f bypass=%d",
         (unsigned long long)s->samples,(unsigned long long)s->skipped,s->processingMs,s->failed);
}
bool run(State& state,void* pcm,size_t bytes) {
    if(state.failed||!state.stream) return false;
    int fmt=state.format;
    int size=fmt==4?4:fmt==2?2:1;
    // A read never ends mid-sample in practice (AudioRecord returns whole frames); if it
    // does, keep this buffer untouched rather than disabling the capture.
    if(bytes%size) {++state.skipped;return false;}
    int internalFmt=fmt==2?1:fmt==3?2:4;
    try {
        auto t=std::chrono::steady_clock::now();
        {noise::Fast fast;state.stream->process(pcm,bytes/size,internalFmt);}
        state.processingMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
        state.samples+=bytes/size;
        return true;
    } catch(const std::exception& e) {
        state.failed=true;LOGE("Capture bypass after error: %s",e.what());return false;
    }
}
template<int Unit> jint arrayHook(ArrayRead orig,JNIEnv* env,jobject obj,jarray data,jint off,jint len,jboolean blocking) {
    if(!orig) return -3;  // AudioRecord.ERROR_INVALID_OPERATION; unreachable when hooked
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
    if(run(*state,pcm,bytes)) {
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
    if(!readDirect) return -3;
    jint n=readDirect(e,o,data,len,b);
    if(n<=0||e->ExceptionCheck()) return n;
    void* address=e->GetDirectBufferAddress(data);if(!address) return n;
    auto state=stateFor(e,o);if(!state) return n;
    std::lock_guard<std::mutex> guard(state->mutex);
    if(state->failed) return n;
    try {state->scratch.resize((size_t(n)+3)/4);}catch(...){state->failed=true;return n;}
    memcpy(state->scratch.data(),address,n);
    if(run(*state,state->scratch.data(),n)) memcpy(address,state->scratch.data(),n);
    return n;
}
jint startHook(JNIEnv* e,jobject o,jint a,jint b) {
    // Fresh stream per start. The first start in a process also triggers the one-time
    // model load. Waiting here, before the original start, loses no audio, so worker
    // threads wait; the main thread must not (jank/ANR), so a capture started from it
    // passes audio through until the background load completes and then switches over.
    forget(e,o);stateFor(e,o,gettid()!=getpid());
    return startOrig?startOrig(e,o,a,b):-3;
}
void stopHook(JNIEnv* e,jobject o){if(stopOrig)stopOrig(e,o);forget(e,o);}
void releaseHook(JNIEnv* e,jobject o){forget(e,o);if(releaseOrig)releaseOrig(e,o);}
// Current frameworks route finalize() through release(), older ones call native_finalize
// directly; cover both so a record that is never released cannot pin a slot.
void finalizeHook(JNIEnv* e,jobject o){forget(e,o);if(finalizeOrig)finalizeOrig(e,o);}

class NoiseModule:public zygisk::ModuleBase {
    zygisk::Api* api=nullptr;JNIEnv* env=nullptr;
    void unload() {
        if(matcher>=0) close(matcher);
        if(globalMode) munmap(const_cast<char*>(globalMode),1);
        if(speakerData) munmap(const_cast<void*>(speakerData),speakerSize);
        if(modelData) {munmap(const_cast<void*>(modelData),modelSize);modelData=nullptr;modelSize=0;}
        if(ortFd>=0) {close(ortFd);ortFd=-1;}
        if(ortLib) {dlclose(ortLib);ortLib=nullptr;}
        api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }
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
        // An app zygote (android:useAppZygote, e.g. Telegram, Instagram) forks further
        // processes itself. Its fork path aborts on any fd outside the zygote allowlist,
        // so the exempted ORT fd and companion socket would kill it ("Not allowlisted").
        // It never records audio, so skip it entirely.
        if(args->is_child_zygote && *args->is_child_zygote) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        int dir=api->getModuleDir();
        if(dir<0) {api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;}
        int libfd=openat(dir,"lib/libonnxruntime.so",O_RDONLY|O_CLOEXEC);
        int libErr=errno;
        int fd=openat(dir,"models/active.onnx",O_RDONLY|O_CLOEXEC);
        int modelErr=errno;
        if(args->uid<20000 && libfd>=0 && fd>=0) setupPersonal(api,dir);
        close(dir);
        if(libfd<0||fd<0) {
            LOGE("Cannot open runtime/model errno=%d",libfd<0?libErr:modelErr);
            if(libfd>=0)close(libfd);
            if(fd>=0)close(fd);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        struct stat st{};
        if(fstat(fd,&st)||st.st_size<100000) {
            LOGE("Model file invalid size=%lld",(long long)st.st_size);close(fd);close(libfd);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        modelSize=size_t(st.st_size);
        void* mapped=mmap(nullptr,modelSize,PROT_READ,MAP_PRIVATE,fd,0);close(fd);
        if(mapped==MAP_FAILED) {
            LOGE("Model mmap failed errno=%d",errno);modelSize=0;close(libfd);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);return;
        }
        modelData=mapped;
        // The module dir is unreachable after specialization, so keep the runtime fd and
        // load ORT only if this app ever records. Zygisk closes module fds unless exempted;
        // without exemptFd (older Zygisk API) fall back to loading ORT right away.
        if(api->exemptFd(libfd)) {
            ortFd=libfd;
        } else {
            android_dlextinfo info{};info.flags=ANDROID_DLEXT_USE_LIBRARY_FD;info.library_fd=libfd;
            ortLib=android_dlopen_ext("libnoiseand_ort.so",RTLD_NOW|RTLD_LOCAL,&info);close(libfd);
            if(!ortLib) {const char* e=dlerror();LOGE("Runtime load failed: %s",e?e:"unknown");unload();return;}
        }
        jclass cls=env->FindClass("android/media/AudioRecord");
        if(env->ExceptionCheck()) {env->ExceptionClear();cls=nullptr;}
        if(cls) {
            // Every lookup clears its own NoSuchMethod/FieldError: issuing further JNI calls
            // with an exception pending is undefined (and aborts under CheckJNI).
            auto method=[&](const char* name,const char* sig)->jmethodID {
                jmethodID m=env->GetMethodID(cls,name,sig);
                if(env->ExceptionCheck()) {env->ExceptionClear();return nullptr;}
                return m;
            };
            auto field=[&](const char* name,const char* sig)->jfieldID {
                jfieldID f=env->GetFieldID(cls,name,sig);
                if(env->ExceptionCheck()) {env->ExceptionClear();return nullptr;}
                return f;
            };
            // Public getters are stable across framework versions; private fields get renamed
            // (mChannelCount does not exist on Android 17).
            getSampleRateMid=method("getSampleRate","()I");
            getChannelCountMid=method("getChannelCount","()I");
            getSourceMid=method("getAudioSource","()I");
            // The int encoding getter is getAudioFormat(); getFormat() has returned an
            // AudioFormat object since API 23. The private field is only a last resort.
            getFormatMid=method("getAudioFormat","()I");
            if(!getFormatMid) formatField=field("mAudioFormat","I");
            handle=field("mNativeAudioRecordHandle","J");
            env->DeleteLocalRef(cls);
        } else {LOGE("FindClass AudioRecord failed");}
        if(!handle||!getSampleRateMid||!getChannelCountMid||!(getFormatMid||formatField)||!getSourceMid) {
            LOGE("Unsupported AudioRecord API rate=%d ch=%d fmt=%d src=%d h=%d",!!getSampleRateMid,!!getChannelCountMid,!!(getFormatMid||formatField),!!getSourceMid,!!handle);
            unload();return;
        }
        JNINativeMethod methods[]={
            {const_cast<char*>("native_read_in_byte_array"),const_cast<char*>("([BIIZ)I"),(void*)byteHook},
            {const_cast<char*>("native_read_in_short_array"),const_cast<char*>("([SIIZ)I"),(void*)shortHook},
            {const_cast<char*>("native_read_in_float_array"),const_cast<char*>("([FIIZ)I"),(void*)floatHook},
            {const_cast<char*>("native_read_in_direct_buffer"),const_cast<char*>("(Ljava/lang/Object;IZ)I"),(void*)directHook},
            {const_cast<char*>("native_start"),const_cast<char*>("(II)I"),(void*)startHook},
            {const_cast<char*>("native_stop"),const_cast<char*>("()V"),(void*)stopHook},
            {const_cast<char*>("native_release"),const_cast<char*>("()V"),(void*)releaseHook},
            {const_cast<char*>("native_finalize"),const_cast<char*>("()V"),(void*)finalizeHook},
        };
        constexpr int count=sizeof(methods)/sizeof(methods[0]);
        api->hookJniNativeMethods(env,"android/media/AudioRecord",methods,count);
        readByte=(ArrayRead)methods[0].fnPtr;readShort=(ArrayRead)methods[1].fnPtr;readFloat=(ArrayRead)methods[2].fnPtr;
        readDirect=(DirectRead)methods[3].fnPtr;startOrig=(decltype(startOrig))methods[4].fnPtr;
        stopOrig=(decltype(stopOrig))methods[5].fnPtr;releaseOrig=(decltype(releaseOrig))methods[6].fnPtr;
        finalizeOrig=(decltype(finalizeOrig))methods[7].fnPtr;
        LOGI("Hooks installed pid=%d byte=%d short=%d float=%d direct=%d start=%d stop=%d release=%d finalize=%d lazy_ort=%d",
             getpid(),!!readByte,!!readShort,!!readFloat,!!readDirect,!!startOrig,!!stopOrig,!!releaseOrig,!!finalizeOrig,ortFd>=0);
    }
};
}
REGISTER_ZYGISK_MODULE(NoiseModule)
REGISTER_ZYGISK_COMPANION(noise::acceptMatcher)
