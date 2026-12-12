# Master firmware implementation log / unresolved items

This file records assumptions and intentionally incomplete areas that could not
be established from the checked-in project, the supplied database ERD image or
the LoRa tester sketches.

## Database/API blockers and assumptions

1. **The SQL dump is stale relative to the supplied ERD.** `supabase/schema.sql`
   defines only `public.headers` and `public.user_headers`; it does not define
   the shown `api.users`, `api.devices`, `api.headers` or `api.user_headers`
   relations. The master follows the ERD plus the web app's configured `api`
   schema, but the live PostgREST schema still needs to be checked.
2. **No RLS policies for these tables were provided.** The firmware sends only
   the Supabase publishable/legacy anon key in the `apikey` header; it never
   embeds a service-role/secret key. The live project must expose the `api`
   schema and permit the `anon` role to read these rows. That is a meaningful
   disclosure of active user/device metadata to anyone holding the publishable
   key. If that is not acceptable, replace direct PostgREST reads with a
   controller-authenticated Edge Function or backend endpoint that returns a
   limited registry payload. Do not solve this by putting a service-role key in
   the firmware. The current SQL dump establishes neither route. Until a secure
   access policy exists, boot fails closed and no wakeups are transmitted.
3. **No `devices.active` column appears in the ERD.** The implementation
   considers a device active when `devices.owner_id` matches an active row in
   `users.uuid`. If device-level enable/disable is required, add a real column
   and update the API query rather than relying on an invented field.
4. **Relationship inference:** the ERD shows both `users.uuid` and
   `devices.owner_id` related to `auth.users.id`; the implementation therefore
   joins on UUID. It uses `users.id` (bigint) as the shared wakeup user ID and
   `devices.id` (bigint) as the per-device ID. This distinction should be
   confirmed against the live API responses before flashing devices.
5. **Registry is boot-time only.** I did not invent a device provisioning
   endpoint, realtime feed or refresh policy. Users/devices added or deactivated
   while the master is running are not reflected until reboot.
6. **The API field `protocol` is an enum.** The accepted values are sourced from
   `client/src/pages/Devices.tsx`: `mistry`, `radiohead`, and `radiolib`. Rows
   with any other value are skipped and logged; no guessed fallback is used.

## Hardware/radio assumptions

7. **Three physical LoRa modules are not wired in the supplied diagram.** The
   diagram only identifies one RFM95. The example assigns CS/RESET/DIO0 pins
   for up to three modules on a shared SPI bus, but those additional pins are
   assumptions and must be verified against the actual PCB/wiring.
8. **Master driver:** the master uses RadioLib for all local modules. Slave
   protocol choice remains one of the three existing driver APIs. The ASCII
   control payload is shared, but RadioHead adds a four-byte address header to
   every packet and strips it on receive. RT-R therefore wraps every control
   frame in the same `FF FF 00 00` broadcast envelope: the Mistry and RadioLib
   adapters add/remove it explicitly, while RadioHead handles its own header.
   The master uses that envelope on transmit and receive too. Arbitrary
   application payloads are not wrapped by these control helpers.
9. **PHY settings are not fully specified.** Frequency is compile-time
   configurable and the default channel list follows the existing 915 MHz
   tester configuration. The local regulatory plan and exact channels were
   not supplied. Verify the permitted band and configure every node identically
   for frequency, SF, bandwidth, coding rate, sync word, CRC and output power.
10. **Frequency plan reserves a beacon channel.** The final configured LoRa is
    dedicated to advertisements and chooses randomly from frequencies after
    the data-radio indexes. The frequency pool must therefore contain at least
    `RTR_LOCAL_RADIO_COUNT` entries. The default 3-radio layout has two data
    channels and one spare advertisement channel. Advertisement entries are
    sent sequentially per user, so `RTR_ADVERTISEMENT_HOP_MS` should be at least
    `RTR_MAX_USERS * RTR_ADVERTISEMENT_REPEAT_MS`; the shipped 8-second value
    covers the default 64-user limit with a small margin.
11. **Wakeup delivery has no acknowledgement frame.** The composer queues one
    wakeup and waits for FIN. The master starts the 120-second turn timer only
    after the publisher reports a successful PHY transmit; a failed transmit
    is retried until the wakeup delivery TTL expires. A successful PHY transmit
    does not prove that the device received the packet. Adding a fourth message
    type (ACK) or a carefully designed retry/deduplication scheme would improve
    loss recovery, but the requested message vocabulary only defines
    Advertisement, Wakeup and FIN. Silence eventually triggers a user timeout.
12. **Application integration must be explicit.** There is no common
    conversation-start/end API in the three tester sketches to safely replace.
    The new library exposes `RTR_WAIT_FOR_TURN()` and `RTR_FINISH_TURN(bytes)`;
    application sketches must wrap their first transmit and conversation end
    with these calls. Arbitrary calls to `LoRa`, `RH_RF95` or `RadioLib` cannot
    be transparently intercepted by a header.
13. **FIN payload size is caller-provided.** The wrappers cannot infer the
    application's payload byte count when an application talks directly to its
    radio object. The application must pass the relevant byte count to
    `RTR_FINISH_TURN`, otherwise use `RTR_FINISH()` and the average will use a
    zero-byte sample.
14. **No ACK/retry protects advertisement delivery.** Beacons are repeated and
    hop through spare frequencies, and their sequence/lease is refreshed every
    `RTR_ADVERTISEMENT_REFRESH_MS`, but there is no acknowledgement that each
    device received its assignment. A device that misses an ad scans again;
    a device that misses a wakeup will eventually be subject to the master TTL.
15. **CRC failures cannot identify their sender.** The receiver does not get a
    trusted user/device ID from an invalid packet. The master therefore counts
    malformed/CRC-invalid control packets per data frequency and blames the
    active turn only after the configured threshold. Unframed/ordinary
    application payloads are ignored rather than treated as controller errors.
    Nearby interference can still be misattributed after repeated errors; RF
    bench testing is required.
16. **Application-payload framing is still application-owned.** RadioHead wraps
    every application packet in its own four-byte address header, whereas
    Mistry and RadioLib send raw payload bytes. The new common envelope is used
    for the RT-R advertisement/wakeup/FIN control plane only. The provided
    tester sketches do not define a shared data-packet abstraction, so direct
    application traffic between devices using different driver libraries is
    not guaranteed to be byte-compatible. A future common send/receive wrapper
    should normalize application data too.

## Configuration supplied locally at deployment

17. Wi-Fi SSID/password, Supabase URL, publishable/anon key and TLS root CA
    were not included. They are intentionally absent from the committed
    configuration; copy `master_config.example.h` to the ignored
    `master_config.h` and fill those values.
18. The ESP32 board profile, exact radio pinout and module count need final
    confirmation. The controller code supports two or three radios with the
    provided pin profiles; additional modules need explicit instances and
    callbacks.
19. Arduino CLI, ESP32 core, RadioLib and ArduinoJson were not available in the
    local execution environment. Native C++ scheduler/wire tests and local
    compile-only checks against API-shaped stubs passed; the Arduino workflow
    compiles the hardware targets on GitHub Actions. Actual RF behavior still
    needs bench testing with the assembled master and at least one device per
    driver.

## Deliberately not implemented

- Database writes, automatic user/device activation and device provisioning.
- OTA configuration, live database refresh/realtime subscriptions or retries
  using elevated credentials.
- A fourth ACK message, collision/backoff negotiation, RSSI/CAD channel
  scoring, or automatic PHY parameter negotiation.
- Automatic wrapping of arbitrary user application transmit/receive calls.
- A guaranteed schedule for simultaneous multiple-device transmissions from
  one user: the master targets one device ID per wakeup and schedules one
  device at a time for that user.
