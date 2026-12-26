// The parts taken over from sd2snes_base must behave as they do there: both cores get
// the same SNES bus, SPI commands and SD card data, and every pin has to match on every
// clock. Left out: DAC pins, GETSTATUS bit 6 (its meaning changed), BS-X, S-RTC and the
// commands of the parts that are gone.
#include "Vbase.h"
#include "Vsnesamp.h"
#include "bench.h"

int main(int argc, char **argv) {
  int seed = argc > 1 ? atoi(argv[1]) : 1; long clocks = argc > 2 ? atol(argv[2]) : 600000;
  std::mt19937 rng(seed); auto rnd = [&](int n) { return (int)(rng() % n); };
  static Core<Vbase> a; static Core<Vsnesamp> b; Pins p; Spi spi; spi.half = seed & 1 ? 64 : 73.14;
  double t = rnd(64), sysph = 0;
  static int rxdummy; int bad = 0; long reads = 0, writes = 0, driven = 0, msgs = 0, romwr = 0; bool stale = false, loads = false; // the last status byte stays in the output register until a read replaces it

  // SNES bus cycle
  int phase = 0, low = 0, high = 0, kind = 0, bdelay = 0; uint32_t naddr = 0; int hook = 0;
  static const int special[] = {0x2000, 0x2001, 0x2002, 0x2004, 0x2005, 0x2006, 0x2007, 0x2020, 0x2021, 0x2022, 0x202f, 0x2a00, 0x2a1f, 0x2a59, 0x2a5e, 0x2a6c,
                                0x2bb2, 0x2bf2, 0x2c00, 0x2c01, 0x2dff, 0x4016, 0x4200, 0x4210, 0x4218, 0x4219, 0x2100, 0x420b, 0x420c, 0xffea, 0xffeb, 0xffee, 0xffef, 0xfffc, 0xfffd, 0x6000, 0x7fff};
  // Bus cycles in a fixed order: an interrupt with the vector fetch that starts the in-game
  // hook, some of the hook's accesses, and its way out through the vector again.
  struct Cyc { int kind; uint32_t addr; int data; };
  std::deque<Cyc> script; int sdata = -1; long hooks = 0;
  auto interrupt = [&] {
    uint32_t v = rnd(4) ? 0xffea : 0xffee; int sp = 0x100 + 8 + rnd(240);
    for(int i = 0; i < 4; i++) script.push_back({12, (uint32_t)(sp - i), -1});
    script.push_back({0, v, -1});
    if(!rnd(6)) script.push_back({17, 0x7e2000u + rnd(256), -1}); // HDMA in between
    script.push_back({0, v + 1, -1});
    int n = rnd(60);
    for(int i = 0; i < n; i++) {
      static const int a[] = {0x2a10, 0x2a11, 0x2a1f, 0x2a59, 0x2a5e, 0x2a6c, 0x2a6b, 0x2bf0, 0x2bf2, 0x2c00, 0x2c01, 0x2a00, 0x4218, 0x4219, 0x4210};
      int x = rnd(10);
      uint32_t ad = x < 6 ? a[rnd(15)] : x == 6 ? 0x2a00 + rnd(0x400) : x == 7 ? 0xc00000 | (rng() & 0x3fffff) : x == 8 ? 0x2020 + rnd(16) : rng() & 0xffffff;
      static const int cm[] = {0x82, 0x83, 0x82, 0, 1};
      script.push_back({rnd(3) ? 0 : 12, ad, (ad & 0xffff) == 0x2a00 ? cm[rnd(5)] : -1});
    }
    if(!rnd(8)) script.push_back({12, 0x2bf6, rnd(2)}); // the savestate handler's exit vector
    script.push_back({12, 0x2bfd, 0});
    for(int i = 0; i < 3; i++) script.push_back({0, 0x2bfau + i, -1});
    script.push_back({0, v, -1}); script.push_back({0, v + 1, -1});
    hooks++;
  };
  auto newcycle = [&] {
    if(script.empty() && !rnd(150)) interrupt();
    sdata = -1;
    if(!script.empty()) {
      low = 11 + rnd(5); high = 12 + rnd(14); phase = 0;
      kind = script.front().kind; naddr = script.front().addr; sdata = script.front().data; script.pop_front(); return;
    }
    low = 11 + rnd(5); high = rnd(3) ? 12 + rnd(4) : 22 + rnd(3); kind = rnd(20); // 0-11 read, 12-15 write, 16 internal, 17-19 DMA
    int r = rnd(10);
    if(hook) { naddr = (naddr & 0xff0000) | ((naddr + 1) & 0xffff); hook--; kind = 0; }
    else if(r < 4) naddr = (naddr & 0xff0000) | ((naddr + 1) & 0xffff);
    else if(r < 7) naddr = (rnd(2) ? 0 : rnd(4) << 22 | rnd(64) << 16) | special[rnd(sizeof special / sizeof *special)];
    else naddr = rng() & 0xffffff;
    if(!rnd(60)) { naddr = rnd(2) ? 0x00ffea : 0x00ffee; hook = 1 + rnd(3); }
    phase = 0;
  };
  newcycle();
  auto romsel = [](uint32_t x) { int bk = x >> 16; if(bk == 0x7e || bk == 0x7f) return 1; return (bk & 0x40) || (x & 0x8000) ? 0 : 1; };

  auto message = [&] {
    std::vector<Byte> m; auto w = [&](int v, bool rdy = false) { m.push_back({(uint8_t)v, 3 + rnd(6), rdy, nullptr, false}); };
    auto rd = [&](int v, bool rdy = false) { m.push_back({(uint8_t)v, 9 + rnd(6), rdy, &rxdummy, false}); };
    if(loads) stale = false;
    int what = rnd(18); loads = what == 1 || what == 2 || what == 10 || what == 14;
    if(what == 13) stale = true;
    switch(what) {
      case 0: w(0x00, true); w(rnd(256)); w(rnd(256)); w(rnd(256)); break;
      case 1: case 2: { w(0x88, true); int n = 1 + rnd(6); for(int i = 0; i < n; i++) rd(0xff, true); break; }
      case 3: case 4: { w(0x98, true); int n = 1 + rnd(6); for(int i = 0; i < n; i++) w(rnd(256), true); w(0, true); break; }
      case 5: { static const int mp[] = {0, 1, 2, 6, 7}; w(0x30 | mp[rnd(5)]); break; }
      case 6: w(0x10); w(rnd(2) ? 0x3f : 0x7f); w(0xff); w(0xff); break;
      case 7: if(rnd(2)) { w(0x20); w(0); w(rnd(2) ? 0x1f : 0); w(0xff); } else { w(0x21); w(rnd(256)); } break;
      case 8: w(0xd0); w(rnd(256)); w(rnd(4)); break;
      case 9: if(rnd(3) == 0) { int x = rnd(2) ? 0 : 0x3b2; w(0xd0); w(x & 255); w(x >> 8); spi.send(m); m.clear(); } // exe and map unlock registers
              w(0xd2); w(rnd(256)); w(0); break;
      case 10: w(0xd1); rd(0xff); rd(0xff); break;
      case 11: if(rnd(3)) { w(0xd3); w(7); w(0); w(0); w(0x08 | (rnd(3) ? 0 : rnd(256))); w(rnd(3) ? 0x07 : rnd(256) & 0xf7); } // hooks on, no holdoff
               else { w(0xd3); w(rnd(7)); w(rnd(4) ? 0 : rnd(256)); for(int i = 0; i < 3; i++) w(rnd(256)); }
               break;
      case 12: w(0xe0); w(rnd(64)); w(rnd(64)); w(0); break;
      case 13: w(0xf1); rd(0xff); rd(0xff); break;
      case 14: { static const int g[] = {0xf0, 0xf2, 0xf3, 0xf4, 0xfe, 0xff}; int c = g[rnd(6)]; w(c); for(int i = 0; i < 5; i++) rd(rnd(256)); break; }
      case 15: w(0xed); w(rnd(256) & 0xef); w(rnd(256) & 0xfb); break; // no BS base, no S-RTC
      case 16: w(rnd(2) ? 0xee : 0xe1); w(rnd(2)); break;
      case 17: w(0x40); w(0); break;
    }
    spi.send(m); msgs++;
  };

  for(long n = 0; n < clocks; n++) {
    // SNES pins change once per clock, a bit late like the real ones
    if(n > 3000) { // the SNES is off at first
      bool reset = (n / 150000) & 1 && n % 150000 < 110000 && n % 150000 > 4000 ? true : false; // and off again for more than 1 ms
      if(!reset) {
        phase++;
        if(phase == 1) { p.cpuclk = 0; p.rd = 1; p.wr = 1; p.pard = 1; }
        if(phase == 2) p.pawr = 1;
        if(phase == 3 + rnd(2) || phase == 5) { p.addr = naddr; p.romsel = romsel(naddr); p.pa = (naddr & 0xff00) == 0x2100 || (kind == 12 && naddr < 0x200) ? naddr & 255 : rnd(8) ? rnd(256) : 0x3f; }
        if(phase == low) { p.cpuclk = 1; bool bb = !(p.addr & 0x400000) && (p.addr & 0xff00) == 0x2100;
          if(kind < 12) { p.rd = 0; if(bb) p.pard = 0; reads++; } else if(kind < 16) { p.data = sdata >= 0 ? sdata : rnd(256); if(p.data == 0x85 && sdata < 0) p.data = 0x82; } // 0x85 would switch the hooks off for 10 s
          else if(kind == 17) { p.rd = 0; p.pawr = 0; } else if(kind == 18) p.pard = 0; }
        if(phase == low + 2 && kind >= 12 && kind < 16) { p.wr = 0; if(!(p.addr & 0x400000) && (p.addr & 0xff00) == 0x2100) p.pawr = 0; writes++; }
        if(phase == low + 3 && kind == 18) p.wr = 0;
        if(phase == low + 5 && (kind < 12 || kind > 16)) p.data = rnd(256);
        if(phase >= low + high) newcycle();
      } else p.cpuclk = 0;
    }
    sysph += 21477272.7 / 96e6; if(sysph >= 1) sysph -= 1; p.sysclk = sysph < .5;
    if(!rnd(3)) p.sd = rnd(16);
    if(spi.idle() && !spi.ending && !rnd(60)) message();
    for(int u = 0; u < 64; u += 2) {
      bool ch = false;
      if(u == 0) { a.d.CLKIN = b.d.CLKIN = 1; ch = true; }
      if(u == 32) { a.d.CLKIN = b.d.CLKIN = 0; ch = true; }
      if(!spi.ending && spi.step(t, p, 1, a.d.MCU_RDY && b.d.MCU_RDY)) ch = true;
      if(spi.finish(t, p)) ch = true;
      if(ch) {
        a.set(p); b.set(p); a.eval(); b.eval();
#define SAME(x) if(a.d.x != b.d.x) { printf("seed %d, clock %ld: " #x " base %llx, here %llx (addr %06x rd %d wr %d)\n", seed, n, (unsigned long long)a.d.x, (unsigned long long)b.d.x, p.addr, p.rd, p.wr); bad++; }
        SAME(SNES_DATA__en) SAME(SNES_DATABUS_OE) SAME(SNES_DATABUS_DIR) SAME(SNES_IRQ)
        SAME(ROM_ADDR) SAME(ROM_1CE) SAME(ROM_2CE) SAME(ROM_ZZ) SAME(ROM_OE) SAME(ROM_WE) SAME(ROM_BHE) SAME(ROM_BLE) SAME(ROM_DATA__en)
        SAME(RAM_WE) SAME(RAM_OE) SAME(RAM_ADDR) SAME(MCU_RDY) SAME(SD_CLK__en) SAME(SPI_MISO__en) SAME(SD_CMD__en)
        if((a.d.SNES_DATA__out ^ b.d.SNES_DATA__out) & a.d.SNES_DATA__en) SAME(SNES_DATA__out)
        if((a.d.ROM_DATA__out ^ b.d.ROM_DATA__out) & a.d.ROM_DATA__en) SAME(ROM_DATA__out)
        if(a.d.SD_CLK__en) SAME(SD_CLK__out)
        if(a.d.SPI_MISO__en && !(stale && spi.bit == (spi.high ? 7 : 6))) SAME(SPI_MISO__out)
        if(bad > 5) return 1;
        driven += a.d.SNES_DATA__en != 0; romwr += !a.d.ROM_WE;
      }
      t += 2;
    }
  }
  printf("seed %d: %ld clocks, %ld SNES reads, %ld writes, %ld interrupts, %ld SPI messages, SNES bus driven at %ld and ROM written at %ld points: %s\n",
         seed, clocks, reads, writes, hooks, msgs, driven, romwr, bad ? "FAILED" : "same");
  return bad != 0;
}
