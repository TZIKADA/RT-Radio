# RT-Radio master controller sketch

This is the RT-Radio controller sketch. It is deliberately kept in its own
Arduino sketch directory so it does not collide with an existing
`hardware/master/master.ino` in a checkout that has local edits or another
master prototype.

Open this directory as the sketch in Arduino IDE, or compile it with:

```sh
arduino-cli compile --fqbn esp32:esp32:esp32 hardware/master/controller
```

The sketch uses the shared configuration and scheduler files one directory up:

- Copy `hardware/master/master_config.example.h` to
  `hardware/master/master_config.h` and fill in the Wi-Fi, Supabase, TLS, radio
  pin, and frequency configuration.
- `hardware/master/rtr-scheduler.h` contains the platform-independent user,
  device, and frequency scheduler.
- Install the ESP32 board platform, ArduinoJson, and RadioLib dependencies.
- Install the `rtr-radio` library so the shared control-frame codec is
  available as `rtr-radio-wire.h`.

The existing `hardware/master/master.ino` is left untouched by this patch.
