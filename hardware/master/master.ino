#include "include/Config.h"
#include "include/Middleware.h"
#include "include/Runtime.h"

#include <WiFiClientSecure.h>

void setup() {
  Serial.begin(SERIAL_BAUD);

  runtime::advertisers.load(ADVERTISER_INTERFACES);
  runtime::listeners.load(LISTENER_INTERFACES);

  if (runtime::wifi.connect()) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(HTTP_TIMEOUT_MS);
    client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);
    runtime::users.load(runtime::supabase, client);
  }

  runtime::start_listeners();
}

void loop() { vTaskDelete(nullptr); }
