#include <ArduinoWebsockets.h> // https://github.com/gilmaimon/ArduinoWebsockets
#include <ESP8266WiFi.h>
#include <ArduinoOTA.h>
#include <ESP8266WebServer.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy secrets.example.h to secrets.h and fill in WIFI_SSID, WIFI_PASSWORD and OTA_PASSWORD"
#endif

#ifndef OTA_PASSWORD
#error "Missing OTA_PASSWORD in secrets.h (see secrets.example.h)"
#endif

// Git commit the firmware was built from; wi-fi/ota-upload.sh passes it, other builds show "unknown"
#ifndef FIRMWARE_COMMIT
#define FIRMWARE_COMMIT "unknown"
#endif

#ifndef STATUS_TOKEN
#error "Missing STATUS_TOKEN in secrets.h (see secrets.example.h)"
#endif

using namespace websockets;

#define SERIAL_DEBUG_BAUD 9600
// Optional: pin one access point by BSSID (MAC address), format "AA:BB:CC:DD:EE:FF".
// Leave empty "" to pick the strongest AP with WIFI_SSID on every (re)scan.
#define WIFI_BSSID ""
#define WIFI_HOSTNAME "beacon-alerting"
#define WEBSOCKETS_SERVER_HOST "beacon-alerts.lipelix.workers.dev"
#define WEBSOCKETS_SERVER_PORT 80
#define BEACON_PIN 5 /* GPIO5 (D1) for BEACON_PIN */

// NTP: POSIX TZ string for Central Europe, switches CET/CEST on its own
#define NTP_SERVER "pool.ntp.org"
#define TZ_INFO "CET-1CEST,M3.5.0,M10.5.0/3"

// Link supervision
// The server sends ON/OFF every 5 s. Longer silence means the connection is dead
// even when the TCP socket still looks open (half-open after a Wi-Fi drop).
const unsigned long MESSAGE_TIMEOUT_MS = 20000;
const unsigned long WS_RETRY_MIN_MS = 2000;
const unsigned long WS_RETRY_MAX_MS = 30000;
// Wi-Fi reconnects on its own; after this long without it, rescan and pick the strongest AP again
const unsigned long WIFI_RESCAN_MS = 60000;
// Last resort: restart the board after this long without a working link
const unsigned long REBOOT_AFTER_MS = 10UL * 60UL * 1000UL;
const unsigned long STATUS_LOG_MS = 60000;
const unsigned long STATUS_REPORT_MS = 60000;  // report to the server for the status page
const unsigned long STATUS_FIRST_REPORT_DELAY_MS = 7000;

// Fault signal on the beacon itself (only while no alert keeps it on)
// No Wi-Fi: 2 short flashes. Wi-Fi OK but no data from server: 1 short flash.
const unsigned long FAULT_GRACE_MS = 30000;          // ignore short drops
const unsigned long FAULT_SIGNAL_PERIOD_MS = 30000;  // repeat the pattern
// A flash shorter than about a second is easy to miss on a rotating beacon
// Time at full power; every flash starts with the soft start below
const unsigned long BLIP_ON_NO_WIFI_MS = 1000;
const unsigned long BLIP_ON_NO_SERVER_MS = 500;
const unsigned long BLIP_OFF_MS = 700;

// Soft start: the beacon and the board share one 12 V supply. Switching the beacon on at once pulls the
// supply down and resets the ESP (brownout, reported as "Power On"), which turned every alert into a boot loop.
// The MOSFET gets PWM instead, from 0 to full power over SOFT_START_MS, for alerts and fault flashes alike.
const unsigned long SOFT_START_MS = 1500;
const uint32_t LAMP_PWM_FREQ_HZ = 1000;
const uint32_t LAMP_PWM_RANGE = 1023;
// A reset before the lamp ran this long at full power is reported as caused by the lamp
const unsigned long LAMP_STABLE_MS = 2000;
// Wi-Fi scan and websocket connect block; keep them out of this window around a pattern
const unsigned long BLOCKING_GUARD_MS = 4000;

enum LinkState { LINK_OK, LINK_NO_WIFI, LINK_NO_SERVER };

WebsocketsClient client;
ESP8266WebServer statusServer(80);
const char* FIRMWARE_BUILD = __DATE__ " " __TIME__;
WiFiEventHandler wifiDisconnectedHandler;
WiFiEventHandler wifiGotIpHandler;

bool beaconCommandedOn = false;  // last state the server asked for
bool lampOn = false;             // lamp requested on (ramping or full)
unsigned long lampOnSince = 0;
uint32_t lampDuty = 0;           // PWM duty written to the pin
bool lampStartPending = false;   // RTC holds the "lamp" restart cause until the lamp runs stable
bool wsConnected = false;
unsigned long wsConnectedAt = 0;
unsigned long lastCommandAt = 0;  // last ON/OFF from the server
bool hasCommand = false;
unsigned long nextWsAttemptAt = 0;
unsigned long wsRetryDelayMs = WS_RETRY_MIN_MS;
unsigned long wifiDownSince = 0;
unsigned long lastWifiRescanAt = 0;
LinkState linkState = LINK_NO_WIFI;
unsigned long faultSince = 0;
unsigned long lastStatusLogAt = 0;
unsigned long lastStatusReportAt = 0;
bool timeConfigured = false;
bool networkServicesStarted = false;
unsigned long wifiDisconnectCount = 0;
unsigned long wsConnectCount = 0;
bool wifiUp = false;
unsigned long wifiDownAt = 0;    // boot counts as down
unsigned long serverDownAt = 0;

bool ntpSynced() {
  return time(nullptr) > 1000000000;
}

// ---------- Event log ----------
// Events wait in RAM until the server acknowledges them ("ACK <seq>"), so the ones from a Wi-Fi outage are sent
// once the link is back. Details are short key=value pairs; the status page renders them.

const uint8_t EVENT_QUEUE_SIZE = 40;
const uint8_t EVENTS_PER_MESSAGE = 8;
const unsigned long EVENT_RESEND_MS = 15000;

struct BeaconEvent {
  uint32_t seq;
  unsigned long atMs;  // millis() when it happened
  time_t epoch;        // wall clock when NTP was synced, else 0
  char type[16];
  char detail[64];
};

BeaconEvent eventQueue[EVENT_QUEUE_SIZE];
uint8_t eventHead = 0;  // oldest event
uint8_t eventCount = 0;
uint32_t nextEventSeq = 1;
uint32_t bootId = 0;
uint32_t eventsInFlightUpTo = 0;  // highest seq sent and not acknowledged yet, 0 = none
unsigned long lastEventSendAt = 0;
uint32_t droppedEvents = 0;

void logEvent(const char* type, const String& detail) {
  if (eventCount == EVENT_QUEUE_SIZE) {
    eventHead = (eventHead + 1) % EVENT_QUEUE_SIZE;  // full: drop the oldest
    eventCount--;
    droppedEvents++;
  }
  BeaconEvent& event = eventQueue[(eventHead + eventCount) % EVENT_QUEUE_SIZE];
  event.seq = nextEventSeq++;
  event.atMs = millis();
  event.epoch = ntpSynced() ? time(nullptr) : 0;
  strncpy(event.type, type, sizeof(event.type) - 1);
  event.type[sizeof(event.type) - 1] = '\0';
  strncpy(event.detail, detail.c_str(), sizeof(event.detail) - 1);
  event.detail[sizeof(event.detail) - 1] = '\0';
  eventCount++;
}

void acknowledgeEvents(uint32_t seq) {
  while (eventCount > 0 && eventQueue[eventHead].seq <= seq) {
    eventHead = (eventHead + 1) % EVENT_QUEUE_SIZE;
    eventCount--;
  }
  if (seq >= eventsInFlightUpTo) {
    eventsInFlightUpTo = 0;
  }
}

String jsonEscape(const char* text) {
  String out;
  for (const char* c = text; *c; c++) {
    if (*c == '"' || *c == '\\') {
      out += '\\';
    }
    if ((unsigned char)*c >= 0x20) {
      out += *c;
    }
  }
  return out;
}

// Restart cause kept in RTC memory, which survives ESP.restart() but not a power loss.
// The first 128 bytes of user RTC memory hold the bootloader's OTA command (eboot): writing there after
// Update.end() cancels the copy of the new image, so the cause lives at block 64 (byte 256).
const uint32_t RTC_CAUSE_OFFSET = 64;
const uint32_t RTC_CAUSE_MAGIC = 0xBEAC0001;
struct RtcCause {
  uint32_t magic;
  char cause[12];
};

void rememberRestartCause(const char* cause) {
  RtcCause data;
  data.magic = RTC_CAUSE_MAGIC;
  strncpy(data.cause, cause, sizeof(data.cause) - 1);
  data.cause[sizeof(data.cause) - 1] = '\0';
  ESP.rtcUserMemoryWrite(RTC_CAUSE_OFFSET, (uint32_t*)&data, sizeof(data));
}

void clearRestartCause() {
  RtcCause data;
  memset(&data, 0, sizeof(data));
  ESP.rtcUserMemoryWrite(RTC_CAUSE_OFFSET, (uint32_t*)&data, sizeof(data));
}

String takeRestartCause() {
  RtcCause data;
  String cause;
  if (ESP.rtcUserMemoryRead(RTC_CAUSE_OFFSET, (uint32_t*)&data, sizeof(data)) && data.magic == RTC_CAUSE_MAGIC) {
    data.cause[sizeof(data.cause) - 1] = '\0';
    cause = data.cause;
  }
  data.magic = 0;
  ESP.rtcUserMemoryWrite(RTC_CAUSE_OFFSET, (uint32_t*)&data, sizeof(data));
  return cause;
}

String getTimestamp() {
  char timestamp[80];

  if (ntpSynced()) {
    time_t now = time(nullptr);
    struct tm* timeinfo = localtime(&now);
    snprintf(timestamp, sizeof(timestamp), "[%04d-%02d-%02d %02d:%02d:%02d]",
            timeinfo->tm_year + 1900, timeinfo->tm_mon + 1, timeinfo->tm_mday,
            timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec);
  } else {
    // Fallback to uptime-based timestamp
    unsigned long ms = millis();
    unsigned long seconds = ms / 1000;
    unsigned long minutes = seconds / 60;
    unsigned long hours = minutes / 60;
    snprintf(timestamp, sizeof(timestamp), "[%02lu:%02lu:%02lu.%03lu]",
            hours % 24, minutes % 60, seconds % 60, ms % 1000);
  }

  return String(timestamp);
}

void logPrint(String message) {
  Serial.print(getTimestamp());
  Serial.print(" ");
  Serial.print(message);
}

void logPrintln(String message) {
  Serial.print(getTimestamp());
  Serial.print(" ");
  Serial.println(message);
}

const char* linkStateName(LinkState state) {
  switch (state) {
    case LINK_OK: return "OK";
    case LINK_NO_WIFI: return "NO WIFI";
    case LINK_NO_SERVER: return "NO SERVER DATA";
  }
  return "?";
}

const char* disconnectReasonName(WiFiDisconnectReason reason) {
  switch (reason) {
    case WIFI_DISCONNECT_REASON_AUTH_EXPIRE: return "AUTH_EXPIRE";
    case WIFI_DISCONNECT_REASON_AUTH_LEAVE: return "AUTH_LEAVE";
    case WIFI_DISCONNECT_REASON_ASSOC_EXPIRE: return "ASSOC_EXPIRE";
    case WIFI_DISCONNECT_REASON_ASSOC_LEAVE: return "ASSOC_LEAVE";
    case WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT: return "4WAY_HANDSHAKE_TIMEOUT";
    case WIFI_DISCONNECT_REASON_BEACON_TIMEOUT: return "BEACON_TIMEOUT (AP out of reach)";
    case WIFI_DISCONNECT_REASON_NO_AP_FOUND: return "NO_AP_FOUND";
    case WIFI_DISCONNECT_REASON_AUTH_FAIL: return "AUTH_FAIL (check password)";
    case WIFI_DISCONNECT_REASON_ASSOC_FAIL: return "ASSOC_FAIL";
    case WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT: return "HANDSHAKE_TIMEOUT";
    default: return "OTHER";
  }
}

const char* signalQuality(int rssi) {
  if (rssi >= -50) return "Excellent";
  if (rssi >= -60) return "Good";
  if (rssi >= -70) return "Fair";
  if (rssi >= -80) return "Weak";
  return "Very Weak";
}

// ---------- Beacon output ----------

void writeLampDuty(uint32_t duty) {
  if (duty == lampDuty) {
    return;
  }
  lampDuty = duty;
  analogWrite(BEACON_PIN, duty);  // 0 = constantly low, LAMP_PWM_RANGE = constantly high
}

// Called every loop: switches the lamp and drives the soft start ramp
void setLamp(bool on) {
  unsigned long now = millis();

  if (on != lampOn) {
    lampOn = on;
    digitalWrite(LED_BUILTIN, on ? LOW : HIGH);  // built-in LED is active LOW
    if (on) {
      lampOnSince = now;
      // Kept in RTC memory: if the board browns out while the lamp starts, the next start reports it
      rememberRestartCause("lamp");
      lampStartPending = true;
    } else if (lampStartPending) {
      clearRestartCause();
      lampStartPending = false;
    }
#ifdef LAMP_DEBUG
    logPrintln(on ? "lamp on" : "lamp off");
#endif
  }

  if (!lampOn) {
    writeLampDuty(0);
    return;
  }

  unsigned long elapsed = now - lampOnSince;
  uint32_t duty = LAMP_PWM_RANGE;
  if (elapsed < SOFT_START_MS) {
    duty = LAMP_PWM_RANGE * elapsed / SOFT_START_MS;
    if (duty == 0) {
      duty = 1;
    }
  }
  writeLampDuty(duty);

  if (lampStartPending && elapsed >= SOFT_START_MS + LAMP_STABLE_MS) {
    clearRestartCause();
    lampStartPending = false;
  }
}

// Before anything that blocks (scan, connect) drop a fault blip, so it cannot stretch
void settleLamp() {
  setLamp(beaconCommandedOn);
}

bool faultSignalActive() {
  return !beaconCommandedOn && linkState != LINK_OK;
}

unsigned long faultBlips() {
  return linkState == LINK_NO_WIFI ? 2 : 1;
}

unsigned long blipOnMs() {
  return SOFT_START_MS + (linkState == LINK_NO_WIFI ? BLIP_ON_NO_WIFI_MS : BLIP_ON_NO_SERVER_MS);
}

unsigned long blipSlotMs() {
  return blipOnMs() + BLIP_OFF_MS;
}

void updateLamp(unsigned long now) {
  bool on = beaconCommandedOn;

  if (faultSignalActive() && now - faultSince >= FAULT_GRACE_MS) {
    unsigned long phase = (now - faultSince - FAULT_GRACE_MS) % FAULT_SIGNAL_PERIOD_MS;
    if (phase < faultBlips() * blipSlotMs()) {
      on = (phase % blipSlotMs()) < blipOnMs();
    }
  }

  setLamp(on);
}

// True while a fault pattern runs or starts within BLOCKING_GUARD_MS
bool faultSignalBusy(unsigned long now) {
  if (!faultSignalActive()) {
    return false;
  }
  unsigned long elapsed = now - faultSince;
  if (elapsed < FAULT_GRACE_MS) {
    return elapsed + BLOCKING_GUARD_MS >= FAULT_GRACE_MS;
  }
  unsigned long phase = (elapsed - FAULT_GRACE_MS) % FAULT_SIGNAL_PERIOD_MS;
  return phase < faultBlips() * blipSlotMs() || phase + BLOCKING_GUARD_MS >= FAULT_SIGNAL_PERIOD_MS;
}

void setBeaconCommand(bool on) {
  if (on != beaconCommandedOn) {
    logPrintln(on ? "Turn beacon ON" : "Turn beacon OFF");
    logEvent(on ? "beacon_on" : "beacon_off", "");
  }
  beaconCommandedOn = on;
}

// ---------- Wi-Fi ----------

int findStrongestAP(int networkCount) {
  int bestIndex = -1;
  int bestRSSI = -999;

  for (int i = 0; i < networkCount; i++) {
    if (WiFi.SSID(i) == WIFI_SSID && WiFi.RSSI(i) > bestRSSI) {
      bestRSSI = WiFi.RSSI(i);
      bestIndex = i;
    }
  }
  return bestIndex;
}

int scanAndPrintNetworks() {
  logPrintln("Scanning for WiFi networks...");
  int n = WiFi.scanNetworks();

  if (n <= 0) {
    logPrintln("No networks found");
    return n;
  }

  int targetCount = 0;
  logPrint("Found ");
  Serial.print(n);
  Serial.println(" networks:");
  for (int i = 0; i < n; i++) {
    logPrint("  ");
    Serial.print(i + 1);
    Serial.print(": ");
    Serial.print(WiFi.SSID(i));
    Serial.print(" (");
    Serial.print(WiFi.RSSI(i));
    Serial.print(" dBm, ch ");
    Serial.print(WiFi.channel(i));
    Serial.print(") [");
    Serial.print(WiFi.BSSIDstr(i));
    Serial.print("]");
    if (WiFi.SSID(i) == WIFI_SSID) {
      targetCount++;
      Serial.print(" <- TARGET");
    }
    Serial.println();
  }

  logPrint("APs with target SSID: ");
  Serial.println(targetCount);
  return n;
}

void connectWiFi() {
  settleLamp();
  WiFi.disconnect();
  delay(100);

  int n = scanAndPrintNetworks();

  if (strlen(WIFI_BSSID) > 0) {
    uint8_t bssid[6];
    sscanf(WIFI_BSSID, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx",
           &bssid[0], &bssid[1], &bssid[2], &bssid[3], &bssid[4], &bssid[5]);
    logPrint("Connecting to pinned BSSID: ");
    Serial.println(WIFI_BSSID);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, 0, bssid, true);
    return;
  }

  int strongest = n > 0 ? findStrongestAP(n) : -1;
  if (strongest >= 0) {
    logPrint("Connecting to strongest AP: ");
    Serial.print(WiFi.BSSIDstr(strongest));
    Serial.print(" (");
    Serial.print(WiFi.RSSI(strongest));
    Serial.print(" dBm, ch ");
    Serial.print(WiFi.channel(strongest));
    Serial.println(")");
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, WiFi.channel(strongest), WiFi.BSSID(strongest), true);
  } else {
    logPrintln("Target SSID not in scan, trying anyway...");
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

void setupWiFi() {
  WiFi.persistent(false);              // do not wear flash with credentials
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);  // modem sleep makes the ESP8266 miss packets and drop off APs
  WiFi.setAutoReconnect(true);
  WiFi.hostname(WIFI_HOSTNAME);

  wifiDisconnectedHandler = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected& event) {
    wifiDisconnectCount++;
    if (wifiUp) {  // only the transition, not every failed reconnect attempt
      wifiUp = false;
      wifiDownAt = millis();
      logEvent("wifi_down", "code=" + String(event.reason) + ";reason=" + disconnectReasonName(event.reason));
    }
    logPrint("WiFi disconnected, reason ");
    Serial.print(event.reason);
    Serial.print(" ");
    Serial.println(disconnectReasonName(event.reason));
  });

  wifiGotIpHandler = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP& event) {
    if (!wifiUp) {
      wifiUp = true;
      String bssid = WiFi.BSSIDstr();
      logEvent("wifi_up", "down=" + String((millis() - wifiDownAt) / 1000) + ";ap=" + bssid.substring(bssid.length() - 5) +
                              ";rssi=" + String(WiFi.RSSI()));
    }
    logPrint("WiFi connected, IP ");
    Serial.print(event.ip);
    Serial.print(", BSSID ");
    Serial.print(WiFi.BSSIDstr());
    Serial.print(", RSSI ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
  });

  logPrint("Target SSID: ");
  Serial.println(WIFI_SSID);
  connectWiFi();
  lastWifiRescanAt = millis();
}

// ---------- OTA ----------

// Firmware upload over the LAN (espota, UDP 8266), password protected; see wi-fi/ota-upload.sh
void setupOTA() {
  ArduinoOTA.setHostname(WIFI_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);

  ArduinoOTA.onStart([]() {
    settleLamp();  // no fault flash stuck on while the upload blocks the loop
    logPrintln("OTA update started");
    logEvent("ota_start", "");
    sendEvents(millis(), true);  // the upload blocks the loop, then the board restarts
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    static unsigned int lastQuarter = 0;
    unsigned int quarter = progress * 4 / total;
    if (quarter != lastQuarter) {
      lastQuarter = quarter;
      logPrint("OTA progress ");
      Serial.print(quarter * 25);
      Serial.println(" %");
    }
  });
  ArduinoOTA.onEnd([]() {
    logPrintln("OTA update done, restarting");
    rememberRestartCause("ota");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    logPrint("OTA error ");
    Serial.println(error);  // 0 auth, 1 begin, 2 connect, 3 receive, 4 end
    logEvent("ota_error", "code=" + String(error));
  });

  ArduinoOTA.begin();
  logPrint("OTA ready at ");
  Serial.print(WiFi.localIP());
  Serial.print(" / ");
  Serial.print(WIFI_HOSTNAME);
  Serial.println(".local");
}

// ---------- Status page ----------

// Status JSON for the local /status page and the report to the server.
// The local page adds the LAN IP; the report leaves it out.
String buildStatusJson(bool includeIp) {
  unsigned long now = millis();
  String json = "{";
  json += "\"link\":\"" + String(linkStateName(linkState)) + "\"";
  json += ",\"beacon\":\"" + String(beaconCommandedOn ? "ON" : "OFF") + "\"";
  json += ",\"lampOn\":" + String(lampOn ? "true" : "false");
  json += ",\"websocketConnected\":" + String(wsConnected ? "true" : "false");
  json += ",\"lastCommandAgeS\":" + (hasCommand ? String((now - lastCommandAt) / 1000) : String("null"));
  json += ",\"websocketConnects\":" + String(wsConnectCount);
  json += ",\"wifiDisconnects\":" + String(wifiDisconnectCount);
  json += ",\"rssi\":" + String(WiFi.RSSI());
  json += ",\"bssid\":\"" + WiFi.BSSIDstr() + "\"";
  if (includeIp) {
    json += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  }
  json += ",\"uptimeS\":" + String(now / 1000);
  json += ",\"freeHeap\":" + String(ESP.getFreeHeap());
  json += ",\"resetReason\":\"" + ESP.getResetReason() + "\"";
  json += ",\"firmwareBuild\":\"" + String(FIRMWARE_BUILD) + "\"";
  json += ",\"firmwareCommit\":\"" + String(FIRMWARE_COMMIT) + "\"";
  json += "}";
  return json;
}

// GET http://beacon-alerting.local/status: read-only JSON for checks without a USB cable
void handleStatus() {
  statusServer.send(200, "application/json", buildStatusJson(true));
}

void setupStatusServer() {
  statusServer.on("/", HTTP_GET, handleStatus);
  statusServer.on("/status", HTTP_GET, handleStatus);
  statusServer.onNotFound([]() {
    statusServer.send(404, "text/plain", "Not found");
  });
  statusServer.begin();
  logPrintln("Status page at /status");
}

void superviseWiFi(unsigned long now) {
  if (WiFi.status() == WL_CONNECTED) {
    wifiDownSince = 0;
    if (!networkServicesStarted) {
      setupOTA();
      setupStatusServer();
      networkServicesStarted = true;
    }
    if (!timeConfigured) {
      configTime(TZ_INFO, NTP_SERVER);  // syncs in the background
      timeConfigured = true;
    }
    return;
  }

  if (wifiDownSince == 0) {
    wifiDownSince = now;
  }

  // The SDK keeps retrying the same AP; after a while rescan so we can move to another one
  if (now - wifiDownSince >= WIFI_RESCAN_MS && now - lastWifiRescanAt >= WIFI_RESCAN_MS && !faultSignalBusy(now)) {
    logPrintln("WiFi still down, rescanning for a better AP");
    connectWiFi();
    lastWifiRescanAt = millis();
  }
}

// ---------- WebSocket ----------

void onMessageCallback(WebsocketsMessage message) {
  const String msg = message.data();

  if (msg == "ON" || msg == "OFF") {
    lastCommandAt = millis();
    hasCommand = true;
    setBeaconCommand(msg == "ON");
  } else if (msg.startsWith("ACK ")) {
    acknowledgeEvents((uint32_t)strtoul(msg.c_str() + 4, nullptr, 10));
  } else {
    logPrint("Unexpected message: ");
    Serial.println(msg);
  }
}

void onEventsCallback(WebsocketsEvent event, String) {
  if (event == WebsocketsEvent::ConnectionClosed) {
    logPrintln("Websocket closed");
  }
}

void connectWebsocket() {
  settleLamp();
  logPrint("Connecting to websocket server ");
  Serial.println(WEBSOCKETS_SERVER_HOST);

  if (client.connect(WEBSOCKETS_SERVER_HOST, WEBSOCKETS_SERVER_PORT, "/")) {
    logPrintln("Websocket connected");
    wsConnectCount++;
    logEvent("server_up", "down=" + String((millis() - serverDownAt) / 1000));
    eventsInFlightUpTo = 0;  // resend whatever the last connection did not acknowledge
    client.send("Hello Server");
    wsConnected = true;
    wsConnectedAt = millis();  // start the silence timer now
    // First report once the first ON/OFF (sent every 5 s) has updated the link state, not with the stale one
    lastStatusReportAt = millis() - STATUS_REPORT_MS + STATUS_FIRST_REPORT_DELAY_MS;
    wsRetryDelayMs = WS_RETRY_MIN_MS;
  } else {
    logPrint("Websocket connection failed, next try in ");
    Serial.print(wsRetryDelayMs / 1000);
    Serial.println(" s");
    nextWsAttemptAt = millis() + wsRetryDelayMs;
    wsRetryDelayMs = min(wsRetryDelayMs * 2, WS_RETRY_MAX_MS);
  }
}

void dropWebsocket(const char* why, const char* code) {
  logPrint("Dropping websocket: ");
  Serial.println(why);
  serverDownAt = millis();
  logEvent("server_down", String("why=") + code);
  client.close();
  wsConnected = false;
  nextWsAttemptAt = millis();  // reconnect right away
}

void superviseWebsocket(unsigned long now) {
  if (WiFi.status() != WL_CONNECTED) {
    if (wsConnected) {
      dropWebsocket("WiFi down", "wifi");
    }
    return;
  }

  if (wsConnected) {
    client.poll();
    if (!client.available()) {
      wsConnected = false;
      nextWsAttemptAt = millis();
      logPrintln("Websocket connection lost");
      serverDownAt = millis();
      logEvent("server_down", "why=lost");
    } else if (millis() - max(wsConnectedAt, lastCommandAt) > MESSAGE_TIMEOUT_MS) {
      dropWebsocket("no ON/OFF from server for 20 s (dead connection)", "dead");
    }
    return;
  }

  if ((long)(now - nextWsAttemptAt) >= 0 && !faultSignalBusy(now)) {
    connectWebsocket();
  }
}

// ---------- Link state and diagnostics ----------

void updateLinkState(unsigned long now) {
  LinkState next;
  if (WiFi.status() != WL_CONNECTED) {
    next = LINK_NO_WIFI;
  } else if (!wsConnected || !hasCommand || now - lastCommandAt > MESSAGE_TIMEOUT_MS) {
    // Connected is not enough: only a fresh ON/OFF proves alerts can reach us
    next = LINK_NO_SERVER;
  } else {
    next = LINK_OK;
  }

  if (next == linkState) {
    return;
  }

  // Start the fault timer when leaving OK; NO WIFI <-> NO SERVER keeps it running
  if (linkState == LINK_OK) {
    faultSince = now;
  }
  logPrint("Link state: ");
  Serial.print(linkStateName(linkState));
  Serial.print(" -> ");
  Serial.println(linkStateName(next));
  linkState = next;
}

void logStatus(unsigned long now) {
  if (now - lastStatusLogAt < STATUS_LOG_MS) {
    return;
  }
  lastStatusLogAt = now;

  logPrint("Status: link ");
  Serial.print(linkStateName(linkState));
  Serial.print(", beacon ");
  Serial.print(beaconCommandedOn ? "ON" : "OFF");
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(", RSSI ");
    Serial.print(WiFi.RSSI());
    Serial.print(" dBm (");
    Serial.print(signalQuality(WiFi.RSSI()));
    Serial.print("), BSSID ");
    Serial.print(WiFi.BSSIDstr());
    Serial.print(", IP ");
    Serial.print(WiFi.localIP());
  }
  if (hasCommand) {
    Serial.print(", last ON/OFF ");
    Serial.print((now - lastCommandAt) / 1000);
    Serial.print(" s ago");
  }
  Serial.print(", uptime ");
  Serial.print(now / 60000);
  Serial.print(" min, heap ");
  Serial.println(ESP.getFreeHeap());
}

void rebootIfStuck(unsigned long now) {
  if (linkState != LINK_OK && now - faultSince >= REBOOT_AFTER_MS) {
    logPrintln("No working link for 10 min, restarting");
    rememberRestartCause("stuck");
    delay(100);
    ESP.restart();
  }
}

void setup() {
  Serial.begin(SERIAL_DEBUG_BAUD);
  delay(100);
  Serial.println();
  logPrintln("========== BOOT ==========");
  logPrint("Beacon Alert System starting, reset reason: ");
  Serial.println(ESP.getResetReason());
  logPrint("Firmware commit ");
  Serial.println(FIRMWARE_COMMIT);

  pinMode(LED_BUILTIN, OUTPUT);
  analogWriteFreq(LAMP_PWM_FREQ_HZ);
  analogWriteRange(LAMP_PWM_RANGE);
  pinMode(BEACON_PIN, OUTPUT);
  digitalWrite(BEACON_PIN, LOW);
  digitalWrite(LED_BUILTIN, HIGH);

  client.onMessage(onMessageCallback);
  client.onEvent(onEventsCallback);

  bootId = ESP.random();
  String cause = takeRestartCause();
  logEvent("boot", "reason=" + ESP.getResetReason() + (cause.length() ? ";cause=" + cause : "") + ";fw=" + FIRMWARE_COMMIT);

  setupWiFi();
  faultSince = millis();  // count boot as a fault until the link is up
  logPrintln("Setup complete");
}

// Sends up to EVENTS_PER_MESSAGE queued events as "EVENTS <token> <json>"; the server answers "ACK <seq>".
// Unacknowledged events go again after EVENT_RESEND_MS or on the next connection.
void sendEvents(unsigned long now, bool force) {
  if (!wsConnected || eventCount == 0) {
    return;
  }
  if (!force && eventsInFlightUpTo != 0 && now - lastEventSendAt < EVENT_RESEND_MS) {
    return;
  }
  uint8_t count = eventCount < EVENTS_PER_MESSAGE ? eventCount : EVENTS_PER_MESSAGE;
  String json = "{\"boot\":" + String(bootId) + ",\"up\":" + String(now / 1000) + ",\"dropped\":" +
                String(droppedEvents) + ",\"events\":[";
  for (uint8_t i = 0; i < count; i++) {
    const BeaconEvent& event = eventQueue[(eventHead + i) % EVENT_QUEUE_SIZE];
    time_t epoch = event.epoch;
    if (epoch == 0 && ntpSynced()) {
      epoch = time(nullptr) - (time_t)((now - event.atMs) / 1000);  // happened before the clock was set
    }
    if (i > 0) {
      json += ",";
    }
    json += "{\"seq\":" + String(event.seq) + ",\"ts\":" + (epoch ? String((uint32_t)epoch) : String("null")) +
            ",\"up\":" + String(event.atMs / 1000) + ",\"type\":\"" + jsonEscape(event.type) + "\",\"detail\":\"" +
            jsonEscape(event.detail) + "\"}";
    eventsInFlightUpTo = event.seq;
  }
  json += "]}";
  client.send("EVENTS " + String(STATUS_TOKEN) + " " + json);
  lastEventSendAt = now;
}

// Sends "STATUS {json}" over the websocket; the worker keeps it for the status page
void reportStatus() {
  lastStatusReportAt = millis();
  client.send("STATUS " + String(STATUS_TOKEN) + " " + buildStatusJson(false));
}

void reportStatusPeriodically(unsigned long now) {
  if (wsConnected && now - lastStatusReportAt >= STATUS_REPORT_MS) {
    reportStatus();
  }
}

void loop() {
  unsigned long now = millis();

  superviseWiFi(now);
  if (networkServicesStarted) {
    ArduinoOTA.handle();
    statusServer.handleClient();
  }
  superviseWebsocket(now);

  now = millis();
  updateLinkState(now);
  updateLamp(now);
  logStatus(now);
  reportStatusPeriodically(now);
  sendEvents(now, false);
  rebootIfStuck(now);

  delay(10);
}
