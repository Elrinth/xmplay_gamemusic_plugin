#pragma once
#include <stdint.h>
#include <string.h>

// Cycle-clocked Mapper 666 audio. Fixed-width, pointer-free state for snapshots.
// Both native emulators use the same integer rates and DAC units as the FPGA.
struct M666AudioV3 {
    struct Dpcm {
        uint32_t bit, start, writePos;
        uint16_t left, length, wait, period;
        uint8_t level, gain, page, frac;
        void stop() { wait = left = 0; level = 32; }
        void trigger(uint8_t n, uint16_t fine) {
            start = bit = page * 512u;
            left = length = n * 128 + 8;
            level = 32;
            wait = fine ? fine >> 7 : period;
            frac = fine & 127;
        }
        void tick(const uint8_t* mem, int mask, uint16_t fine=0, bool loop=false) {
            if (!wait || --wait) return;
            if (left) {
                if ((mem[(bit >> 3) & mask] >> (bit & 7)) & 1) {
                    if (level < 63) ++level;
                } else if (level) --level;
                ++bit;
                if (!--left && loop) { bit = start; left = length; }
                wait = fine ? (fine + frac) >> 7 : period;
                if (fine) frac = (frac + fine) & 127;
            } else if (level != 32) {
                level += level < 32 ? 1 : -1;
                wait = 54;
            }
        }
        int output() const { return ((int(level)-32)*gain) >> 2; }
    };
    struct Voice {
        int8_t wave[256];
        uint16_t phase, step, modPhase, modStep;
        uint8_t ctrl, ad, sr, depth, wp, env, stage;
        void off() { phase = modPhase = env = stage = 0; }
        void put(uint8_t r, uint8_t v) {
            switch(r) {
                case 0: step = (step & 0xff00) | v; break;
                case 1: step = (step & 255) | (v<<8); break;
                case 2:
                    if (!(v & 128)) stage=0;
                    else if ((v&64) || !(ctrl&128) || !stage) { off(); stage=1; }
                    ctrl=v; break;
                case 3: ad=v; break;
                case 4: sr=v; break;
                case 5: wp=v; break;
                case 6: wave[wp++]=int8_t(v); break;
                case 7: depth=v; break;
                case 8: modStep=(modStep & 0xff00) | v; break;
                case 9: modStep=(modStep & 255) | (v<<8); break;
            }
        }
        int tick(bool slow) {
            int sample=(wave[phase>>8] * (ctrl&15) * env) >> 12;
            int tri=modPhase>>8;
            if (tri>127) tri=255-tri;
            phase+=step+(((2*tri-127)*depth)>>3);
            modPhase+=modStep;
            if (slow) {
                int a=(ad>>4)+1,d=(ad&15)+1,s=(sr>>4)*17,r=(sr&15)+1;
                switch(stage) {
                    case 1: if (env+a>=255) {env=255;stage=2;} else env+=a; break;
                    case 2: if (env<=s+d) {env=uint8_t(s);stage=3;} else env-=d; break;
                    case 3: env=uint8_t(s); break;
                    default: env=env<=r ? 0 : env-r;
                }
            }
            return sample;
        }
    };
    uint8_t fxData[4096], musicData[16384], drumData[4096];
    int16_t ring[8192];
    Dpcm fx,music,drum;
    Voice wave[2];
    uint16_t fine, delay, pos;
    int16_t held;
    uint8_t enabled, repeat, primed, mix, divider, envDiv, fxActive;
    void reset() {
        memset(this,0,sizeof(*this));
        fx.stop();music.stop();drum.stop();
        fx.period=music.period=drum.period=428;
        fx.gain=16;
    }
    void quiet() {
        wave[0].off(); wave[1].off(); drum.stop();
        divider=envDiv=pos=primed=held=0;
    }
    void mute(uint8_t& pcm) {
        if (fxActive) pcm=128;
        fxActive=0;fx.stop();music.stop();quiet();
    }
    void tick(uint8_t& pcm) {
        if (fxActive) {
            fx.tick(fxData,4095);
            pcm=fx.level*4;
            if (!fx.wait) fxActive=0;
        }
        music.tick(musicData,16383,enabled && fine>=2048 ? fine : 0,enabled && repeat);
        if (!enabled) return;
        drum.tick(drumData,4095);
        if (++divider!=56) return;
        divider=0;
        bool slow=(++envDiv & 31)==0;
        int a=wave[0].tick(slow), b=wave[1].tick(slow);
        int tap=primed && delay ? ring[pos] : 0;
        held=int16_t(a+b+((tap*(mix&15))>>4));
        if (delay) {
            int val=((wave[0].ctrl&32)?a:0)+((wave[1].ctrl&32)?b:0)+((tap*(mix>>4))>>4);
            ring[pos]=int16_t(val>2047 ? 2047 : val< -2048 ? -2048 : val);
            if (++pos>=delay) { pos=0;primed=1; }
        }
    }
    int output() const { return music.output() + (enabled ? held+drum.output() : 0); }
    void write(uint16_t addr,uint8_t v,bool pcmEn,uint8_t& pcm) {
        static const uint16_t rate[16]={428,380,340,320,286,254,226,214,190,160,142,128,106,84,72,54};
        if (addr>=0x41d0 && addr<=0x41df) { wave[(addr>>3)&1].put(addr&7,v);return; }
        if (addr>=0x41e4 && addr<=0x41e7) { wave[(addr>>1)&1].put(8+(addr&1),v);return; }
        switch(addr) {
            case 0x41c0: fx.stop();fxActive=0;pcm=v;break;
            case 0x41c2: if (!(v&64)) mute(pcm);break;
            case 0x41c3: fx.stop();fxActive=0;pcm=128;fx.writePos=(v&63)*64;break;
            case 0x41c4: fxData[fx.writePos++ & 4095]=v;break;
            case 0x41c5: fx.period=rate[v&15];break;
            case 0x41c6: fx.page=v&63;break;
            case 0x41c7: if (pcmEn) { fx.trigger(v,0);pcm=128;fxActive=1; } break;
            case 0x41c8: music.stop();music.writePos=v*64;enabled=repeat=fine=0;quiet();break;
            case 0x41c9: musicData[music.writePos++ & 16383]=v;break;
            case 0x41ca: music.period=rate[v&15];music.gain=v>>4;break;
            case 0x41cb: music.page=v;break;
            case 0x41cc: if (pcmEn) music.trigger(v,enabled && fine>=2048 ? fine : 0);break;
            case 0x41cd: repeat=v&1;break;
            case 0x41cf: enabled=v&1;if (!enabled) quiet();break;
            case 0x41e0: delay=v>128 ? 8192 : v*64;pos=primed=0;break;
            case 0x41e1: mix=v;break;
            case 0x41e2: fine=(fine&0xff00)|v;break;
            case 0x41e3: fine=(fine&255)|(v<<8);break;
            case 0x41e8: drum.stop();drum.writePos=(v&63)*64;break;
            case 0x41e9: drumData[drum.writePos++ & 4095]=v;break;
            case 0x41ea: drum.period=rate[v&15];drum.gain=v>>4;break;
            case 0x41eb: drum.page=v&63;break;
            case 0x41ec: if (enabled && pcmEn) drum.trigger(v,0);break;
        }
    }
};

