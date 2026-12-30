// Serial reader for the UART of an Arcadyan HMB2260 (KPN TV box), using an ESP32.
//
// Wiring (3.3V logic only):
//   HMB2260 TX  -> ESP32 GPIO16 (RX)
//   HMB2260 RX  -> ESP32 GPIO17 (TX)   optional, only needed to type to the box
//   HMB2260 GND -> ESP32 GND           required
//   Do NOT connect the box's VCC pin.
//
// Serial Monitor: 115200 baud, line ending "Newline".
//   !scan         try common baud rates (power-cycle the box while it runs)
//   !baud 57600   set the box baud rate by hand
//   anything else is sent to the box, followed by Enter

const int BOX_RX_PIN = 16;
const int BOX_TX_PIN = 17;
const uint32_t PC_BAUD = 115200;

const uint32_t SCAN_RATES[] = {115200, 57600, 38400, 19200, 9600};

uint32_t boxBaud = 115200;
String command;

void openBox(uint32_t baud) {
  Serial1.end();
  Serial1.setRxBufferSize(8192);  // boot logs arrive in large bursts
  Serial1.begin(baud, SERIAL_8N1, BOX_RX_PIN, BOX_TX_PIN);
  boxBaud = baud;
}

// Listen at one rate and return the percentage of readable characters,
// or -1 if (almost) nothing arrived.
int scoreRate(uint32_t baud) {
  openBox(baud);
  uint32_t total = 0, readable = 0;
  uint32_t start = millis();
  while (millis() - start < 4000) {
    while (Serial1.available()) {
      int c = Serial1.read();
      total++;
      if ((c >= 32 && c < 127) || c == '\r' || c == '\n' || c == '\t' || c == 27) readable++;
    }
    delay(1);
  }
  return total < 20 ? -1 : (int)(readable * 100 / total);
}

void scan() {
  uint32_t previous = boxBaud;
  uint32_t best = 0;
  int bestScore = 0;

  Serial.println("\n[scan] Power-cycle the box now so it keeps printing...");
  for (uint32_t rate : SCAN_RATES) {
    int score = scoreRate(rate);
    if (score < 0) {
      Serial.printf("[scan] %u: no data\n", (unsigned)rate);
    } else {
      Serial.printf("[scan] %u: %d%% readable\n", (unsigned)rate, score);
      if (score > bestScore) {
        bestScore = score;
        best = rate;
      }
    }
  }

  if (bestScore >= 90) {
    openBox(best);
    Serial.printf("[scan] using %u baud\n", (unsigned)best);
  } else {
    openBox(previous);
    Serial.println("[scan] no clear match. Check TX/GND wiring and try again.");
  }
}

void handleLine(const String &line) {
  if (line == "!scan") {
    scan();
  } else if (line.startsWith("!baud ")) {
    long baud = line.substring(6).toInt();
    if (baud >= 300 && baud <= 921600) {
      openBox(baud);
      Serial.printf("\n[baud] now %ld\n", baud);
    } else {
      Serial.println("\n[baud] invalid value");
    }
  } else {
    Serial1.print(line);
    Serial1.print('\r');
  }
}

void setup() {
  Serial.setTxBufferSize(4096);
  Serial.begin(PC_BAUD);
  openBox(boxBaud);
  Serial.println("\nHMB2260 serial reader, box at 115200 baud. Commands: !scan, !baud <n>");
}

void loop() {
  // Box -> PC
  uint8_t buf[256];
  int n = Serial1.available();
  if (n > 0) {
    n = Serial1.read(buf, min(n, (int)sizeof(buf)));
    Serial.write(buf, n);
  }

  // PC -> box
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      handleLine(command);
      command = "";
    } else if (c != '\r' && command.length() < 200) {
      command += c;
    }
  }
}
