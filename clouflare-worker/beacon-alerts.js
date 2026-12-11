const STATE_INTERVAL_MS = 5000;

// Status reports from the beacon ("STATUS <token> <json>", once a minute) feed the status page.
// KV allows few writes a day, so a report is stored only every 5 minutes or when something important changes.
const STATUS_KEY = "beaconStatus";
const STATUS_WRITE_INTERVAL_MS = 5 * 60 * 1000;
const STATUS_MAX_LENGTH = 2048;

// Event log ("EVENTS <token> <json>"): stored in D1, acknowledged with "ACK <seq>" so the beacon can drop them.
const EVENTS_MAX_LENGTH = 6144;
const EVENTS_PER_MESSAGE_MAX = 20;
const EVENT_DETAIL_MAX_LENGTH = 120;
const EVENT_RETENTION_S = 30 * 24 * 60 * 60;
const EVENT_TYPES = new Set([
  "boot", "wifi_down", "wifi_up", "server_down", "server_up", "beacon_on", "beacon_off", "ota_start", "ota_error",
]);
const UINT32_MAX = 4294967295;

const isUint32 = (value) => Number.isInteger(value) && value >= 0 && value <= UINT32_MAX;

const sameToken = (a, b) => {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) {
    return false;
  }
  let diff = 0;
  for (let i = 0; i < a.length; i++) {
    diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  }
  return diff === 0;
};

// Parses "<KIND> <token> <json>"; returns the JSON object or null when the message is not valid
const parseTokenMessage = (data, kind, maxLength, expectedToken) => {
  const prefix = `${kind} `;
  if (typeof data !== "string" || data.length > maxLength || !data.startsWith(prefix)) {
    return null;
  }
  const rest = data.slice(prefix.length);
  const space = rest.indexOf(" ");
  if (space < 0 || !sameToken(rest.slice(0, space), expectedToken)) {
    return null;
  }
  try {
    const value = JSON.parse(rest.slice(space + 1));
    return value && typeof value === "object" && !Array.isArray(value) ? value : null;
  } catch {
    return null;
  }
};

const parseStatusReport = (data, expectedToken) =>
  parseTokenMessage(data, "STATUS", STATUS_MAX_LENGTH, expectedToken);

// Validates an EVENTS batch; returns { boot, up, dropped, events } or null
const parseEventBatch = (data, expectedToken) => {
  const batch = parseTokenMessage(data, "EVENTS", EVENTS_MAX_LENGTH, expectedToken);
  if (!batch || !isUint32(batch.boot) || !isUint32(batch.up) || !Array.isArray(batch.events)) {
    return null;
  }
  if (batch.events.length === 0 || batch.events.length > EVENTS_PER_MESSAGE_MAX) {
    return null;
  }
  const valid = batch.events.every((event) =>
    event && isUint32(event.seq) && event.seq > 0 && isUint32(event.up) && event.up <= batch.up &&
    (event.ts === null || isUint32(event.ts)) && EVENT_TYPES.has(event.type) &&
    typeof event.detail === "string" && event.detail.length <= EVENT_DETAIL_MAX_LENGTH);
  if (!valid) {
    return null;
  }
  return {
    boot: batch.boot,
    up: batch.up,
    dropped: isUint32(batch.dropped) ? batch.dropped : 0,
    events: batch.events,
  };
};

const shouldStoreStatus = (previous, status, now) => {
  if (!previous || !previous.status || !previous.receivedAt) {
    return true;
  }
  if (now - Date.parse(previous.receivedAt) >= STATUS_WRITE_INTERVAL_MS) {
    return true;
  }
  const last = previous.status;
  const rebooted = typeof status.uptimeS === "number" && status.uptimeS < last.uptimeS;
  return last.beacon !== status.beacon || last.firmwareBuild !== status.firmwareBuild || rebooted;
};

export default {
  async fetch(request, env) {
    const upgradeHeader = request.headers.get("Upgrade");

    if (!upgradeHeader || upgradeHeader !== "websocket") {
      return new Response("Expected Upgrade: websocket", { status: 426 });
    }

    const webSocketPair = new WebSocketPair();
    const [client, server] = Object.values(webSocketPair);

    server.accept();

    let closed = false;
    let storedStatus;  // last stored record, read from KV on the first report of this connection

    // Send nothing when KV fails: the beacon treats 20 s of silence as a fault and flashes once
    const sendState = async () => {
      if (closed) {
        return;
      }
      try {
        const activeAlerts = await env.BEACON_ALERTS_KV.get("activeAlerts", "json");
        const on = Array.isArray(activeAlerts) && activeAlerts.length > 0;
        if (!closed) {
          server.send(on ? "ON" : "OFF");
        }
      } catch (error) {
        console.error("Failed to send beacon state", error);
      }
    };

    const storeStatus = async (status) => {
      try {
        if (storedStatus === undefined) {
          storedStatus = await env.BEACON_ALERTS_KV.get(STATUS_KEY, "json");
        }
        const now = Date.now();
        if (!shouldStoreStatus(storedStatus, status, now)) {
          return;
        }
        const record = { receivedAt: new Date(now).toISOString(), status };
        await env.BEACON_ALERTS_KV.put(STATUS_KEY, JSON.stringify(record));
        storedStatus = record;
      } catch (error) {
        console.error("Failed to store beacon status", error);
      }
    };

    let retentionDone = false;

    // Insert or ignore (boot_id, seq) duplicates from resends, then acknowledge the highest seq
    const storeEvents = async (batch) => {
      if (!env.EVENTS_DB) {
        return;  // no database bound: do not acknowledge, the beacon keeps its queue
      }
      try {
        const receivedAt = Math.floor(Date.now() / 1000);
        const insert = env.EVENTS_DB.prepare(
          "INSERT OR IGNORE INTO events (boot_id, seq, at, exact, uptime_s, received_at, type, detail) " +
          "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
        const statements = batch.events.map((event) => {
          const exact = event.ts !== null && event.ts <= receivedAt + 300;
          const at = exact ? event.ts : receivedAt - (batch.up - event.up);
          return insert.bind(batch.boot, event.seq, at, exact ? 1 : 0, event.up, receivedAt, event.type, event.detail);
        });
        if (batch.dropped > 0) {
          statements.push(env.EVENTS_DB.prepare(
            "INSERT OR REPLACE INTO events (boot_id, seq, at, exact, uptime_s, received_at, type, detail) " +
            "VALUES (?1, 0, ?2, 0, ?3, ?2, 'events_dropped', ?4)").bind(
            batch.boot, receivedAt, batch.up, `count=${batch.dropped}`));
        }
        if (!retentionDone) {
          statements.push(env.EVENTS_DB.prepare("DELETE FROM events WHERE at < ?1").bind(receivedAt - EVENT_RETENTION_S));
          retentionDone = true;
        }
        await env.EVENTS_DB.batch(statements);
        if (!closed) {
          server.send(`ACK ${Math.max(...batch.events.map((event) => event.seq))}`);
        }
      } catch (error) {
        console.error("Failed to store beacon events", error);
      }
    };

    const interval = setInterval(sendState, STATE_INTERVAL_MS);

    // Stop polling KV once the socket is gone, or every dead connection keeps reading KV
    const stop = () => {
      if (closed) {
        return;
      }
      closed = true;
      clearInterval(interval);
    };

    server.addEventListener("message", (event) => {
      const data = event.data;
      if (typeof data === "string" && data.startsWith("EVENTS ")) {
        const batch = parseEventBatch(data, env.BEACON_STATUS_TOKEN);
        if (batch) {
          storeEvents(batch);
        }
        return;
      }
      const status = parseStatusReport(data, env.BEACON_STATUS_TOKEN);
      if (status) {
        storeStatus(status);
      } else if (typeof data === "string" && !data.startsWith("STATUS ")) {
        console.log(data.slice(0, 200));
      }
    });

    server.addEventListener("close", () => {
      stop();
      try {
        server.close(1000, "closing");
      } catch (error) {
        // already closed
      }
    });

    server.addEventListener("error", stop);

    // Send the current state right away instead of after the first interval
    sendState();

    return new Response(null, {
      status: 101,
      webSocket: client,
    });
  },
};
