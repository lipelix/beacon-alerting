const STATE_INTERVAL_MS = 5000;

// Status reports from the beacon ("STATUS <token> <json>", once a minute) feed the status page.
// KV allows few writes a day, so a report is stored only every 5 minutes or when something important changes.
const STATUS_KEY = "beaconStatus";
const STATUS_WRITE_INTERVAL_MS = 5 * 60 * 1000;
const STATUS_MAX_LENGTH = 2048;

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

// Parses "STATUS <token> <json>"; returns the status object or null when the message is not a valid report
const parseStatusReport = (data, expectedToken) => {
  if (typeof data !== "string" || data.length > STATUS_MAX_LENGTH || !data.startsWith("STATUS ")) {
    return null;
  }
  const rest = data.slice("STATUS ".length);
  const space = rest.indexOf(" ");
  if (space < 0 || !sameToken(rest.slice(0, space), expectedToken)) {
    return null;
  }
  try {
    const status = JSON.parse(rest.slice(space + 1));
    return status && typeof status === "object" && !Array.isArray(status) ? status : null;
  } catch {
    return null;
  }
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
      const status = parseStatusReport(event.data, env.BEACON_STATUS_TOKEN);
      if (status) {
        storeStatus(status);
      } else if (typeof event.data === "string" && !event.data.startsWith("STATUS ")) {
        console.log(event.data.slice(0, 200));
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
