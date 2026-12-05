#include <SPI.h>
#include <LoRa.h>

// ============================================================================
// Configurable Hardware & RFM95 Parameters (verify against your wiring/region)
// ============================================================================
#define SERIAL_BAUD 115200       // Serial monitor baud rate
#define LORA_FREQ_HZ 915E6       // Carrier frequency in Hz (915 MHz ISM)
#define LORA_TX_POWER_DBM 17     // TX power in dBm (typically 2 to 20 for RFM95)
#define LORA_SYNC_WORD 0x12      // Private sync word (0x12 = default; 0x34 = LoRaWAN)
#define LORA_SPREADING_F 7       // Spreading factor (SF7..SF12; higher = longer range, slower)
#define LORA_BANDWIDTH_HZ 125E3  // Signal bandwidth (e.g., 125E3, 250E3)
#define LORA_CODING_RATE 5       // Coding rate denominator (5 = 4/5 .. 8 = 4/8)

// ESP32 SPI & Control Pins for RFM95
#define LORA_SCK_PIN 18   // SPI Clock
#define LORA_MISO_PIN 19  // SPI Master In Slave Out
#define LORA_MOSI_PIN 23  // SPI Master Out Slave In
#define LORA_NSS_PIN 5    // SPI Chip Select (CS)
#define LORA_RST_PIN 14   // RFM95 Reset pin
#define LORA_DIO0_PIN 2   // RFM95 DIO0 (TX/RX done)

// Status LED & Timing Settings
#define LED_PIN 2               // Built-in LED pin (idle = LOW, blinking = transmitting)
#define LED_ACTIVE_LOW false    // Set to true if your built-in LED turns ON on LOW
#define BLINK_COUNT 3           // Number of blinks per transmitted packet
#define BLINK_INTERVAL_MS 80    // On/off delay per blink in ms
#define INITIAL_START_MS 2000   // Delay before sender transmits the first message
#define REPLY_BACKOFF_MS 300    // Short pause before replying to an incoming message
#define RX_POLL_WINDOW_MS 4000  // Max wait time for a reply before sending a new prompt

// ============================================================================
// Internal State & Random Message Pool
// ============================================================================
static const char* const RANDOM_MESSAGES[] = {
  "PING_ALPHA",
  "TEST_FRAME",
  "RND_PULSE",
  "LINK_CHECK",
  "SLAVE_PROBE",
  "ECHO_BEAT",
  "PACKET_OK",
  "SYNC_TEST"
};
static const size_t NUM_RANDOM_MESSAGES = sizeof(RANDOM_MESSAGES) / sizeof(RANDOM_MESSAGES[0]);

static unsigned long seqCounter = 0;

static void setLed(bool on) {
  bool level = LED_ACTIVE_LOW ? !on : on;
  digitalWrite(LED_PIN, level ? HIGH : LOW);
}

static void blinkWhileTalking(uint8_t blinks = BLINK_COUNT, uint16_t intervalMs = BLINK_INTERVAL_MS) {
  for (uint8_t i = 0; i < blinks; i++) {
    setLed(true);
    delay(intervalMs);
    setLed(false);
    delay(intervalMs);
  }
  setLed(false);  // Ensure idle state (LED off) when listening
}

static String buildRandomMessage() {
  seqCounter++;
  const char* word = RANDOM_MESSAGES[random(0, NUM_RANDOM_MESSAGES)];
  long code = random(1000, 9999);
  return String("SND#") + String(seqCounter) + ":" + word + "-" + String(code);
}

static void sendPacket(const String& payload) {
  // Blink LED to indicate active transmission ("talking")
  blinkWhileTalking();

  LoRa.beginPacket();
  LoRa.print(payload);
  LoRa.endPacket();  // Blocking TX; returns once packet is sent

  Serial.print(F("[SENDER][TX] "));
  Serial.println(payload);

  // Return immediately to idle listening state
  setLed(false);
}

static bool waitForReply(unsigned long timeoutMs) {
  unsigned long start = millis();
  setLed(false);  // Idle while listening

  while (millis() - start < timeoutMs) {
    int packetSize = LoRa.parsePacket();
    if (packetSize > 0) {
      String incoming = "";
      while (LoRa.available()) {
        incoming += (char)LoRa.read();
      }
      Serial.print(F("[SENDER][RX] "));
      Serial.print(incoming);
      Serial.print(F(" | RSSI: "));
      Serial.print(LoRa.packetRssi());
      Serial.print(F(" | SNR: "));
      Serial.println(LoRa.packetSnr());
      return true;
    }
    delay(10);
  }
  return false;
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  while (!Serial && millis() < 2000) {}

  pinMode(LED_PIN, OUTPUT);
  setLed(false);  // Idle at startup

  // Seed PRNG using ADC noise and micros
  randomSeed(analogRead(34) ^ micros());

  SPI.begin(LORA_SCK_PIN, LORA_MISO_PIN, LORA_MOSI_PIN, LORA_NSS_PIN);
  LoRa.setPins(LORA_NSS_PIN, LORA_RST_PIN, LORA_DIO0_PIN);

  if (!LoRa.begin(LORA_FREQ_HZ)) {
    Serial.println(F("[SENDER][ERR] Starting LoRa failed! Check wiring/frequency."));
    while (true) {
      delay(1000);
    }
  }

  LoRa.setTxPower(LORA_TX_POWER_DBM);
  LoRa.setSyncWord(LORA_SYNC_WORD);
  LoRa.setSpreadingFactor(LORA_SPREADING_F);
  LoRa.setSignalBandwidth(LORA_BANDWIDTH_HZ);
  LoRa.setCodingRate4(LORA_CODING_RATE);

  Serial.println(F("[SENDER] Ready at 915 MHz. Idle while listening; blinking on TX."));
  delay(INITIAL_START_MS);
  sendPacket(buildRandomMessage());
}

void loop() {
  bool gotReply = waitForReply(RX_POLL_WINDOW_MS);
  if (gotReply) {
    delay(REPLY_BACKOFF_MS);
  } else {
    Serial.println(F("[SENDER] No reply within window; sending fresh random message."));
  }
  sendPacket(buildRandomMessage());
}
