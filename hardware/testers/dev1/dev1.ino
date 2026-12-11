#include <SPI.h>
#include <LoRa.h>

// ============================================================================
// Device role -- the ONLY lines that differ between dev1.ino and dev2.ino
// ============================================================================
#define DEVICE_NAME "DEV1"
#define START_TALKING true      // dev1: true (talks first), dev2: false (listens first)
#define LISTEN_TIMEOUT_MS 5000  // Resend if no answer in this time. 0 = wait forever (use on dev2)

// ============================================================================
// Radio parameters (must be identical on both devices)
// ============================================================================
#define SERIAL_BAUD 115200
#define LORA_FREQ_HZ 915E6
#define LORA_TX_POWER_DBM 17
#define LORA_SYNC_WORD 0x12
#define LORA_SPREADING_F 7
#define LORA_BANDWIDTH_HZ 125E3
#define LORA_CODING_RATE 5

// ESP32 <-> RFM95 wiring
#define LORA_SCK_PIN 18
#define LORA_MISO_PIN 19
#define LORA_MOSI_PIN 23
#define LORA_NSS_PIN 5
#define LORA_RST_PIN 14
#define LORA_DIO0_PIN -1  // NOT wired: GPIO 2 is the built-in LED, and polling doesn't need DIO0

// LED & timing
#define LED_PIN 2              // Built-in LED (blinking = talking, off = listening)
#define LED_ACTIVE_LOW false
#define BLINK_INTERVAL_MS 80   // LED on/off time while talking
#define TALK_HOLD_MS 500       // Talking phase lasts at least this long, so the blink is visible
#define INITIAL_START_MS 3000  // Time for the other device to boot before dev1 talks
#define REPLY_BACKOFF_MS 600   // Pause after hearing a message, before answering

// The other device is deaf until its talking phase ends. Waiting longer than
// TALK_HOLD_MS before answering guarantees it is listening again.
static_assert(REPLY_BACKOFF_MS > TALK_HOLD_MS, "REPLY_BACKOFF_MS must exceed TALK_HOLD_MS");

// ============================================================================
// Shared state: written by the radio loop, read by the LED task
// ============================================================================
enum Phase { TALKING, LISTENING };
static volatile Phase phase = LISTENING;

static const char* const WORDS[] = {
  "PING_ALPHA", "TEST_FRAME", "RND_PULSE", "LINK_CHECK",
  "SLAVE_PROBE", "ECHO_BEAT", "PACKET_OK", "SYNC_TEST"
};
static const size_t NUM_WORDS = sizeof(WORDS) / sizeof(WORDS[0]);
static unsigned long seqCounter = 0;

static void setLed(bool on) {
  bool level = LED_ACTIVE_LOW ? !on : on;
  digitalWrite(LED_PIN, level ? HIGH : LOW);
}

// ============================================================================
// LED task (core 0): runs forever, purely a function of `phase`
//   TALKING   -> blink
//   LISTENING -> off (idle)
// ============================================================================
static void ledTask(void*) {
  bool on = false;
  unsigned long lastToggle = 0;
  for (;;) {
    if (phase == TALKING) {
      unsigned long now = millis();
      if (now - lastToggle >= BLINK_INTERVAL_MS) {
        on = !on;
        setLed(on);
        lastToggle = now;
      }
    } else {
      on = false;
      setLed(false);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// ============================================================================
// Radio (Arduino loop task, core 1): the only code that touches LoRa/SPI
// ============================================================================
static String buildMessage() {
  seqCounter++;
  return String(DEVICE_NAME) + "#" + String(seqCounter) + ":" +
         WORDS[random(0, NUM_WORDS)] + "-" + String(random(1000, 9999));
}

static void talk() {
  unsigned long start = millis();
  phase = TALKING;  // LED task starts blinking

  String msg = buildMessage();
  LoRa.beginPacket();
  LoRa.print(msg);
  LoRa.endPacket();  // blocking until sent
  Serial.print(F("["));
  Serial.print(DEVICE_NAME);
  Serial.print(F("][TX] "));
  Serial.println(msg);

  // Keep the talking phase long enough to see the blink
  unsigned long elapsed = millis() - start;
  if (elapsed < TALK_HOLD_MS) delay(TALK_HOLD_MS - elapsed);

  phase = LISTENING;  // LED task goes idle
}

// Returns true when a packet arrives (or false on timeout; 0 = never time out)
static bool listen(unsigned long timeoutMs) {
  unsigned long start = millis();
  while (timeoutMs == 0 || millis() - start < timeoutMs) {
    if (LoRa.parsePacket() > 0) {
      String incoming;
      while (LoRa.available()) incoming += (char)LoRa.read();
      Serial.print(F("["));
      Serial.print(DEVICE_NAME);
      Serial.print(F("][RX] "));
      Serial.print(incoming);
      Serial.print(F(" | RSSI: "));
      Serial.print(LoRa.packetRssi());
      Serial.print(F(" | SNR: "));
      Serial.println(LoRa.packetSnr());
      return true;
    }
    delay(1);
  }
  return false;
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  while (!Serial && millis() < 2000) {}

  pinMode(LED_PIN, OUTPUT);
  setLed(false);
  xTaskCreatePinnedToCore(ledTask, "led", 2048, NULL, 1, NULL, 0);

  randomSeed(analogRead(34) ^ micros());

  SPI.begin(LORA_SCK_PIN, LORA_MISO_PIN, LORA_MOSI_PIN, LORA_NSS_PIN);
  LoRa.setPins(LORA_NSS_PIN, LORA_RST_PIN, LORA_DIO0_PIN);

  if (!LoRa.begin(LORA_FREQ_HZ)) {
    Serial.print(F("["));
    Serial.print(DEVICE_NAME);
    Serial.println(F("][ERR] LoRa start failed! Check wiring/frequency."));
    while (true) delay(1000);
  }

  LoRa.setTxPower(LORA_TX_POWER_DBM);
  LoRa.setSyncWord(LORA_SYNC_WORD);
  LoRa.setSpreadingFactor(LORA_SPREADING_F);
  LoRa.setSignalBandwidth(LORA_BANDWIDTH_HZ);
  LoRa.setCodingRate4(LORA_CODING_RATE);

  Serial.print(F("["));
  Serial.print(DEVICE_NAME);
  Serial.println(START_TALKING ? F("] Ready. Starting in TALKING phase.")
                               : F("] Ready. Starting in LISTENING phase."));

  if (START_TALKING) delay(INITIAL_START_MS);  // LED stays idle while waiting
  phase = START_TALKING ? TALKING : LISTENING;
}

void loop() {
  if (phase == TALKING) {
    talk();  // ends by setting phase = LISTENING
  } else {
    if (listen(LISTEN_TIMEOUT_MS)) {
      delay(REPLY_BACKOFF_MS);
    } else {
      Serial.print(F("["));
      Serial.print(DEVICE_NAME);
      Serial.println(F("] No answer in time; talking again."));
    }
    phase = TALKING;
  }
}
