#pragma once
#include <stdint.h>

// RC666 MSTREAM1 hardware lanes 7, 6, 5. One tick per PLAY, never per
// audio sample. Decode ahead and deliver writes at the corresponding M2.
// Pointer-free so a save state can include a half-completed tick.
struct M666Sequencer {
    struct Event { uint16_t due, addr; uint8_t value; };
    static const unsigned Capacity = 1024;
    Event events[Capacity] = {};
    uint32_t pos[3] = {}, link[3] = {};
    uint16_t written = 0, cursor = 0, count = 0, elapsed = 0, duration = 0;
    uint8_t left[3] = {}, delay[3] = {}, shadow[10] = {};
    uint8_t fresh = 1, dirty = 0, fault = 0;

    void reset() { *this = M666Sequencer(); }
    uint8_t status() const { return fault ? 0x40 : duration ? 0x80 : 0; }
    void cpuWrite(uint16_t a) {
        if (!fresh && ((a >= 0x41a0 && a <= 0x41a8) || a == 0x4080)) dirty = 1;
    }
    static bool audioPort(int a) {
        return (a >= 0x4040 && a <= 0x408a) || (a >= 0x41a0 && a <= 0x41ec);
    }
    template<class Writer> void advance(unsigned cycles, Writer write) {
        if (!duration) return;
        elapsed = uint16_t(elapsed + cycles);
        while (cursor < count && cursor < Capacity && events[cursor].due <= elapsed) {
            const Event &e = events[cursor++];
            if (audioPort(e.addr)) write(e.addr, e.value);
        }
        if (elapsed >= duration) duration = 0;
    }

    // upper points at the 3.75 MiB PRG window at offset $400000.
    void tick(const uint8_t *upper, uint8_t bank) {
        if (status()) return;
        if (!upper || (fresh && bank >= 240)) { fault = 1; return; }
        elapsed = cursor = count = 0;
        // Match the RC666 reference model with a 20-clock memory response.
        int t = -1;
        uint32_t pc = 0;
        auto get = [&]() {
            t += 21;
            if (pc >= 0x3c0000) { fault = 1; return 0; }
            int b = upper[pc];
            pc = (pc & 0x3fc000) | ((pc + 1) & 0x3fff);
            return b;
        };
        auto emit = [&](int a, int v) {
            if (count >= Capacity || !audioPort(a)) { fault = 1; return; }
            t = ((t + 2) / 28 + 1) * 28 - 1;
            Event &e = events[count++];
            e.due = uint16_t((t + 1) / 28);
            e.addr = uint16_t(a);
            e.value = uint8_t(v);
            if ((a >= 0x41a0 && a <= 0x41a8) || a == 0x4080) {
                int i = a == 0x4080 ? 9 : a - 0x41a0;
                shadow[i] = uint8_t(v);
                written |= uint16_t(1 << i);
            }
        };
        if (dirty) {
            for (int i = 0; i < 10; ++i) {
                if (written & (1 << i)) emit(i == 9 ? 0x4080 : 0x41a0 + i, shadow[i]);
                else ++t;
            }
            dirty = 0;
        }
        static const uint8_t n163[] = {
            0x78,0x7a,0x7c,0x7f,0x70,0x72,0x74,0x77,
            0x68,0x6a,0x6c,0x6f,0x60,0x62,0x64,0x67
        };
        static const uint8_t shortAddr[] = {
            0x5f,0x57,0x4f,0x47,0x58, 0,2,4,8,9,10, 0,2,3,4,6,7
        };
        for (int lane = 0; lane < 3; ++lane) {
            if (fresh) {
                int p = (bank << 14) + 0x15 - lane;
                pc = upper[p] | ((upper[p+8] & 63) << 8) | (upper[p+16] << 14);
                t += 63;
            } else if (delay[lane]) {
                --delay[lane];
                t += 2;
                continue;
            } else pc = pos[lane];
            for (;;) {
                if (fault || t >= 65535) { fault = 1; return; }
                ++t;
                int d = get(), c = d & 127;
                if (d >= 0x40 && d <= 0x7a) {
                    delay[lane] = uint8_t(d - 0x40);
                    ++t;
                    break;
                }
                if (d >= 0xc0 || d == 0x7b || d == 0x7c || d == 0x7d || d == 0x7f) {
                    int target, length;
                    if (d == 0x7b) {
                        int id = get();
                        if (fault) return;
                        int p = (pc & 0x3fc000) + 0x580 + id;
                        target = upper[p] | ((upper[p+48] & 63) << 8) | (upper[p+96] << 14);
                        length = upper[p+144];
                        t += 85; // next iteration already counts FETCH
                    } else {
                        int lo = get();
                        int hi = get();
                        int b = d >= 0xe0 || d == 0x7d || d == 0x7f ? get() : int(pc >> 14);
                        target = lo | ((hi & 63) << 8) | (b << 14);
                        if (d == 0x7f) { pc = target; ++t; continue; }
                        length = d >= 0xc0 ? d & 31 : get();
                        t += 2;
                    }
                    link[lane] = pc;
                    left[lane] = uint8_t(length + 1);
                    pc = target;
                    continue;
                }
                if (c >= 0x26 && c <= 0x29) {
                    ++t;
                    for (int j = 0; j < 3; ++j) {
                        emit(0x41b0, 0x79 - (c - 0x26) * 8 + j * 2);
                        emit(0x41b1, 0);
                    }
                } else {
                    int dest, n = 1;
                    if (c < 8) dest = 0x41a6 - 3 * lane + c;
                    else if (c == 8 || c == 0x1a || (c >= 0x0a && c <= 0x19) || (c >= 0x2f && c <= 0x33)) {
                        int i = c == 8 || c == 0x1a ? get() : c < 0x1a ? n163[c-10] : shortAddr[c-0x2f];
                        emit(0x41b0, c == 0x1a ? i | 128 : i);
                        dest = 0x41b1;
                    } else if (c == 9 || c == 0x1b || (c >= 0x1c && c <= 0x25)) {
                        dest = 0x4040 + (c == 9 || c == 0x1b ? get() : c == 0x1c ? 0x40 : c + 0x25);
                    } else if (c == 0x2a || (c >= 0x34 && c <= 0x39)) {
                        emit(0x41b3, c == 0x2a ? get() : shortAddr[c-0x2f]);
                        dest = 0x41b4;
                    } else if (c == 0x2b || (c >= 0x3a && c <= 0x3f)) {
                        dest = 0x41b8 + (c == 0x2b ? get() : shortAddr[c-0x2f]);
                    } else { fault = 1; return; }
                    if (c == 0x1b) ++t;
                    if (c == 0x1a || c == 0x1b) n = get();
                    do {
                        emit(dest, get());
                        if (c == 0x1b && dest != 0x4088) --dest;
                        ++t;
                    } while (--n > 0);
                    --t;
                }
                if (d & 128) { ++t; break; }
            }
            pos[lane] = left[lane] == 1 ? link[lane] : pc;
            if (left[lane]) --left[lane];
            t += 2;
        }
        if (fault || t >= 65535) { fault = 1; return; }
        fresh = 0;
        duration = uint16_t((t + 29) / 28);
    }
};
