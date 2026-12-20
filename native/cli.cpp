#include "engine.h"
#include <dlfcn.h>
#include <fstream>
#include <vector>
#include <cstdio>
#include <ctime>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <chrono>
#include <thread>
#include <cstring>
static std::vector<char> readFile(const char* path) {
    std::ifstream f(path,std::ios::binary);
    if(!f) throw std::runtime_error(std::string("Cannot open ")+path);
    return {std::istreambuf_iterator<char>(f),{}};
}
int main(int argc,char** argv) {
    try {
        if(argc<5) {fprintf(stderr,"Usage: noise-bench ort.so model.onnx input.f32 output.f32 [repeats] [rate channels [chunk]]\n"
                                   "  chunk > 0: chunk*channels samples per call; chunk < 0: |chunk| samples (may split frames)\n");return 2;}
        void* lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
        if(!lib) throw std::runtime_error(dlerror());
        noise::initRuntime(lib);
        auto modelBytes=readFile(argv[2]),audio=readFile(argv[3]);
        auto model=std::make_shared<noise::Model>(modelBytes.data(),modelBytes.size());
        if(audio.size()%sizeof(float)) throw std::runtime_error("Invalid float input");
        std::vector<float> input(audio.size()/4),out(input.size());
        memcpy(input.data(),audio.data(),audio.size());
        int repeats=argc>5?std::stoi(argv[5]):1;
        bool paced=repeats<0;repeats=std::abs(repeats);
        std::vector<double> times;
        double cpu=0,wall=0;
        if(argc>6) {
            int rate=std::stoi(argv[6]),channels=argc>7?std::stoi(argv[7]):1;
            noise::Stream stream(model,rate,channels);
            out=input;
            size_t pos=0,step=0;
            int chunk=argc>8?std::stoi(argv[8]):0;
            while(pos<out.size()) {
                // Deliberately non-block-aligned sizes; negative chunks also split frames.
                size_t want=chunk<0?size_t(-chunk):size_t(chunk>0?chunk:1+(step++*137)%1001)*channels;
                size_t n=std::min(out.size()-pos,want);
                stream.process(out.data()+pos,n,4);pos+=n;
            }
        } else {
            if(input.size()%640) throw std::runtime_error("Input must have full 640-sample blocks");
            noise::Engine engine(model);
            for(int i=0;i<10;i++) engine.process(input.data(),out.data());
            for(int r=0;r<repeats;r++) {
                engine.reset();
                auto w0=std::chrono::steady_clock::now();auto c0=clock();
                for(size_t p=0;p<input.size();p+=640) {
                    auto start=std::chrono::steady_clock::now();
                    engine.process(input.data()+p,out.data()+p);
                    times.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
                    if(paced) std::this_thread::sleep_until(w0+std::chrono::microseconds((p+640)*1000000/16000));
                }
                cpu+=double(clock()-c0)/CLOCKS_PER_SEC;
                wall+=std::chrono::duration<double>(std::chrono::steady_clock::now()-w0).count();
            }
        }
        std::ofstream f(argv[4],std::ios::binary);f.write(reinterpret_cast<char*>(out.data()),out.size()*4);
        if(!f) throw std::runtime_error("Output write failed");
        if(!times.empty()) {
            std::sort(times.begin(),times.end());
            double sec=input.size()/16000.0*repeats;
            printf("{\"audio_seconds\":%.3f,\"cpu_seconds\":%.6f,\"wall_seconds\":%.6f,\"cpu_percent_one_core\":%.3f,\"p50_ms\":%.3f,\"p95_ms\":%.3f,\"max_ms\":%.3f,\"chunk_ms\":40}\n",sec,cpu,wall,cpu/sec*100,times[times.size()/2],times[size_t(times.size()*.95)],times.back());
        }
        return 0;
    } catch(const std::exception& e){fprintf(stderr,"NoiseAnd: %s\n",e.what());return 1;}
}
