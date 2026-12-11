// GET /api/status: the beacon's last stored report plus the current alerts, read from the shared KV namespace.
// The worker stores a report at least every 5 minutes while the beacon is connected, so an older one means offline.
const OFFLINE_AFTER_S = 8 * 60;

export async function onRequestGet({ env }) {
  const [record, activeAlerts] = await Promise.all([
    env.BEACON_ALERTS_KV.get("beaconStatus", "json"),
    env.BEACON_ALERTS_KV.get("activeAlerts", "json"),
  ]);

  const now = Date.now();
  const receivedAt = record && record.receivedAt ? record.receivedAt : null;
  const reportAgeS = receivedAt ? Math.max(0, Math.round((now - Date.parse(receivedAt)) / 1000)) : null;
  const activeCount = Array.isArray(activeAlerts) ? new Set(activeAlerts).size : 0;

  return Response.json(
    {
      now: new Date(now).toISOString(),
      online: reportAgeS !== null && reportAgeS <= OFFLINE_AFTER_S,
      offlineAfterS: OFFLINE_AFTER_S,
      reportAgeS,
      receivedAt,
      beacon: record && record.status ? record.status : null,
      alerts: { active: activeCount },
    },
    { headers: { "Cache-Control": "no-store" } },
  );
}
