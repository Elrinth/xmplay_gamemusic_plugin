#include "player.h"
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
extern "C" void* m666_open(const unsigned char*,size_t,int);
extern "C" void m666_free(void*);
extern "C" void m666_mix(void*,float*,int);
extern "C" void m666_seek(void*,int);
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"Failed at %d: %s\n",__LINE__,#x); exit(1); } }while(0)
using Bytes = std::vector<unsigned char>;
using Audio = std::vector<float>;
static Audio render(Bytes& data) {
    gc_config cfg;
    gc_config_defaults(&cfg); cfg.rate=48000;
    cfg.auto_normalize=0; cfg.measure_untagged=0;
    gc_player *p=gc_player_open(data.data(),data.size(),"test.nsf",nullptr,0,&cfg);
    CHECK(p);
    printf("%s ",gc_player_engine_name(p));
    Audio samples(2*48000*6);
    for(int i=0;i<6*48000;i+=2400)
        CHECK(gc_player_process(p,&samples[2*i],2400)==2400);
    CHECK(gc_player_seek_ms(p,1500)>=0);
    float buf[2048];
    CHECK(gc_player_process(p,buf,1024)==1024);
    gc_player_close(p);
    return samples;
}
int main(int argc,char** argv) {
    CHECK(argc>1);
    for(int arg=1;arg<argc;arg++) {
        std::ifstream in(argv[arg],std::ios::binary);
        Bytes data((std::istreambuf_iterator<char>(in)),{});
        CHECK(data.size()>136 && data[5]==2);
        size_t off=128+data[125]+(data[126]<<8)+(data[127]<<16);
        CHECK(off+8<data.size());
        CHECK(!m666_open(data.data(),off+12,48000));
        auto* e=m666_open(data.data(),data.size(),48000);
        CHECK(e);
        Audio layer(2*48000*6),second(2*48000);
        m666_mix(e,layer.data(),48000*6);
        m666_seek(e,1000);m666_mix(e,second.data(),48000);
        CHECK(!memcmp(second.data(),layer.data()+96000,96000*sizeof(float)));
        m666_free(e);
        auto enhanced=render(data);
        data.resize(off); data[5]=1;memset(&data[124],0,4);
        CHECK(!m666_open(data.data(),data.size(),48000));
        auto base=render(data);
        double a=0,b=0,c=0,d=0;
        for(size_t i=0;i<base.size();i++) {
            a+=base[i]*base[i];b+=enhanced[i]*enhanced[i];
            c+=std::pow(enhanced[i]-base[i],2);d+=layer[i]*layer[i];
        }
        printf("%s rms base %.5f enhanced %.5f delta %.5f layer %.5f\n",argv[arg],sqrt(a/base.size()),sqrt(b/base.size()),sqrt(c/base.size()),sqrt(d/base.size()));
        CHECK(std::isfinite(a+b+c+d) && (d==0 || c>0));
    }
}
