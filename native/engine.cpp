#define ORT_API_MANUAL_INIT
#include "third_party/onnxruntime_cxx_api.h"
#include "third_party/kiss_fft.h"
#include "engine.h"
#include "match.h"
#include "resampler.h"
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
struct Model::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR,"NoiseAnd"};
    Ort::SessionOptions options;
    Ort::Session session{nullptr};
    std::vector<std::string> inputNames,outputNames;
    std::vector<const char*> inNames,outNames;
    std::array<float,320> window{};
    std::array<float,32> erbInit{};
    std::array<float,96> specInit{};
    std::array<float,161*32> fb{};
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
        Ort::AllocatorWithDefaultOptions allocator;
        if(session.GetInputCount()!=12||session.GetOutputCount()!=10) throw std::runtime_error("Unexpected model IO");
        for(size_t i=0;i<12;i++) inputNames.emplace_back(session.GetInputNameAllocated(i,allocator).get());
        for(size_t i=0;i<10;i++) outputNames.emplace_back(session.GetOutputNameAllocated(i,allocator).get());
        for(auto& n:inputNames) inNames.push_back(n.c_str());
        for(auto& n:outputNames) outNames.push_back(n.c_str());
    }
};
Model::Model(const void* m,size_t n):p(std::make_unique<Impl>(m,n)){}
Model::~Model()=default;

struct Engine::Impl {
    std::shared_ptr<Model> owner;
    Model::Impl& model;
    Ort::MemoryInfo mem=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
    Ort::RunOptions run;
    std::vector<Tensor> inputs,outputs;
    std::vector<Ort::Value> inValues,outValues;
    std::array<float,160> tail{},overlap{};
    std::array<float,32> erb{};
    std::array<float,96> spec{};
    kiss_fft_cfg forward=nullptr,inverse=nullptr;
    std::array<kiss_fft_cpx,320> time{},freq{};
    static Model::Impl& checked(const std::shared_ptr<Model>& m) {
        if(!m) throw std::invalid_argument("Null model");
        return *m->p;
    }
    explicit Impl(std::shared_ptr<Model> m):owner(std::move(m)),model(checked(owner)) {
        std::vector<std::vector<int64_t>> shapes={
            {1,1,4,32},{1,2,4,96},{1,4,161,2},{1,1,2,32},{1,2,2,96},
            {1,1,256},{2,1,256},{2,1,256},{1,64,4,96},{1,2,161,2},
            {1,2,96,5,2},{1,4,161,2}};
        inputs.reserve(shapes.size());outputs.reserve(shapes.size()-2);
        for(auto& s:shapes) inputs.emplace_back(s,mem);
        outputs.emplace_back(std::vector<int64_t>{1,4,161,2},mem);
        for(size_t i=3;i<shapes.size();i++) outputs.emplace_back(shapes[i],mem);
        for(auto& t:inputs) inValues.emplace_back(std::move(t.value));
        for(auto& t:outputs) outValues.emplace_back(std::move(t.value));
        forward=kiss_fft_alloc(320,0,nullptr,nullptr);
        inverse=kiss_fft_alloc(320,1,nullptr,nullptr);
        if(!forward||!inverse) {free(forward);free(inverse);throw std::bad_alloc();}
        reset();
    }
    ~Impl() {free(forward);free(inverse);}
    void reset() {
        tail.fill(0);overlap.fill(0);erb=model.erbInit;spec=model.specInit;
        for(size_t i=3;i<inputs.size();i++) std::fill(inputs[i].data.begin(),inputs[i].data.end(),0);
    }
    void process(const float* pcm,float* out) {
        const auto& window=model.window;const auto& fb=model.fb;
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
        // Concurrent Run calls on one session are thread-safe; buffers are per Engine.
        model.session.Run(run,model.inNames.data(),inValues.data(),inValues.size(),model.outNames.data(),outValues.data(),outValues.size());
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
Engine::Engine(std::shared_ptr<Model> m):p(std::make_unique<Impl>(std::move(m))){}
Engine::~Engine()=default;
void Engine::process(const float* in,float* out){p->process(in,out);}
void Engine::reset(){p->reset();}

static void checkLayout(int rate,int channels) {
    if(rate<8000||rate>96000||channels<1||channels>8) throw std::runtime_error("Unsupported capture layout");
}
struct Stream::Impl {
    std::shared_ptr<VoiceGate> gate;
    int sr,ch;
    Engine engine;
    Resampler down,up;
    std::array<float,640> in{},clean{};
    // Processed speech not read yet. A read whose size is a multiple of 40 ms gets it with no
    // queue delay at all; other sizes settle at the least delay they need, up to 40 ms.
    std::array<float,streamQueueSize> queue{};
    size_t rd=0,wr=0,count=0,fill=0;
    // Interleaved frame carried across calls when a read splits a frame.
    int phase=0;float acc=0,y=0;
    size_t delay=0;
    Impl(std::shared_ptr<Model> m,int rate,int channels)
        :sr((checkLayout(rate,channels),rate)),ch(channels),engine(std::move(m)),down(rate,16000),up(16000,rate) {
    }
    // Speech for `need` frames is missing: silence goes before what is queued. A second lack
    // means uneven reads, which get the whole block at once instead of many small gaps.
    void wait(size_t need) {
        size_t lack=need-count,full=streamPrefill(sr);
        if(delay&&delay+lack<full) lack=full-delay;
        if(count+lack>queue.size()) throw std::runtime_error("Capture queue overflow");
        delay+=lack;count+=lack;
        while(lack--) {rd=(rd+queue.size()-1)%queue.size();queue[rd]=0;}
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
#ifdef __ANDROID__
                if(gate) gate->process(clean.data());
#endif
                for(float a:clean) {
                    if(sr==16000) push(a);else up.push(a,[&](float b){push(b);});
                }
            }
        };
        if(sr==16000) emit(x);else down.push(x,emit);
    }
    void process(void* data,size_t n,int format) {
        if(format!=1&&format!=4&&format!=2) throw std::runtime_error("Unsupported PCM format");
        // Whole blocks at a time, as many as the queue holds with room to spare at any rate.
        const size_t block=streamPrefill(sr),part=std::max<size_t>(1,streamQueueSize/2/block)*block*ch;
        for(size_t from=0;from<n;from+=part) {
            size_t end=std::min(n,from+part);
            int first=phase;
            for(size_t i=from;i<end;i++) {
                if(format==1) acc+=static_cast<int16_t*>(data)[i]/32768.0f;
                else if(format==2) acc+=(static_cast<uint8_t*>(data)[i]-128)/128.0f;
                else acc+=static_cast<float*>(data)[i];
                if(++phase==ch) {phase=0;mono(acc/ch);acc=0;}
            }
            // Frames begun in this part; one begun earlier goes on with its own value.
            size_t begun=(size_t(first)+(end-from)+ch-1)/ch-(first?1:0);
            if(count<begun) wait(begun);
            for(size_t i=from;i<end;i++) {
                if(first==0) y=std::clamp(pop(),-1.0f,0.999969f);
                if(format==1) static_cast<int16_t*>(data)[i]=int16_t(std::lrint(y*32768));
                else if(format==2) static_cast<uint8_t*>(data)[i]=uint8_t(std::clamp(int(std::lrint(y*128+128)),0,255));
                else static_cast<float*>(data)[i]=y;
                if(++first==ch) first=0;
            }
        }
    }
};
Stream::Stream(std::shared_ptr<Model> m,int sr,int ch):p(std::make_unique<Impl>(std::move(m),sr,ch)){}
Stream::~Stream()=default;
void Stream::setGate(std::shared_ptr<VoiceGate> gate){p->gate=std::move(gate);}
void Stream::process(void* data,size_t n,int f){p->process(data,n,f);}
int Stream::rate()const{return p->sr;}
int Stream::channels()const{return p->ch;}
}
