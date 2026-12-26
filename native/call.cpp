#include "engine.h"
#include "boost.h"
#include <jni.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
std::shared_ptr<noise::Model> load() {
    void* lib = dlopen("/data/adb/modules/noiseand/lib/libonnxruntime.so", RTLD_NOW|RTLD_LOCAL);
    if (!lib) throw std::runtime_error(dlerror());
    noise::initRuntime(lib);
    int fd = open("/data/adb/noise-call/fast_int8.onnx", O_RDONLY|O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) || st.st_size <= 0) {
        if (fd >= 0) close(fd);
        throw std::runtime_error("Missing NoiseAnd model");
    }
    void* data = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (data == MAP_FAILED) throw std::runtime_error("Model mapping failed");
    auto unmap = [size=st.st_size](void* p){ munmap(p,size); };
    std::unique_ptr<void,decltype(unmap)> mapping(data,unmap);
    return std::make_shared<noise::Model>(data,st.st_size);
}
}

// One diagnostic process per session. Exactly one model frame, no resampling
// or Stream prefill. Never pin a Java array during inference.
extern "C" JNIEXPORT jlong JNICALL Java_CallProbe_filter(JNIEnv* env, jclass, jshortArray pcm) {
    try {
        static noise::Engine engine(load());
        jshort data[640];
        float in[640], out[640];
        if (env->GetArrayLength(pcm) != 640) throw std::runtime_error("Invalid block");
        env->GetShortArrayRegion(pcm,0,640,data);
        int inputPeak=0, outputPeak=0;
        for (int i=0;i<640;i++) {
            inputPeak=std::max(inputPeak,std::abs(int(data[i])));
            in[i]=data[i]/32768.f;
        }
        {noise::Fast fast;engine.process(in,out);}
        for (int i=0;i<640;i++) {
            data[i]=std::lrintf(std::clamp(out[i],-1.f,32767.f/32768)*32768);
            outputPeak=std::max(outputPeak,std::abs(int(data[i])));
        }
        env->SetShortArrayRegion(pcm,0,640,data);
        return (jlong(inputPeak)<<32) | outputPeak;
    } catch (const std::exception& e) {
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), e.what());
        return 0;
    }
}
