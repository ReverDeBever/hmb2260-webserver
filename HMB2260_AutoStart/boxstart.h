// Starts Linux on an HMB2260 that is waiting at the CFE> prompt.
// No Arduino code in here, so linux/test-esp32.cpp can run it on a PC against the real loader.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// What the start-up code needs from the outside world
struct BoxPort {
  virtual void setBaud(uint32_t baud) = 0;            // waits until everything is sent first
  virtual void send(const char *data, size_t n) = 0;  // may block while the buffer is full
  virtual void flush() = 0;                           // wait until everything is sent
  virtual int read() = 0;                             // next character, or -1
  virtual uint32_t now() = 0;                         // milliseconds
  virtual void rest() = 0;                            // give other tasks a moment
  virtual void log(const char *text) = 0;
};

class BoxStart {
 public:
  BoxStart(BoxPort &port, const char *srec, const uint8_t *image, uint32_t size, uint32_t crc)
      : p(port), srec(srec), image(image), size(size), crc(crc), lines((size + CHUNK - 1) / CHUNK) {}

  // Returns true once the box has accepted the image and is starting it.
  bool run() {
    static const uint8_t divisors[] = {5, 11, SAFE};  // about 1 Mbaud, 460800, 115200
    char text[80];
    uint32_t started = p.now();

    acked = 0;
    p.log("sending the loader");
    p.send("boot -srec -nz uart0:loader\r", 28);
    if (waitFor("Loading", 3000)) {
      pause(500);
      for (const char *s = srec; *s;) {
        const char *end = strchr(s, '\n');
        p.send(s, end - s);
        p.send("\r", 1);
        p.flush();
        pause(8);
        s = end + 1;
      }
      if (!waitFor("HMBLOADER READY", 8000)) return fail("the loader did not start");
    } else if (loaderIsWaiting()) {
      p.log("continuing an interrupted transfer");
    } else {
      return fail("the box did not react to the boot command");
    }

    for (uint8_t div : divisors) {
      if (div != SAFE && !changeSpeed(div)) continue;
      snprintf(text, sizeof text, "sending Linux at %lu baud", (unsigned long)baudOf(div));
      p.log(text);
      if (transfer(div) && finish()) {
        snprintf(text, sizeof text, "Linux sent in %lu s", (unsigned long)((p.now() - started) / 1000));
        p.log(text);
        return true;
      }
      // The loader returns to 115200 by itself after 3 seconds without a valid line
      p.setBaud(baudOf(SAFE));
      p.log("that speed failed");
      if (div != SAFE) pause(3500);
    }
    return fail("Linux could not be sent");
  }

 private:
  static const uint32_t CHUNK = 138;
  static const uint32_t WINDOW = 24;  // lines on their way; the loader confirms every 8
  static const uint8_t SAFE = 44;

  BoxPort &p;
  const char *srec;
  const uint8_t *image;
  uint32_t size, crc, lines, acked = 0;
  char in[64];
  size_t inLen = 0;

  static uint32_t baudOf(uint8_t div) { return div == SAFE ? 115200 : 81000000u / 16 / div; }

  bool fail(const char *why) {
    p.log(why);
    return false;
  }

  void pause(uint32_t ms) {
    for (uint32_t t = p.now(); p.now() - t < ms;) p.rest();
  }

  static bool endsWith(const char *text, size_t have, const char *what) {
    size_t n = what ? strlen(what) : 0;
    return n && have >= n && !memcmp(text + have - n, what, n);
  }

  // Wait for a text from the box, or for another one that means the same
  bool waitFor(const char *what, uint32_t ms, const char *orElse = nullptr) {
    size_t have = 0;
    char last[32];
    for (uint32_t t = p.now(); p.now() - t < ms;) {
      int c = p.read();
      if (c < 0) {
        p.rest();
        continue;
      }
      if (have == sizeof last) memmove(last, last + 1, --have);
      last[have++] = (char)c;
      if (endsWith(last, have, what) || endsWith(last, have, orElse)) return true;
    }
    return false;
  }

  static uint32_t crc32(const uint8_t *d, size_t n, uint32_t before = 0) {
    uint32_t c = ~before;
    while (n--) {
      c ^= *d++;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
  }

  // Returns the first character of a complete reply line (A, N, B or K), or 0.
  char reply(uint32_t *value) {
    int c;
    while ((c = p.read()) >= 0) {
      if (c != '\n') {
        if (inLen < sizeof in - 1) in[inLen++] = (char)c;
        continue;
      }
      in[inLen] = 0;
      size_t n = inLen;
      inLen = 0;
      if (n == 1 && in[0] == 'K') return 'K';
      unsigned v;
      if (n == 5 && strchr("ANB", in[0]) && strspn(in + 1, "0123456789ABCDEF") == 4 && sscanf(in + 1, "%4X", &v) == 1) {
        *value = v;
        return in[0];
      }
    }
    return 0;
  }

  // Is our loader already running, left over from an earlier attempt?
  bool loaderIsWaiting() {
    uint32_t v;
    inLen = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
      p.send("\rG000000000000\r", 15);
      for (uint32_t t = p.now(); p.now() - t < 1500;) {
        if (reply(&v) == 'N' && v <= lines) {
          acked = v;
          return true;
        }
        p.rest();
      }
    }
    return false;
  }

  bool changeSpeed(uint8_t div) {
    char digits[8], line[24];
    uint32_t v;
    snprintf(digits, sizeof digits, "%04X", div);
    int n = snprintf(line, sizeof line, "\rB%s%08lX\r", digits, (unsigned long)crc32((const uint8_t *)digits, 4));
    inLen = 0;
    p.send(line, n);
    for (uint32_t t = p.now(); p.now() - t < 500;) {
      if (reply(&v) == 'B' && v == div) {
        p.setBaud(baudOf(div));
        pause(20);
        inLen = 0;
        return true;
      }
      p.rest();
    }
    pause(3500);  // it may have changed speed while its answer got lost
    return false;
  }

  void sendLine(uint32_t seq) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *d = image + seq * CHUNK;
    uint32_t len = size - seq * CHUNK;
    char out[220];
    if (len > CHUNK) len = CHUNK;
    // The checksum covers the number too, or a damaged number could misplace the data
    snprintf(out, sizeof out, "L%04lX", (unsigned long)seq);
    int n = 5 + snprintf(out + 5, sizeof out - 5, "%08lX", (unsigned long)crc32(d, len, crc32((const uint8_t *)out + 1, 4)));
    for (uint32_t i = 0; i < len; i += 3) {
      uint32_t left = len - i;
      uint32_t v = d[i] << 16 | (left > 1 ? d[i + 1] << 8 : 0) | (left > 2 ? d[i + 2] : 0);
      out[n++] = b64[v >> 18];
      out[n++] = b64[v >> 12 & 63];
      out[n++] = left > 1 ? b64[v >> 6 & 63] : '=';
      out[n++] = left > 2 ? b64[v & 63] : '=';
    }
    out[n++] = '\r';
    p.send(out, n);
  }

  // Send all lines from `acked` on. Gives up after 2.5 seconds without progress.
  bool transfer(uint8_t div) {
    const uint32_t patience = div == SAFE ? 700 : 150;
    uint32_t next = acked, progress = p.now(), asked = progress, v, shown = acked * 4 / lines;
    while (acked < lines) {
      if (next < lines && next < acked + WINDOW) {
        sendLine(next++);
      } else {
        p.rest();
      }
      char r = reply(&v);
      if ((r == 'A' || r == 'N') && v >= acked && v <= lines) {
        if (v > acked) progress = p.now();
        acked = v;
        asked = p.now();
        if (r == 'N') next = v;
        if (next < v) next = v;
        if (acked * 4 / lines > shown) {
          char text[32];
          shown = acked * 4 / lines;
          snprintf(text, sizeof text, "%lu%%", (unsigned long)shown * 25);
          p.log(text);
        }
      }
      if (p.now() - progress > 2500) return false;
      if (p.now() - asked > patience) {  // ask which line the loader expects
        p.send("\rG000000000000\r", 15);
        asked = p.now();
      }
    }
    return true;
  }

  bool finish() {
    char line[24];
    uint32_t v;
    int n = snprintf(line, sizeof line, "\rG%04lX%08lX\r", (unsigned long)lines, (unsigned long)crc);
    for (int attempt = 0; attempt < 4; attempt++) {
      p.send(line, n);
      p.flush();
      for (uint32_t t = p.now(); p.now() - t < 400;) {
        if (reply(&v) == 'K') {
          p.setBaud(baudOf(SAFE));
          return waitFor("Image received", 6000, "[    ");  // or a kernel message, if that got damaged
        }
        p.rest();
      }
    }
    p.setBaud(baudOf(SAFE));  // perhaps only the answer got lost
    return waitFor("[    ", 6000);  // kernel messages start like this
  }
};
