#include <SPI.h>
#include <RadioLib.h>

// ============================================================================
// Library: RadioLib (SX1276 class, which covers the RFM95)
// Device role -- the ONLY lines that differ between dev1.ino and dev2.ino
// ============================================================================
#define DEVICE_NAME "DEV2"
#define START_TALKING false     // dev1: true (talks first), dev2: false (listens first)
#define LISTEN_TIMEOUT_MS 0     // Resend if no answer in this time. 0 = wait forever (use on dev2)

// ============================================================================
// Radio setup: only the frequency is set. Everything else (bandwidth, spreading
// factor, coding rate, sync word, TX power, preamble) is the library's default.
// ============================================================================
#define SERIAL_BAUD 115200
#define LORA_FREQ_MHZ 915.0     // This library takes MHz (not Hz)

// ESP32 <-> RFM95 wiring
// SCK=18, MISO=19, MOSI=23 are the ESP32's default SPI pins, which RadioLib uses.
#define LORA_NSS_PIN 5
#define LORA_RST_PIN 14
#define LORA_DIO0_PIN 4  // MUST be wired: RadioLib watches it for TX/RX done. (Not GPIO 2: that's the LED.)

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

// Radio instance: (chip select, DIO0 interrupt, reset, DIO1 unused)
SX1276 radio = new Module(LORA_NSS_PIN, LORA_DIO0_PIN, LORA_RST_PIN, RADIOLIB_NC);

// ============================================================================
// Shared state
//   phase:  written by the radio loop, read by the LED task
//   rxFlag: set by the radio interrupt when a packet has arrived
// ============================================================================
enum Phase { TALKING, LISTENING };
static volatile Phase phase = LISTENING;
static volatile bool rxFlag = false;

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

// Interrupt handler: runs when the radio signals "packet received"
static void IRAM_ATTR onPacketReceived() {
  rxFlag = true;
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
// Radio (Arduino loop task, core 1): the only code that touches the radio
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
  int state = radio.transmit(msg);  // blocking until sent
  Serial.print(F("["));
  Serial.print(DEVICE_NAME);
  if (state == RADIOLIB_ERR_NONE) {
    Serial.print(F("][TX] "));
    Serial.println(msg);
  } else {
    Serial.print(F("][ERR] transmit failed, code "));
    Serial.println(state);
  }

  // Keep the talking phase long enough to see the blink
  unsigned long elapsed = millis() - start;
  if (elapsed < TALK_HOLD_MS) delay(TALK_HOLD_MS - elapsed);

  phase = LISTENING;  // LED task goes idle
}

// Returns true when a packet arrives (or false on timeout; 0 = never time out)
static bool listen(unsigned long timeoutMs) {
  rxFlag = false;
  radio.startReceive();  // RadioLib leaves the radio idle after a transmit

  unsigned long start = millis();
  while (timeoutMs == 0 || millis() - start < timeoutMs) {
    if (rxFlag) {
      rxFlag = false;
      String incoming;
      int state = radio.readData(incoming);
      if (state == RADIOLIB_ERR_NONE) {
        Serial.print(F("["));
        Serial.print(DEVICE_NAME);
        Serial.print(F("][RX] "));
        Serial.print(incoming);
        Serial.print(F(" | RSSI: "));
        Serial.print(radio.getRSSI());
        Serial.print(F(" | SNR: "));
        Serial.println(radio.getSNR());
        return true;
      }
      radio.startReceive();  // bad packet (e.g. CRC error): keep listening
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

  int state = radio.begin(LORA_FREQ_MHZ);
  if (state != RADIOLIB_ERR_NONE) {
    Serial.print(F("["));
    Serial.print(DEVICE_NAME);
    Serial.print(F("][ERR] LoRa start failed, code "));
    Serial.println(state);
    while (true) delay(1000);
  }
  radio.setPacketReceivedAction(onPacketReceived);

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
