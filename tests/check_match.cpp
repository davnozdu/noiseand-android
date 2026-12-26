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
#include <cstdlib>
#include <string>

int main(int argc,char** argv) {
    // check_match strange.wav [mild|full|open]: 8 s of somebody who is not the owner, at the pace of life
    if(argc<2) return 2;
    if(argc>2) setenv("NOISEAND_GATE",argv[2],1);
    const std::string wish=argc>2?argv[2]:"mild";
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
    int reduced=0,silent=0,first=-1;double slowest=0;
    for(int i=0;i<200;i++) {
        float block[640];
        for(int j=0;j<640;j++) block[j]=audio[640*i+j]/32768.f;
        if(i==170) mode='0';
        // An app changes its wish while it records.
        if(i==150 && wish=="full") setenv("NOISEAND_GATE","open",1);
        auto began=std::chrono::steady_clock::now();
        gate.process(block);
        slowest=std::max(slowest,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count());
        double x=0,y=0;
        for(int j=0;j<640;j++) {
            double v=audio[640*i+j]/32768.;
            x+=v*v;y+=double(block[j])*block[j];
        }
        if((i>=170 || (i>150 && wish=="full")) && x!=y) return 6;
        if(x>.001 && y<x*.3) {reduced++;if(first<0) first=i;}
        if(x>.001 && y<x*1e-6) silent++;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    std::cout<<"mode="<<wish<<" reduced blocks="<<reduced<<" silent="<<silent<<" first at ms="<<first*40<<" slowest block ms="<<slowest<<" off bypass verified\n";
    close(pair[1]);
    if(wish=="open") return reduced==0?0:8;
    if(wish=="full" && silent<=10) return 9;
    return reduced>10?0:7;
}
