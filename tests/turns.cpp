// build/host/noise-turns-test: the rules of native/turns.h step by step
#include "turns.h"
#include <cstdio>
#include <cstdlib>
using noise::Turns;
static void check(bool ok,const char* what) {if(!ok) {printf("FAILED: %s\n",what);exit(1);}}
static int speak(Turns& t,int blocks,float level=.05f) {int asked=0;for(int i=0;i<blocks;i++) asked+=t.block(level)==Turns::Compare;return asked;}
int main() {
    Turns t;
    check(speak(t,19)==0 && speak(t,1)==1,"the first comparison comes after 0.8 s of speech");
    check(speak(t,14)==0 && speak(t,1)==1,"the next one 0.6 s later");
    check(!t.closed(),"open until something is known");
    t.answer(t.id(),1);check(t.closed(),"a stranger shuts it");
    unsigned before=t.id();
    speak(t,14,0);check(t.closed(),"a short breath changes nothing");
    speak(t,1,0);check(!t.closed() && t.speech==0,"a pause opens it");
    t.answer(before,1);check(!t.closed(),"an answer about an earlier turn says nothing");
    speak(t,20);t.answer(t.id(),1);speak(t,10);
    t.answer(t.id(),0);check(t.closed(),"not clear: as it was");
    t.answer(t.id(),-1);check(!t.closed(),"the owner opens it");
    t.answer(t.id(),1);speak(t,10,.02f);t.answer(t.id(),1);speak(t,30,.02f);
    check(t.closed(),"still the stranger");
    speak(t,3,.4f);check(!t.closed() && t.speech==1,"somebody nearer opens it and is judged alone");
    speak(t,20);t.answer(t.id(),1);speak(t,75);check(t.closed(),"three seconds without an answer");
    speak(t,1);check(!t.closed(),"nobody answers any more: open");
    Turns quiet;check(speak(quiet,500,.0005f)==0,"silence is not compared");
    check(noise::verdict(20,0,0)==1 && noise::verdict(20,.09f,.09f)==0 && noise::verdict(20,.4f,.4f)==-1,"0.8 s");
    check(noise::verdict(80,.2f,.1f)==1 && noise::verdict(80,.2f,.3f)==-1 && noise::verdict(80,.6f,.1f)==-1,"3.2 s");
    puts("turns: all right");
}
