const STATE_INTERVAL_MS = 5000;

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
      console.log(event.data);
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
