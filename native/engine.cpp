#define ORT_API_MANUAL_INIT
#include "third_party/onnxruntime_cxx_api.h"
#include "third_party/kiss_fft.h"
#include "engine.h"
#include <array>
#include <vector>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <sstream>
#include <algorithm>
#include <stdexcept>
#include <dlfcn.h>
#include <mutex>

namespace noise {
void initRuntime(void* lib) {
    auto get = reinterpret_cast<const OrtApiBase* (*)()>(dlsym(lib, "OrtGetApiBase"));
    if (!get) throw std::runtime_error("OrtGetApiBase unavailable");
    const OrtApi* api = get()->GetApi(ORT_API_VERSION);
    if (!api) throw std::runtime_error("ONNX Runtime API version mismatch");
    Ort::InitApi(api);
}
static std::vector<uint8_t> b64(const std::string& text) {
    const std::string chars="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> bytes;
    uint32_t bits=0; int count=0;
    for (char c : text) {
        auto x=chars.find(c); if (x==std::string::npos) continue;
        bits=(bits<<6)|uint32_t(x); count+=6;
        if (count>=8) {count-=8; bytes.push_back(uint8_t(bits>>count));}
    }
    return bytes;
}
struct Tensor {
    std::vector<int64_t> shape;
    std::vector<float> data;
    Ort::Value value{nullptr};
    Tensor(std::vector<int64_t> dims, Ort::MemoryInfo& mem) : shape(std::move(dims)) {
        size_t n=1; for (auto d:shape) n*=d;
        data.resize(n);
        value=Ort::Value::CreateTensor<float>(mem,data.data(),n,shape.data(),shape.size());
    }
};
struct Engine::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR,"NoiseAnd"};
    Ort::SessionOptions options;
    Ort::Session session{nullptr};
    Ort::MemoryInfo mem=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
    Ort::RunOptions run;
    std::vector<Tensor> inputs,outputs;
    std::vector<Ort::Value> inValues,outValues;
    std::vector<std::string> inputNames,outputNames;
    std::vector<const char*> inNames,outNames;
    std::array<float,320> window{};
    std::array<float,160> tail{},overlap{};
    std::array<float,32> erb{},erbInit{};
    std::array<float,96> spec{},specInit{};
    std::array<float,161*32> fb{};
    kiss_fft_cfg forward=nullptr,inverse=nullptr;
    std::array<kiss_fft_cpx,320> time{},freq{};
    std::string meta(const char* key) {
        Ort::AllocatorWithDefaultOptions a;
        auto s=session.GetModelMetadata().LookupCustomMetadataMapAllocated(key,a);
        return s ? s.get() : "";
    }
    Impl(const void* model,size_t bytes) {
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.AddConfigEntry("session.intra_op.allow_spinning","0");
        options.AddConfigEntry("session.inter_op.allow_spinning","0");
        session=Ort::Session(env,model,bytes,options);
        if (meta("fast_dpdfnet_format")!="seq_bt_v1") throw std::runtime_error("Expected seq_bt_v1 model");
        auto fixed=meta("fast_dpdfnet_fixed_t");
        if (!fixed.empty() && fixed!="4") throw std::runtime_error("Expected T=4");
        auto parse=[](std::string text,auto& out) {
            std::replace(text.begin(),text.end(),',',' '); std::istringstream s(text);
            for (float& x:out) if (!(s>>x)) throw std::runtime_error("Invalid norm metadata");
        };
        parse(meta("erb_norm_init"),erbInit);parse(meta("spec_norm_init"),specInit);
        auto decoded=b64(meta("erb_fb_f32_b64"));
        if (decoded.size()!=sizeof(fb)) throw std::runtime_error("Invalid filterbank");
        memcpy(fb.data(),decoded.data(),sizeof(fb));
        for(int i=0;i<320;i++) {
            float s=std::sin(float(M_PI)*(i+0.5f)/320.0f);
            window[i]=std::sin(0.5f*float(M_PI)*s*s);
        }
        std::vector<std::vector<int64_t>> shapes={
            {1,1,4,32},{1,2,4,96},{1,4,161,2},{1,1,2,32},{1,2,2,96},
            {1,1,256},{2,1,256},{2,1,256},{1,64,4,96},{1,2,161,2},
            {1,2,96,5,2},{1,4,161,2}};
        Ort::AllocatorWithDefaultOptions allocator;
        if(session.GetInputCount()!=12||session.GetOutputCount()!=10) throw std::runtime_error("Unexpected model IO");
        for(size_t i=0;i<shapes.size();i++) {
            inputNames.emplace_back(session.GetInputNameAllocated(i,allocator).get());
            inputs.emplace_back(shapes[i],mem);
        }
        outputs.emplace_back(std::vector<int64_t>{1,4,161,2},mem);
        for(size_t i=3;i<shapes.size();i++) outputs.emplace_back(shapes[i],mem);
        for(size_t i=0;i<outputs.size();i++) outputNames.emplace_back(session.GetOutputNameAllocated(i,allocator).get());
        for(auto& n:inputNames) inNames.push_back(n.c_str());
        for(auto& n:outputNames) outNames.push_back(n.c_str());
        for(auto& t:inputs) inValues.emplace_back(std::move(t.value));
        for(auto& t:outputs) outValues.emplace_back(std::move(t.value));
        forward=kiss_fft_alloc(320,0,nullptr,nullptr);
        inverse=kiss_fft_alloc(320,1,nullptr,nullptr);
        if(!forward||!inverse) throw std::bad_alloc();
        reset();
    }
    ~Impl() {free(forward);free(inverse);}
    void reset() {
        tail.fill(0);overlap.fill(0);erb=erbInit;spec=specInit;
        for(size_t i=3;i<inputs.size();i++) std::fill(inputs[i].data.begin(),inputs[i].data.end(),0);
    }
    void process(const float* pcm,float* out) {
        auto& ef=inputs[0].data;auto& sf=inputs[1].data;auto& sc=inputs[2].data;
        std::array<float,161> power{};
        for(int t=0;t<4;t++) {
            for(int i=0;i<160;i++) {time[i]={tail[i]*window[i],0};time[i+160]={pcm[t*160+i]*window[i+160],0};}
            std::copy(pcm+t*160,pcm+(t+1)*160,tail.begin());
            kiss_fft(forward,time.data(),freq.data());
            for(int f=0;f<161;f++) {
                float re=freq[f].r*0.003125f,im=freq[f].i*0.003125f;
                sc[(t*161+f)*2]=re;sc[(t*161+f)*2+1]=im;
                power[f]=re*re+im*im;
            }
            for(int b=0;b<32;b++) {
                float energy=0; for(int f=0;f<161;f++) energy+=power[f]*fb[f*32+b];
                float raw=std::log(energy+1e-10f)*(10.0f/2.3025851249694824f);
                erb[b]=erb[b]*0.9800000190734863f+raw*0.019999999552965164f;
                ef[t*32+b]=(raw-erb[b])*0.025f;
            }
            for(int f=0;f<96;f++) {
                spec[f]=spec[f]*0.9800000190734863f+std::sqrt(power[f])*0.019999999552965164f;
                float div=1.0f/std::sqrt(spec[f]+1e-12f);
                sf[t*96+f]=sc[(t*161+f)*2]*div;
                sf[4*96+t*96+f]=sc[(t*161+f)*2+1]*div;
            }
        }
        session.Run(run,inNames.data(),inValues.data(),inValues.size(),outNames.data(),outValues.data(),outValues.size());
        for(size_t i=3;i<inputs.size();i++) std::copy(outputs[i-2].data.begin(),outputs[i-2].data.end(),inputs[i].data.begin());
        auto& enhanced=outputs[0].data;
        for(int t=0;t<4;t++) {
            for(int f=0;f<=160;f++) freq[f]={enhanced[(t*161+f)*2],enhanced[(t*161+f)*2+1]};
            for(int f=161;f<320;f++) freq[f]={freq[320-f].r,-freq[320-f].i};
            kiss_fft(inverse,freq.data(),time.data());
            for(int i=0;i<160;i++) {
                float v=time[i].r*(window[i]/320.0f)+overlap[i];
                if(!std::isfinite(v)) throw std::runtime_error("Nonfinite model output");
                out[t*160+i]=v;
                overlap[i]=time[i+160].r*(window[i+160]/320.0f);
            }
        }
    }
};
Engine::Engine(const void* m,size_t n):p(std::make_unique<Impl>(m,n)){}
Engine::~Engine()=default;
void Engine::process(const float* in,float* out){p->process(in,out);}
void Engine::reset(){p->reset();}

// Windowed-sinc polyphase resampler. Coefficients computed once, FIR histories
// persist across arbitrary read boundaries; no heap allocation in process().
struct Resampler {
    static constexpr int taps=48,phases=256;
    double ratio,pos=0;
    int64_t index=-1;
    std::array<float,taps> hist{};
    std::array<float,taps*phases> coeff{};
    Resampler(int from,int to):ratio(double(from)/to) {
        double cutoff=std::min(1.0,double(to)/from)*0.90;
        for(int p=0;p<phases;p++) {
            double sum=0;
            for(int k=0;k<taps;k++) {
                double x=k-(taps-1)/2.0+double(p)/phases;
                double sinc=std::abs(x)<1e-12?cutoff:std::sin(M_PI*cutoff*x)/(M_PI*x);
                double w=0.42-0.5*std::cos(2*M_PI*k/(taps-1))+0.08*std::cos(4*M_PI*k/(taps-1));
                coeff[p*taps+k]=float(sinc*w);sum+=sinc*w;
            }
            for(int k=0;k<taps;k++) coeff[p*taps+k]/=float(sum);
        }
    }
    template<class Emit> void push(float sample,Emit emit) {
        ++index;hist[index%taps]=sample;
        while(pos<double(index+1)) {
            int phase=std::clamp(int((pos-index)*phases),0,phases-1);
            float v=0;
            for(int k=0;k<taps;k++) v+=hist[(index-k+taps*2)%taps]*coeff[phase*taps+k];
            emit(v);pos+=ratio;
        }
    }
};
struct Stream::Impl {
    int sr,ch;
    Engine engine;
    Resampler down,up;
    std::array<float,640> in{},clean{};
    // Fixed 40ms queue delay, plus model and FIR delays. Max supported SR 96k.
    std::array<float,16384> queue{};
    size_t rd=0,wr=0,count=0,fill=0;
    Impl(const void* m,size_t bytes,int rate,int channels):sr(rate),ch(channels),engine(m,bytes),down(rate,16000),up(16000,rate) {
        if(rate<8000||rate>96000||channels<1||channels>8) throw std::runtime_error("Unsupported capture layout");
        // A whole block remains queued so every call returns exactly its input length.
        count=wr=size_t((int64_t(rate)*640+15999)/16000);
    }
    void push(float v) {
        if(count==queue.size()) throw std::runtime_error("Capture queue overflow");
        queue[wr]=v;wr=(wr+1)%queue.size();++count;
    }
    float pop() {
        if(!count) throw std::runtime_error("Capture queue underflow");
        float v=queue[rd];rd=(rd+1)%queue.size();--count;return v;
    }
    void mono(float x) {
        auto emit=[&](float v) {
            in[fill++]=v;
            if(fill==640) {
                engine.process(in.data(),clean.data());fill=0;
                for(float a:clean) {
                    if(sr==16000) push(a);else up.push(a,[&](float b){push(b);});
                }
            }
        };
        if(sr==16000) emit(x);else down.push(x,emit);
    }
    void process(void* data,size_t n,int format) {
        if((format!=1&&format!=4&&format!=2)||n%ch) throw std::runtime_error("Unsupported PCM format/size");
        for(size_t i=0;i<n;i+=ch) {
            float x=0;
            for(int c=0;c<ch;c++) {
                if(format==1) x+=static_cast<int16_t*>(data)[i+c]/32768.0f;
                else if(format==2) x+=(static_cast<uint8_t*>(data)[i+c]-128)/128.0f;
                else x+=static_cast<float*>(data)[i+c];
            }
            mono(x/ch);float y=std::clamp(pop(),-1.0f,0.999969f);
            for(int c=0;c<ch;c++) {
                if(format==1) static_cast<int16_t*>(data)[i+c]=int16_t(std::lrint(y*32768));
                else if(format==2) static_cast<uint8_t*>(data)[i+c]=uint8_t(std::clamp(int(std::lrint(y*128+128)),0,255));
                else static_cast<float*>(data)[i+c]=y;
            }
        }
    }
};
Stream::Stream(const void* m,size_t n,int sr,int ch):p(std::make_unique<Impl>(m,n,sr,ch)){}
Stream::~Stream()=default;
void Stream::process(void* data,size_t n,int f){p->process(data,n,f);}
int Stream::rate()const{return p->sr;}
int Stream::channels()const{return p->ch;}
}
