// Optional Mapper 666 metadata in single-track NSF2 files.
// Standard NSF programs still go through the selected NSF engine.
#include "M666AudioV3.h"
#include <cstdint>
#include <cstring>
#include <new>
#include <algorithm>
#include <vector>

namespace {
uint32_t le(const uint8_t* v) {
    return uint32_t(v[0]) | (uint32_t(v[1])<<8) | (uint32_t(v[2])<<16) | (uint32_t(v[3])<<24);
}
struct Extra {
    M666AudioV3 chip{};
    std::vector<uint8_t> data;
    uint32_t rate, end, loop, frame=0, next=0, cursor=0;
    uint64_t acc=0, frac=0, period;
    uint8_t pcm=128;
    void reset() {
        chip.reset();
        pcm=128; frame=cursor=next=0; acc=frac=0;
        for (int i=0;i<2;++i) std::memcpy(chip.wave[i].wave,data.data()+i*256,256);
        std::memcpy(chip.drumData,data.data()+512,768);
        std::memcpy(chip.musicData,data.data()+1280,kit);
        step();
    }
    uint32_t kit=0;
    void step() {
        if (frame==end) {
            if(loop==end) {chip.mute(pcm);chip.enabled=0;return;}
            frame=loop; cursor=next;
        }
        if(frame==loop) next=cursor;
        const uint8_t* p=data.data()+1280+kit;
        while (cursor<events && le(p+6*cursor)==frame) {
            chip.write(uint16_t(0x4100|p[cursor*6+4]),p[cursor*6+5],true,pcm);
            ++cursor;
        }
        ++frame;
    }
    uint32_t events=0;
    void mix(float* out,int n) {
        while(n-->0) {
            frac+=1789773;
            while(frac>=rate) { chip.tick(pcm);frac-=rate; }
            if(out) {
                float v=chip.music.output()*0.00155f+chip.drum.output()*0.00105f+chip.held*0.00058f;
                out[0]+=v;out[1]+=v;out+=2;
            }
            acc+=1000000;
            if(acc>=period) { acc-=period;step(); }
        }
    }
};
}
extern "C" void* m666_open(const unsigned char* p,size_t size,int rate) {
    if(!p || size<136 || std::memcmp(p,"NESM\x1a",5) || p[5]!=2 || p[6]!=1 ||
        rate<8000 || rate>384000) return nullptr;
    size_t off=128+(le(p+124)>>8);
    if(off<129 || off>size-8) return nullptr;
    for (;off<=size-8;) {
        uint32_t len=le(p+off);
        if(len>size-off-8) return nullptr;
        const auto* id=p+off+4;
        const auto* a=p+off+8;
        off+=len+8;
        if(std::memcmp(id,"m666",4)) continue;
        if(len<24+1280 || le(a)!=1) return nullptr;
        uint32_t hz=le(a+4), frames=le(a+8), loop=le(a+12), kit=le(a+16), count=le(a+20);
        if(!hz || hz>1000 || !frames || frames>216000 || loop>frames || kit>16384 ||
            !count || count>1000000 || len!=24+1280+kit+count*6) return nullptr;
        const uint8_t* list=a+24+1280+kit;
        for(uint32_t i=0;i<count;++i) {
            const uint8_t* e=list+6*i;
            if(le(e)>=frames || (i && le(e-6)>le(e)) || e[4]<0xca || e[4]>0xec) return nullptr;
        }
        uint32_t us=p[110]+256u*p[111];
        if(us<1000) us=1000000/hz;
        auto* x=new(std::nothrow) Extra();
        if(!x) return nullptr;
        try {x->data.assign(a+24,a+len);} catch (...) {delete x;return nullptr;}
        x->rate=rate;x->period=uint64_t(us)*rate;
        x->end=frames;x->loop=loop;x->kit=kit;x->events=count;x->reset();
        return x;
    }
    return nullptr;
}
extern "C" void m666_free(void* v) {delete static_cast<Extra*>(v);}
extern "C" void m666_mix(void* v,float* out,int n) {
    if(v && n>0) static_cast<Extra*>(v)->mix(out,n);
}
extern "C" void m666_seek(void* v,int ms) {
    if(!v) return;
    auto& x=*static_cast<Extra*>(v);
    x.reset();
    if(ms<=0) return;
    // Fold repeated passages before advancing the oscillators.
    uint64_t us=uint64_t(ms)*1000, tick=x.period/x.rate;
    if(us>=tick*x.end) {
        if(x.end==x.loop) {x.chip.enabled=0;x.chip.mute(x.pcm);x.frame=x.end;return;}
        us=x.loop*tick+(us-x.loop*tick)%((x.end-x.loop)*tick);
    }
    uint64_t samples=us*x.rate/1000000;
    while(samples) {
        int n=int(std::min<uint64_t>(samples,65536));
        x.mix(nullptr,n);
        samples-=n;
    }
}
