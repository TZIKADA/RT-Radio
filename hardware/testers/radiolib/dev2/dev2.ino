/*
 * ESP32 + RFM95 LoRa two-way communication (915 MHz)
 * Library: RadioLib (SX1276)
 *
 * Two identical devices talk to each other in turns:
 *   - TALKING:   the device sends a message and the built-in LED blinks.
 *   - LISTENING: the device waits for a message and the built-in LED is on.
 * When a message is received the device answers, and the roles swap.
 * If the radio fails to start, the device does nothing and the LED stays off.
 *
 * Device 1 starts in the TALKING phase, device 2 starts in the LISTENING phase
 * (see the device configuration below).
 *
 * Wiring (RFM95 -> ESP32), same as the Random Nerd Tutorials ESP32 + RFM95 guide
 * except for DIO0:
 *   3.3V -> 3.3V    GND  -> GND
 *   SCK  -> GPIO 18 MISO -> GPIO 19    MOSI -> GPIO 23
 *   NSS  -> GPIO 5  RST  -> GPIO 14    DIO0 -> GPIO 4
 *
 * The tutorial wires DIO0 to GPIO 2, but GPIO 2 is also the built-in LED on most
 * ESP32 DevKit boards. Blinking the LED would fight the radio's DIO0 output, so
 * DIO0 is moved to GPIO 4 here.
 */

#include <SPI.h>
#include <RadioLib.h>

// ============================================================================
// Device configuration (the only part that differs between the two devices)
// ============================================================================
#define DEVICE_NAME "DEV2"
#define START_TALKING false     // true = talk first, false = listen first
#define LISTEN_TIMEOUT_MS 0     // Talk again if no answer arrives in this time (0 = wait forever)

// ============================================================================
// Radio configuration
// ============================================================================
#define LORA_FREQ_MHZ 915.0  // This library takes the frequency in MHz
#define LORA_NSS_PIN 5
#define LORA_RST_PIN 14
#define LORA_DIO0_PIN 4  // The tutorial uses GPIO 2, but that pin is the built-in LED

// ============================================================================
// General configuration
// ============================================================================
#define SERIAL_BAUD 115200
#define LED_PIN 2              // Built-in LED
#define LED_ACTIVE_LOW false
#define BLINK_INTERVAL_MS 150  // LED on/off time while talking
#define TALK_HOLD_MS 1000      // Minimum length of the talking phase (so the blinking is clearly visible)
#define INITIAL_START_MS 3000  // Gives the other device time to boot before the first message
#define REPLY_BACKOFF_MS 1200  // Pause after receiving a message, before answering

// While a device is talking it cannot listen. Waiting longer than TALK_HOLD_MS
// before answering makes sure the other device is listening again.
static_assert(REPLY_BACKOFF_MS > TALK_HOLD_MS, "REPLY_BACKOFF_MS must be larger than TALK_HOLD_MS");

// Radio module: (chip select, DIO0 interrupt, reset, DIO1 not used)
SX1276 radio = new Module(LORA_NSS_PIN, LORA_DIO0_PIN, LORA_RST_PIN, RADIOLIB_NC);

// Set by the interrupt handler when a packet has been received
static volatile bool packetReceived = false;

static void IRAM_ATTR onPacketReceived() {
  packetReceived = true;
}


// ============================================================================
// Shared state
// ============================================================================
enum Phase { OFF, TALKING, LISTENING };
static volatile Phase phase = OFF;  // Written by the main loop, read by the LED task
static unsigned long messageCounter = 0;

// ============================================================================
// LED
// ============================================================================
static void setLed(bool on) {
  bool level = LED_ACTIVE_LOW ? !on : on;
  digitalWrite(LED_PIN, level ? HIGH : LOW);
}

// Runs forever on core 0 and only looks at `phase`:
//   TALKING   -> blink
//   LISTENING -> LED on
//   OFF       -> LED off (radio not started yet, or it failed to start)
static void ledTask(void* parameter) {
  bool blinkOn = false;
  unsigned long lastToggle = 0;
  for (;;) {
    Phase current = phase;
    if (current == TALKING) {
      unsigned long now = millis();
      if (now - lastToggle >= BLINK_INTERVAL_MS) {
        blinkOn = !blinkOn;
        setLed(blinkOn);
        lastToggle = now;
      }
    } else {
      blinkOn = (current == LISTENING);  // So that blinking starts from the real LED state
      setLed(blinkOn);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// ============================================================================
// Radio (RadioLib (SX1276))
// ============================================================================
static bool setupRadio() {
  int state = radio.begin(LORA_FREQ_MHZ);
  if (state != RADIOLIB_ERR_NONE) {
    Serial.printf("[%s][ERR] radio.begin() failed, code %d\n", DEVICE_NAME, state);
    return false;
  }
  radio.setPacketReceivedAction(onPacketReceived);
  return true;
}

static bool sendMessage(const String& message) {
  String text = message;  // transmit() takes a non-const String
  int state = radio.transmit(text);  // Blocks until the packet has been sent
  return state == RADIOLIB_ERR_NONE;
}

static void startListening() {
  packetReceived = false;
  radio.startReceive();  // The radio is idle after a transmit
}

// Non-blocking check for a received packet
static bool checkForMessage(String& message, float& rssi, float& snr) {
  if (!packetReceived) return false;
  packetReceived = false;

  int state = radio.readData(message);
  if (state != RADIOLIB_ERR_NONE) {
    radio.startReceive();  // Bad packet (e.g. CRC error): keep listening
    return false;
  }
  rssi = radio.getRSSI();
  snr = radio.getSNR();
  return true;
}

// ============================================================================
// Talking and listening
// ============================================================================
static void talk() {
  unsigned long start = millis();
  phase = TALKING;  // The LED task starts blinking

  messageCounter++;
  String message = "Hello from " + String(DEVICE_NAME) + " #" + String(messageCounter);

  if (sendMessage(message)) {
    Serial.printf("[%s][TX] %s\n", DEVICE_NAME, message.c_str());
  } else {
    Serial.printf("[%s][ERR] Failed to send message\n", DEVICE_NAME);
  }

  // Stay in the talking phase long enough for the blink to be visible
  unsigned long elapsed = millis() - start;
  if (elapsed < TALK_HOLD_MS) delay(TALK_HOLD_MS - elapsed);

  phase = LISTENING;  // The LED task switches the LED on
}

// Waits for a message. Returns true if one arrived, false on timeout.
static bool listen(unsigned long timeoutMs) {
  startListening();
  unsigned long start = millis();

  while (timeoutMs == 0 || millis() - start < timeoutMs) {
    String message;
    float rssi = 0, snr = 0;
    if (checkForMessage(message, rssi, snr)) {
      Serial.printf("[%s][RX] %s | RSSI: %.0f | SNR: %.1f\n", DEVICE_NAME, message.c_str(), rssi, snr);
      return true;
    }
    delay(1);
  }
  return false;
}

// ============================================================================
// Arduino entry points
// ============================================================================
void setup() {
  Serial.begin(SERIAL_BAUD);
  while (!Serial && millis() < 2000) {}

  pinMode(LED_PIN, OUTPUT);
  setLed(false);
  xTaskCreatePinnedToCore(ledTask, "led", 2048, NULL, 1, NULL, 0);

  if (!setupRadio()) {
    phase = OFF;  // The LED stays off to show that the radio failed
    Serial.printf("[%s][ERR] Radio start failed! Check the wiring.\n", DEVICE_NAME);
    while (true) delay(1000);
  }

  Serial.printf("[%s] Ready. Starting in %s phase.\n", DEVICE_NAME, START_TALKING ? "TALKING" : "LISTENING");

  if (START_TALKING) delay(INITIAL_START_MS);  // The LED stays off while waiting for the other device
  phase = START_TALKING ? TALKING : LISTENING;
}

void loop() {
  if (phase == TALKING) {
    talk();  // Ends by switching to LISTENING
  } else {
    if (listen(LISTEN_TIMEOUT_MS)) {
      delay(REPLY_BACKOFF_MS);
    } else {
      Serial.printf("[%s] No answer in time, talking again.\n", DEVICE_NAME);
    }
    phase = TALKING;
  }
}
