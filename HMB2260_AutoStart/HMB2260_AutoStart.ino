// Starts Linux with the web server on an HMB2260 (KPN TV box) after every power-up,
// and still works as a serial reader. Linux is stored in this ESP32 (payload.h).
// The box itself is never written to: everything goes into its memory.
//
// Wiring (3.3V logic only):
//   HMB2260 TX  -> ESP32 GPIO16
//   HMB2260 RX  -> ESP32 GPIO17
//   HMB2260 GND -> ESP32 GND
//
// Board: ESP32 Dev Module, Tools > Partition Scheme > "Huge APP".
// Serial Monitor: 115200 baud, line ending "Newline".
//   !stop   do not start Linux automatically (until the ESP32 restarts)
//   !boot   start Linux now (box must be at CFE>)
//   !c      Ctrl+C: stop the command that is running on the box
//   anything else is sent to the box, followed by Enter

#include "boxstart.h"
#include "payload.h"

const int BOX_RX_PIN = 16;
const int BOX_TX_PIN = 17;

bool automatic = true;   // cleared by !stop
bool armed = true;       // start at the next CFE> prompt
int nudges = 0;          // times we pressed Enter to see whether the box is at CFE>
int failures = 0;
uint32_t lastHeard = 0;  // last character from the box
uint32_t promptAt = 0;   // when CFE> appeared, 0 = not at the prompt
bool loaderWaiting = false;  // our loader answered: a transfer was interrupted
String tail;             // last characters from the box
String command;

struct EspPort : BoxPort {
  void setBaud(uint32_t baud) override {
    Serial1.flush();
    Serial1.updateBaudRate(baud);
  }
  void send(const char *data, size_t n) override { Serial1.write((const uint8_t *)data, n); }
  void flush() override { Serial1.flush(); }
  int read() override { return Serial1.read(); }
  uint32_t now() override { return millis(); }
  void rest() override { delay(1); }
  void log(const char *text) override { Serial.printf("[autostart] %s\n", text); }
} port;

void startLinux() {
  BoxStart start(port, LOADER_SREC, (const uint8_t *)IMAGE, IMAGE_SIZE, IMAGE_CRC);
  Serial.println();
  promptAt = 0;
  loaderWaiting = false;
  tail = "";
  nudges = 0;
  if (start.run()) {
    armed = false;  // until the box restarts
    failures = 0;
  } else {
    armed = ++failures < 5;
    Serial.println(armed ? "[autostart] will try again" : "[autostart] giving up; power-cycle the box or type !boot");
  }
  lastHeard = millis();
}

void handleCommand() {
  if (command == "!stop") {
    automatic = false;
    promptAt = 0;
    Serial.println("\n[autostart] off until the ESP32 restarts");
  } else if (command == "!boot") {
    startLinux();
  } else if (command == "!c") {
    Serial1.write(3);
  } else {
    Serial1.print(command);
    Serial1.print('\r');
  }
}

void setup() {
  Serial.setTxBufferSize(4096);
  Serial.begin(115200);
  Serial1.setRxBufferSize(8192);
  Serial1.setTxBufferSize(1024);
  Serial1.begin(115200, SERIAL_8N1, BOX_RX_PIN, BOX_TX_PIN);
  Serial.printf("\nHMB2260 autostart, Linux image %lu KB. Commands: !stop, !boot, !c (= Ctrl+C)\n", (unsigned long)IMAGE_SIZE / 1024);
  lastHeard = millis();
}

void loop() {
  // Box -> PC, watching for the prompt
  int c;
  while ((c = Serial1.read()) >= 0) {
    Serial.write((uint8_t)c);
    lastHeard = millis();
    tail += (char)c;
    if (tail.length() > 40) tail.remove(0, tail.length() - 20);
    if (tail.endsWith("CFE initialized")) {  // the box has just started
      armed = true;
      nudges = failures = 0;
    }
    promptAt = tail.endsWith("CFE> ") ? (millis() | 1) : 0;
    int n = tail.length();
    if (n >= 6 && c == '\n' && tail[n - 6] == 'N' && strspn(tail.c_str() + n - 5, "0123456789ABCDEF") == 4) loaderWaiting = true;
  }

  if (automatic && armed) {
    // Two quiet seconds at the prompt leave time to type !stop
    if (loaderWaiting || (promptAt && millis() - promptAt > 2000)) {
      startLinux();
    } else if (!promptAt && nudges < 5 && millis() - lastHeard > 5000) {
      // The box may have been at the prompt before we started. Linux ignores an empty line.
      // The third time, ask whether our loader is waiting for the rest of a transfer.
      Serial1.print(++nudges == 3 ? "\rG000000000000\r" : "\r");
      lastHeard = millis();
    }
  }

  // PC -> box
  while (Serial.available()) {
    char k = Serial.read();
    if (k == '\n') {
      handleCommand();
      command = "";
    } else if (k != '\r' && command.length() < 200) {
      command += k;
    }
  }
  delay(1);
}
