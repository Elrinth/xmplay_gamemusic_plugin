#pragma once
#include "M666Sequencer.h"
#include "M666Fast.h"
#include <new>
#include <memory>

// Optional single-song NSF2 m666 version 2. CPU lanes stay in NSFPlay.
// Packed lanes supply the expansion writes. Leave those out of the NSF driver.
struct M666Packed {
    M666Sequencer seq;
    M666AudioV3 chip{};
    const uint8_t *kitData;
    std::unique_ptr<uint8_t[]> upper;
    uint32_t rate, kit, bank, end, loop, frame;
    uint64_t period, phase, fraction;
    uint8_t pcm;

    static uint32_t le(const uint8_t *p) {
        return p[0] | (p[1]<<8) | (p[2]<<16) | (uint32_t(p[3])<<24);
    }
    static M666Packed *open(const uint8_t *p, size_t size, int rate) {
        if (size < 136 || memcmp(p,"NESM\x1a",5) || p[5]!=2 || p[6]!=1 ||
            rate<8000 || rate>384000) return nullptr;
        size_t off = 128 + (le(p+124)>>8);
        if (off < 129) return nullptr;
        while (off <= size-8) {
            uint32_t len = le(p+off);
            if (len > size-off-8) return nullptr;
            const uint8_t *a = p+off+8;
            off += 8+len;
            if (memcmp(a-4,"m666",4)) continue;
            if (len<1304 || le(a)!=2) return nullptr;
            unsigned hz=le(a+4), end=le(a+8), loop=le(a+12), kit=le(a+16), bank=le(a+20);
            if (!hz || hz>1000 || !end || end>216000 || loop>end || kit>16384 ||
                len<1304+kit) return nullptr;
            unsigned bytes = len-1304-kit;
            const uint8_t *prg = a+1304+kit;
            if (bytes>0x3c0000 || bytes%16384 || bank>=bytes/16384 ||
                memcmp(prg+bank*16384, "MSTREAM1",8)) return nullptr;
            std::unique_ptr<M666Packed> x(new(std::nothrow) M666Packed());
            if (!x) return nullptr;
            x->upper.reset(new(std::nothrow) uint8_t[0x3c0000]);
            if (!x->upper) return nullptr;
            memcpy(x->upper.get(),prg,bytes);
            memset(x->upper.get()+bytes,0x2c,0x3c0000-bytes); // illegal expansion opcode
            x->kitData=a+24; x->kit=kit; x->bank=bank; x->rate=rate;
            x->end=end; x->loop=loop;
            unsigned us = p[110] + 256u*p[111];
            x->period=uint64_t(us<1000 ? 1000000/hz : us)*rate;
            x->reset();
            return x.release();
        }
        return nullptr;
    }
    void reset() {
        seq.reset(); chip.reset(); pcm=128;
        frame=0; phase=period; fraction=0;
        for(int i=0;i<2;++i) memcpy(chip.wave[i].wave, kitData+i*256,256);
        memcpy(chip.drumData,kitData+512,768);
        memcpy(chip.musicData,kitData+1280,kit);
    }
    int length_ms(int loops, int fade_ms) const {
        if (!end || !rate || !period) return 0;
        uint64_t tick_us = period / rate;
        if (!tick_us) return 0;
        uint64_t total_frames = end;
        int tail = 500;
        if (loop < end) {
            if (loops < 1) loops = 1;
            total_frames = uint64_t(end) + uint64_t(loops - 1) * uint64_t(end - loop);
            tail = fade_ms > 0 ? fade_ms : 0;
        }
        uint64_t ms = (total_frames * tick_us) / 1000 + uint64_t(tail);
        if (ms > 3600000ULL) ms = 3600000ULL;
        return int(ms);
    }
    template<class Player> void step(Player& p) {
        if (frame==end) {
            if (loop==end) return;
            frame=loop; // the packed stream contains its own bank jumps
        }
        ++frame;
        seq.tick(upper.get(), uint8_t(bank));
        seq.advance(seq.duration,[&](uint16_t a,uint8_t v){
            if (a>=0x41c0) chip.write(a,v,true,pcm);
            else if (a<0x4100) p.fds->Write(a,v);
            else if (a<=0x41a8) {
                unsigned i=a-0x41a0;
                p.vrc6->Write(0x9000+(i/3)*0x1000+i%3,v);
            } else if (a==0x41b0 || a==0x41b1) p.n106->Write(a==0x41b0 ? 0xf800 : 0x4800,v);
            else if (a==0x41b3 || a==0x41b4) p.fme7->Write(a==0x41b3 ? 0xc000 : 0xe000,v);
            else if (a>=0x41b8) p.mmc5->Write(0x5000+a-0x41b8,v);
        });
    }
    template<class Player> void render(Player& p, int16_t *tmp, float *out, unsigned samples) {
        while(samples) {
            if (phase>=period) { phase-=period; step(p); }
            unsigned n=unsigned((period-phase+999999)/1000000);
            if (n>samples) n=samples;
            if (out) p.Render(tmp,n);
            else p.Skip(n);
            for (unsigned j=0;j<n;++j) {
                fraction+=1789773;
                m666Clock(chip,pcm,unsigned(fraction/rate));
                fraction%=rate;
                if (out) {
                    float v=m666Sample(chip,pcm);
                    *out++=float(*tmp++)/32768.f+v;
                    *out++=float(*tmp++)/32768.f+v;
                }
            }
            phase+=1000000ull*n;
            samples-=n;
        }
    }
};