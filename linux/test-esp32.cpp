/*
 * PC-side test: the ESP32's start-up code (boxstart.h) talks to the box's loader code
 * (loader.c) over a simulated serial line with speeds, delays and errors.
 */
#include <stdlib.h>
#include <deque>
#include <string>
#include "../HMB2260_AutoStart/boxstart.h"
#include "../HMB2260_AutoStart/payload.h"
extern "C" {
#include "loader.c"
}

struct Sim : BoxPort {
  struct Byte { double at; uint8_t c; double baud; };
  std::deque<Byte> toBox, toEsp;
  double t = 0, espBaud = 115200, boxBaud = 115200, espFree = 0, boxFree = 0;  // time in ms
  int maxGoodBaud = 2000000, errorsPer100k = 0;
  bool loseSpeedReply = false, loseK = false, unplug = false;
  double unplugAt = 1e18, plugAt = 0;  // cable pulled for a while
  enum { CFE, LOADING, LOADER, DONE, DEAD } state = CFE;
  std::string line, srecSeen, logText;
  link l{};
  double readyAt = 0;

  Sim() {
    crc_init();
    l.rx.buf = (u8 *)calloc(1, 1 << 24);
    l.rx.max = 1 << 24;
    l.div = DIV_SAFE;
    l.limit = 3000;
  }
  ~Sim() { free(l.rx.buf); }

  static bool near(double a, double b) { return a / b > 0.97 && a / b < 1.03; }

  void boxSay(const std::string &s) {
    for (char c : s) {
      boxFree = (boxFree > t ? boxFree : t) + 10000.0 / boxBaud;
      toEsp.push_back({boxFree, (uint8_t)c, boxBaud});
    }
  }

  void boxGets(uint8_t c) {
    if (state == CFE || state == LOADING) {
      if (c != '\r') { line += (char)c; return; }
      if (state == CFE && line == "boot -srec -nz uart0:loader") { state = LOADING; boxSay("Loader:srec\r\nLoading: "); }
      else if (state == LOADING) {
        srecSeen += line + "\n";
        if (line.substr(0, 2) == "S7") {
          if (srecSeen != LOADER_SREC) { state = DEAD; }
          else { state = LOADER; boxSay("Starting program\r\n\r\nHMBLOADER READY\r\n"); }
        }
      }
      line.clear();
    } else if (state == LOADER) {
      char reply[8];
      int done = link_char(&l, (char)c, (u32)t, reply);
      std::string r = reply;
      if (r[0] == 'B' && loseSpeedReply) { r = ""; loseSpeedReply = false; }
      if (r[0] == 'K' && loseK) r = "";
      if (!r.empty()) boxSay(r);
      sync();
      if (done) { state = DONE; boxFree += 100; boxSay("Image received, unpacking\r\nStarting Linux\r\n");
        for (int i = 0; i < 900; i++) boxSay("[    0.123456] some kernel message here\r\n"); }
    }
  }
  void sync() {
    double b = l.div == DIV_SAFE ? 115057 : 81e6 / 16 / l.div;
    if (b != boxBaud) boxBaud = b;
  }

  // One byte travels over the wire: wrong speed or a bad line turns it into noise
  bool travel(Byte &b, double receiver) {
    if (!near(b.baud, receiver) || b.baud > maxGoodBaud) b.c = rand();
    if (state >= LOADER && rand() % 100000 < errorsPer100k) { if (rand() & 1) return false; b.c ^= 1 << rand() % 8; }
    return true;
  }
  bool cut() { return unplug || (t > unplugAt && t < plugAt); }
  void advance(double ms) {
    double end = t + ms;
    while (!toBox.empty() && toBox.front().at <= end) {
      Byte b = toBox.front(); toBox.pop_front();
      t = b.at > t ? b.at : t;
      if (!cut() && travel(b, boxBaud)) boxGets(b.c);
    }
    t = end;
    if (state == LOADER) { link_idle(&l, (u32)t); sync(); }
  }

  void setBaud(uint32_t b) override { flush(); espBaud = b; }
  void send(const char *d, size_t n) override {
    while (n--) {
      espFree = (espFree > t ? espFree : t) + 10000.0 / espBaud;
      toBox.push_back({espFree, (uint8_t)*d++, espBaud});
      if (espFree - t > 1100 * 10000.0 / espBaud) advance(espFree - t - 1100 * 10000.0 / espBaud);
    }
  }
  void flush() override { if (espFree > t) advance(espFree - t); }
  int read() override {
    while (!toEsp.empty() && toEsp.front().at <= t) {
      Byte b = toEsp.front(); toEsp.pop_front();
      if (!cut() && travel(b, espBaud)) return b.c;
    }
    return -1;
  }
  uint32_t now() override { return (uint32_t)t; }
  void rest() override { advance(1); }
  void log(const char *s) override { logText += std::string(s) + "; "; }
};

static int bad = 0;
static void test(const char *name, bool expect, void (*setup)(Sim &)) {
  Sim s;
  srand(7);
  setup(s);
  BoxStart b(s, LOADER_SREC, (const uint8_t *)IMAGE, IMAGE_SIZE, IMAGE_CRC);
  bool ok = b.run();
  for (int i = 0; i < 4 && !ok && expect; i++) { s.advance(3000); ok = b.run(); }  // as the sketch does
  bool same = s.state == Sim::DONE && s.l.rx.len == IMAGE_SIZE && !memcmp(s.l.rx.buf, IMAGE, IMAGE_SIZE);
  bool pass = ok == expect && (!expect || same) && s.t < 600000;
  bad += !pass;
  printf("%s: %s (%.0f s)%s%s\n", pass ? "PASS" : "FAIL", name, s.t / 1000, pass ? "" : " log: ", pass ? "" : s.logText.c_str());
}

// One character in 1000 is damaged. Some of these starts may run out of attempts, but
// data must never end up in the wrong place: the loader could not recover from that.
static void manyBadLines() {
  int started = 0, misplaced = 0;
  for (int seed = 1; seed <= 60; seed++) {
    Sim s;
    srand(seed);
    s.errorsPer100k = 100;
    BoxStart b(s, LOADER_SREC, (const uint8_t *)IMAGE, IMAGE_SIZE, IMAGE_CRC);
    bool ok = b.run();
    for (int i = 0; i < 4 && !ok; i++) { s.advance(3000); ok = b.run(); }
    started += ok && s.state == Sim::DONE;
    misplaced += s.l.rx.len > IMAGE_SIZE || memcmp(s.l.rx.buf, IMAGE, s.l.rx.len);
  }
  bool pass = started >= 54 && !misplaced;
  bad += !pass;
  printf("%s: 60 very bad lines (%d started, %d with misplaced data)\n", pass ? "PASS" : "FAIL", started, misplaced);
}

int main() {
  test("clean line, full speed", true, [](Sim &) {});
  test("some errors on the line", true, [](Sim &s) { s.errorsPer100k = 20; });
  test("wiring too slow for 1 Mbaud", true, [](Sim &s) { s.maxGoodBaud = 500000; });
  test("wiring only good for 115200", true, [](Sim &s) { s.maxGoodBaud = 120000; });
  test("answer to speed change lost", true, [](Sim &s) { s.loseSpeedReply = true; });
  test("final confirmation lost", true, [](Sim &s) { s.loseK = true; });
  test("many errors on the line", true, [](Sim &s) { s.errorsPer100k = 100; });
  manyBadLines();
  test("cable out for 5 s halfway", true, [](Sim &s) { s.unplugAt = 15000; s.plugAt = 20000; });
  test("cable out for 30 s halfway", true, [](Sim &s) { s.unplugAt = 15000; s.plugAt = 45000; });
  test("box not connected: gives up", false, [](Sim &s) { s.unplug = true; });
  test("box hangs: gives up", false, [](Sim &s) { s.state = Sim::DEAD; });
  return bad != 0;
}
