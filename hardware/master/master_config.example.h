#ifndef RTR_MASTER_CONFIG_H
#define RTR_MASTER_CONFIG_H

// Copy this file to master_config.h (kept out of git) and fill in the values.
// Never put a Supabase service-role/secret key in firmware. Use a publishable
// (or legacy anon) key and explicit SELECT policies for the api schema.
#define RTR_WIFI_SSID "YOUR_WIFI_SSID"
#define RTR_WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define RTR_SUPABASE_URL "https://YOUR_PROJECT_REF.supabase.co"
#define RTR_SUPABASE_PUBLISHABLE_KEY "YOUR_SUPABASE_PUBLISHABLE_OR_ANON_KEY"

// Paste the root CA certificate chain used by your Supabase endpoint as a PEM
// string. TLS verification is intentionally enabled; an empty value prevents
// database access rather than silently disabling certificate verification.
static const char RTR_SUPABASE_ROOT_CA[] PROGMEM = "";

// Number of local RFM95/SX127x radios. The final radio is reserved for
// advertisements; the others are fixed-frequency controller radios.
#define RTR_LOCAL_RADIO_COUNT 3

// All values are in Hz. Replace with channels permitted in your deployment
// region, and use the exact same PHY settings in the slave sketches.
#define RTR_FREQUENCY_POOL_HZ { 915000000UL, 916000000UL, 917000000UL }

// Master radio wiring. All radios share the ESP32's SPI bus.
#define RTR_RADIO0_CS_PIN 5
#define RTR_RADIO0_RST_PIN 14
#define RTR_RADIO0_DIO0_PIN 4
#define RTR_RADIO1_CS_PIN 17
#define RTR_RADIO1_RST_PIN 16
#define RTR_RADIO1_DIO0_PIN 26
#define RTR_RADIO2_CS_PIN 27
#define RTR_RADIO2_RST_PIN 25
#define RTR_RADIO2_DIO0_PIN 33

// Capacity limits. Exceeding any limit fails closed during registry loading.
#define RTR_MAX_USERS 64
#define RTR_MAX_DEVICES 128
#define RTR_MAX_DEVICES_PER_USER 16

// Network, scheduler and communication TTLs.
#define RTR_WIFI_CONNECT_TIMEOUT_MS 20000UL
#define RTR_HTTP_TIMEOUT_MS 10000UL
#define RTR_TURN_TIMEOUT_MS 120000UL
#define RTR_USER_TIMEOUT_MS 30000UL
#define RTR_WAKEUP_TTL_MS 120000UL
#define RTR_ADVERTISEMENT_TTL_MS 120000UL
#define RTR_ADVERTISEMENT_HOP_MS 8000UL
#define RTR_ADVERTISEMENT_REPEAT_MS 100UL
#define RTR_ADVERTISEMENT_REFRESH_MS 60000UL
#define RTR_REBALANCE_INTERVAL_MS 5000UL
#define RTR_RADIO_RETRY_MS 500UL
#define RTR_API_PAGE_SIZE 64UL
#define RTR_PROTOCOL_ERROR_LIMIT 3U
#define RTR_PROTOCOL_ERROR_WINDOW_MS 10000UL

#endif  // RTR_MASTER_CONFIG_H
