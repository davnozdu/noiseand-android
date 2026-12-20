#define ORT_API_MANUAL_INIT
#include "third_party/onnxruntime_cxx_api.h"
#include "third_party/kiss_fft.h"
#include <jni.h>
#include "match.h"
#include <array>
#include <cmath>
#include <numeric>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
constexpr int bins=80, dim=512;
using Embedding=std::array<float,dim>;
float dot(const Embedding& a,const Embedding& b) {
    return std::inner_product(a.begin(),a.end(),b.begin(),0.f);
}
void normalize(Embedding& a) {
    float norm=std::sqrt(dot(a,a));
    if (!(norm>1e-7f) || !std::isfinite(norm)) throw std::runtime_error("Invalid speaker vector");
    for (auto& v:a) v/=norm;
}

// WeSpeaker: 25 ms Povey window, 10 ms shift, 80 log Mel channels, mean subtraction.
struct Speaker {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING,"speaker"};
    Ort::Session session{nullptr};
    std::unique_ptr<kiss_fft_state,decltype(&free)> fft{kiss_fft_alloc(512,0,nullptr,nullptr),free};
    std::array<float,400> win{};
    std::array<int,256> left{};
    std::array<float,256> weight{};
    Speaker(const void* weights=nullptr,size_t bytes=0) {
        if (!fft) throw std::bad_alloc();
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(1);
        opts.SetInterOpNumThreads(1);
        opts.AddConfigEntry("session.intra_op.allow_spinning","0");
        if(weights) session=Ort::Session(env,weights,bytes,opts);
        else session=Ort::Session(env,"/data/adb/noise-call/speaker.onnx",opts);
        for(int i=0;i<400;i++) win[i]=std::pow(.5-.5*std::cos(2*M_PI*i/399),.85);
        auto mel=[](double f){return std::log1p(f/700.);};
        for(int k=0;k<256;k++) {
            double pos=(mel(k*16000./512)-mel(20))/(mel(8000)-mel(20))*(bins+1)-1;
            left[k]=std::floor(pos);
            weight[k]=pos-left[k];
        }
    }
    Embedding extract(const short* pcm,int count) {
        const int frames=1+(count-400)/160;
        std::vector<float> features(frames*bins);
        std::array<float,bins> means{};
        kiss_fft_cpx x[512]{},y[512];
        for(int t=0;t<frames;t++) {
            auto* p=pcm+t*160;
            float mean=std::accumulate(p,p+400,0.f)/400;
            for(int i=0;i<400;i++) x[i].r=((p[i]-mean)-.97f*(p[i?i-1:0]-mean))*win[i];
            kiss_fft(fft.get(),x,y);
            auto* f=features.data()+t*bins;
            for(int k=0;k<256;k++) {
                float power=y[k].r*y[k].r+y[k].i*y[k].i;
                int a=left[k];
                if(a>=0 && a<bins) f[a]+=power*(1-weight[k]);
                if(a>=-1 && a+1<bins) f[a+1]+=power*weight[k];
            }
            for(int j=0;j<bins;j++) {
                f[j]=std::log(std::max(f[j],1.1920929e-7f));
                means[j]+=f[j];
            }
        }
        for(int j=0;j<bins;j++) means[j]/=frames;
        for(int i=0;i<frames*bins;i++) features[i]-=means[i%bins];
        int64_t shape[]={1,frames,bins};
        auto mem=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
        auto input=Ort::Value::CreateTensor<float>(mem,features.data(),features.size(),shape,3);
        const char* names[]={"feats","embs"};
        auto result=session.Run(Ort::RunOptions{nullptr},names,&input,1,names+1,1);
        if(result[0].GetTensorTypeAndShapeInfo().GetElementCount()!=dim)
            throw std::runtime_error("Unexpected embedding shape");
        Embedding e;
        std::copy_n(result[0].GetTensorData<float>(),dim,e.begin());
        normalize(e);
        return e;
    }
};
}

noise::VoiceVector noise::identify(const void* weights,size_t size,const short* pcm,int count) {
    static Speaker model(weights,size);
    return model.extract(pcm,count);
}

#ifndef NOISE_APP
// CallProbe initializes the shared ORT API in filter() before the first extraction.
extern "C" JNIEXPORT jfloatArray JNICALL Java_CallProbe_embedding(JNIEnv* env,jclass,jshortArray pcm) {
    try {
        static Speaker model;
        int n=env->GetArrayLength(pcm);
        if(n<16000 || n>160000) throw std::runtime_error("Invalid speaker window");
        std::vector<short> audio(n);
        env->GetShortArrayRegion(pcm,0,n,audio.data());
        auto vec=model.extract(audio.data(),n);
        auto out=env->NewFloatArray(dim);
        if(out) env->SetFloatArrayRegion(out,0,dim,vec.data());
        return out;
    } catch(const std::exception& e) {
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"),e.what());
        return nullptr;
    }
}
#endif
