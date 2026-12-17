# Beacon-alerting

This project handles alerts coming from opsgenie turn on beacon placed in Pilsen offices.

> GOAL: When alert emerge, beacon start blink. It keeps blinking until alert is acknowledged.

![System architecture](assets/architecture.svg)

# How to make it work?

It will consist of bunch of chapters - at first we need to create PoC and, grab all components (software and hardware) and check if it is feasible. After that we can move forward and start to figuring out how to solve power, soldering (or create custom board..) and make advanced prototype - the Alpha. At the end of Alpha it will work, but will not be beauty - that will be last part.

## 🛫 Chapter I - PoC  ![DONE]

Outcome of this chapter will be functional model with components connected on breadboard - beacon will be simulated with Light-Emitting Diode - which will react on external signal (sended through wifi or GSM) - diode will start blink.

- [ ] Decide wifi vs GSM approach
  - [x] 📶 PoC of GSM approach ![POSTPONED]
    - [ ] Create simulation (https://wokwi.com/)
    - [ ] Gather all components
    - [ ] Assemble components on breadboard
    - [ ] Kick-off firmware and upload it to board  
  - [x] 🛜 PoC of Wifi approach ![DONE]
    - [x] Create simulation (https://wokwi.com/)
    - [x] Gather all components
    - [x] Assemble components on breadboard
    - [x] Kick-off firmware and upload it to board
- [ ] Present functional prototype
- [ ] Get a beer

## 🔮 Chapter II - Alpha

Outcome of this chapter will be functional model with components connected through soldering or custom board - beacon will be real beacon - which will react on external signal (sended through wifi or GSM) from opsgenie when alert emerge.

>TBA Chapter I. could reveal something hidden - will be added

- [ ] Find hardware board creator (china?)
- [ ] Create simulation model including power
- [ ] Create integration in opsgenie
- [ ] Present functional Alpha
- [ ] Get a beer

## 🚨 Chapter III - The Beacon v1.0.0

>TBA Chapter II. could reveal something hidden - will be added

- [ ] Put all things together
  - [ ] Create 3D model which will hold all components together
  - [ ] Print/Solder/Emerge base
  - [ ] Put components together in base
- [ ] Present functional Beacon
- [ ] Get a lot of beer

---
---

# Work notes

## Micro-controllers

2 approaches how to do this:

### 1) Wifi based approach 🛜
![IN_PROGRESS]

This will need wi-fi module (is part NodeMCU). Firmware will need be connected with opsgenie through API. This should be handled by some ospgenie integration.

Then firmware will turn-on pins which will init beacon.

👍 Pros:
- one micro-controller

👎 Cons:
- need to setup wifi
- wifi has to work all the time - manage reconnection
- handling opsgenie integration

### 2) GSM based approach 📶
![POSTPONED]

This will need GSM module and main micro-controller(arduinoNano). Firmware will need to handle incomming calls or SMS from opsgenie.

Then firmware will turn-on pins which will init beacon.

👍 Pros:
- simpler communication channel with opsgenie
- GSM is everywhere wifi is not

👎 Cons:
- one micro-controller + second GSM module
- need to setup GSM (tel number, sim card)
- GSM has to work all the time - manage reconnection

# Development tools

- Firmware development, build, deploy -> https://www.arduino.cc/en/software
- Hardware modeling https://wokwi.com/arduino

# Troubleshooting

🐛 - for chinesse Arduino Nano use Board Type `Arduino Duemilanove or Diecimila`

## Firmware setup

Copy `wi-fi/wifi/secrets.example.h` to `wi-fi/wifi/secrets.h` (gitignored) and fill in the Wi-Fi SSID, the Wi-Fi password and an OTA password before building.

The first flash with OTA support needs the USB cable. After that, from a computer on the same network as the beacon:

```bash
./wi-fi/ota-upload.sh                  # beacon-alerting.local
./wi-fi/ota-upload.sh 192.168.1.50     # or the IP from the serial status line
```

The script builds the sketch with `arduino-cli`, puts the short git commit into the firmware (`-dirty` with uncommitted changes in the sketch) and sends it with `espota.py` from the ESP8266 core. Given a serial port (`./wi-fi/ota-upload.sh /dev/cu.usbserial-XXXX`) it uploads the same build over USB. The beacon needs Wi-Fi for this: a build that cannot join the network can only be replaced over USB.

## Worker deploy

The WebSocket worker `beacon-alerts` is deployed with OpenTofu (>= 1.10) from `infra/`:

```bash
cp infra/local.env.example infra/local.env   # fill in: tokens, R2 keys, state bucket and passphrase, Google OAuth, viewers
./infra/apply.sh --plan                      # show the plan
./infra/apply.sh                             # plan, confirm, apply
```

- The script looks up the account and KV namespace ids with the token, so no id is stored in the repository.
- State lives in Cloudflare R2 through the S3 API, locked with `use_lockfile` and encrypted by OpenTofu (pbkdf2 + aes_gcm). Without the passphrase the import block in `infra/workers.tf` rebuilds the state from Cloudflare.
- The Opsgenie consumer `beacon-alerts-opsgenie-consumer` is not managed there yet.

## Status page

The firmware reports its status over the WebSocket once a minute (`STATUS <token> <json>`, the token is `STATUS_TOKEN` in `secrets.h` and the worker's `BEACON_STATUS_TOKEN`). The worker keeps the last report in KV, written at most every 5 minutes or when the beacon state, the firmware or the uptime (reboot) changes, to stay within the KV write limit.

`status-page/` is a Cloudflare Pages site: a static page and `functions/api/status.js`, which reads the last report and the active alerts. It shows whether the beacon is online (a report newer than 8 minutes), alerts, Wi-Fi signal and disconnects, reconnects, uptime and firmware. `infra/` creates the Pages project behind Cloudflare Access with Google login for the addresses in `TF_VAR_status_allowed_emails`; `./infra/apply.sh` uploads the page only after Access exists and prints its URL.

### Event log

The firmware also keeps an event log: start (with reset reason, and the restart cause kept in RTC memory), Wi-Fi down/up, server down/up, beacon on/off and firmware uploads. Events wait in a RAM queue (40) and go out in batches as `EVENTS <token> <json>`; the worker stores them in D1 (`beacon-events`, schema `infra/events-schema.sql`, 30 days kept) and answers `ACK <seq>`, so events from a Wi-Fi outage arrive once the link is back. The status page shows them under "Události" via `/api/events`.

## Fault signals on the beacon

When the beacon cannot receive alerts for more than 30 s and no alert keeps it on, it flashes briefly every 30 s:

| Pattern | Meaning |
|---|---|
| 2 flashes (fade-in + 1 s) | No Wi-Fi |
| 1 short flash (fade-in + 0.5 s) | Wi-Fi works, but no ON/OFF from the server for 20 s (server down or dead connection) |

Every switch-on, alert or flash, fades in over 1.5 s (PWM on the MOSFET). The beacon and the board share one 12 V supply, and switching the beacon on at once dropped the voltage and reset the board (brownout), so every alert became a boot loop. If the board still resets while the lamp starts, the next start event says so (`cause=lamp`, kept in RTC memory when it survives the dip).

The server sends ON/OFF every 5 s, so a connection that stays silent for 20 s is closed and opened again, even if the socket still looks open. After 10 min without a working link the board restarts.

Status without a cable: `curl -4 http://beacon-alerting.local/status` (or the IP) returns JSON with link state, last ON/OFF age, Wi-Fi disconnect and websocket connect counters, RSSI, uptime and firmware build time. Without `-4` curl waits ~5 s for an IPv6 address the board does not have.

The serial log (9600 baud) prints the Wi-Fi disconnect reason, link state changes and a status line with RSSI every minute.

# Progress

### `03-11-2023`
Party started 🎉

- prepared components
- created plan

![Party started](assets/getting_ready_03_11_2023.jpg)

---

### `01-12-2023`

Work on Chapter I. 

- GSM approach has been swith to ![POSTPONED] stated because SIM card expired 😢 https://www.mobil.cz/podpora?otazka=jak-dlouho-zustava-sim-karta-mobilcz-aktivni
- Switch focus  to Wi-fi approach
  - There are some problems with connection of Lolin esp8266 (it just blink when connect through usb serial port 😢)
  - created wokwi simulation https://wokwi.com/projects/382920450883485697
  - it is not possible to simulate incoming network traffic in free version 😢 https://docs.wokwi.com/guides/esp32-wifi#internet-access
  - there is `webhook` integration which will allow call url (exposed by wi-fi module) from ops-genie https://heureka.app.opsgenie.com/teams/dashboard/454e0517-88ca-4aa4-b481-a0996c263794/integrations/webhook/53878d00-3572-45da-a83a-077d9bbf4a9b

![Gsm vs Wi-fi](assets/chapter_1_wifi_or_gsm_01_12_2023.jpg)

---

### `31-01-2024`

Work on Chapter I. 

- Create outgoing integration from OpsGenie to webhook
  - tested that when alert is fired, webhook is called
  - using `ngrok` tool https://dashboard.ngrok.com/cloud-edge/endpoints
  - create playground-app and add webhook payload examples for `create`,`acknowledge`,`unacknowledge`,`closed` events
```
curl --location --request POST 'https://turtle-hip-endlessly.ngrok-free.app/' --header 'ngrok-skip-browser-warning: 1'
```

---

### `21-02-2024`

Work on Chapter I. 

- Integration between micro-controller and cloudflare worker
  - create integration with websockets micro-controller is client cloudflare worker server
  - `beacon-alerting/wi-fi/wifi/wifi.ino` - receive messages from cf worker
  - adjust playground-app and add webhook integration `beacon-alerting/playground-app/index.html`
  - cf worker runs on `https://beacon-alerts.lipelix.workers.dev/`

![Output of micro-controller](assets/image.png)

### `20-03-2024`

---

Work on Chapter I. 

- Get components together on breadboard
  - 😿 Find out that Nodemcu do not deliver enough power to turn on relay (only 40mA but relay needs 120mA)
  - Need to use mosfet instead of relay - https://dratek.cz/arduino/1754-pwm-15a-400w-mosfet.html
- Firmware development
  - 🎉 Correctly setup pins and ON/OFF states in `wifi.ino`
- Integration between micro-controller and cloudflare worker

![Relay does not switch, but it works manually](assets/image-2.jpg)


### `01-04-2024`

---

🎉 Finalize Chapter I. 
- Get components together on "Mlekarna kunin" base
  - solder jumpers on mosfet
  - connect all components together
- Firmware development
  - Use only ON/OFF states instead of full action description to simplify thing `wifi.ino`
- Create integration between micro-controller and cloudflare worker
  - Deploy both workers
    - `beacon-alerts.lipelix.workers.dev` - server which sends status of beacon to micro-controller
    - `beacon-alerts-opsgenie-consumer.lipelix.workers.dev` - client which receives alerts from ospgenie and change state in KV store

![Final PoC with components all together](assets/IMG_5723.jpg)
![Chapter I. PoC - Architecture](assets/poc.svg)
![Chapter I. PoC - Wiring](assets/wiring.svg)

# Used components
- Arduino Nano: https://dratek.cz/arduino/823-arduino-nano-v3.0-atmega328-precizni-klon.html
- Lolin Nodemcu Esp8266 https://dratek.cz/arduino/122953-lua-nodemcu-esp8266-v3-wifi-modul.html
> TBA


<!-- Metadata -->

<!-- Image links -->
[IN_PROGRESS]: https://img.shields.io/badge/IN_PROGRESS-green.svg
[DONE]: https://img.shields.io/badge/DONE-purple.svg
[WONT_DO]: https://img.shields.io/badge/WONT_DO-inactive.svg
[POSTPONED]: https://img.shields.io/badge/POSTPONED-inactive.svg
[TODO]: https://img.shields.io/badge/TODO-blue.svg