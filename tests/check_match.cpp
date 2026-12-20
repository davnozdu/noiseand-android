#include "match.h"
#include "engine.h"
#include <sys/socket.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fstream>
#include <vector>
#include <iostream>
#include <thread>
#include <chrono>
#include <cmath>

int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::ifstream model("/data/adb/noise-call/speaker.onnx",std::ios::binary);
    std::vector<char> weights{std::istreambuf_iterator<char>(model),{}};
    std::ifstream wav(argv[1],std::ios::binary);
    std::vector<short> audio(16000*8);
    if(!wav.read(reinterpret_cast<char*>(audio.data()),audio.size()*2) || weights.empty()) return 3;
    auto lib=dlopen("/data/adb/modules/noiseand/lib/libonnxruntime.so",RTLD_NOW|RTLD_LOCAL);
    if(!lib) return 4;
    noise::initRuntime(lib);
    int pair[2];
    if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)) return 5;
    noise::acceptMatcher(pair[0]);
    close(pair[0]);
    char mode='1';
    noise::VoiceGate gate(pair[1],&mode,weights.data(),weights.size());
    int reduced=0;
    for(int i=0;i<200;i++) {
        float block[640];
        for(int j=0;j<640;j++) block[j]=audio[640*i+j]/32768.f;
        if(i==170) mode='0';
        gate.process(block);
        double x=0,y=0;
        for(int j=0;j<640;j++) {
            double v=audio[640*i+j]/32768.;
            x+=v*v;y+=block[j]*block[j];
        }
        if(i>=170 && x!=y) return 6;
        if(x>.001 && y<x*.3) reduced++;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    std::cout<<"reduced blocks="<<reduced<<" off bypass verified\n";
    close(pair[1]);
    return reduced>10?0:7;
}
