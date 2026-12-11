// GET /api/events?limit=100: the newest beacon events from D1 (30 days are kept).
const DEFAULT_LIMIT = 100;
const MAX_LIMIT = 300;

export async function onRequestGet({ env, request }) {
  const requested = Number.parseInt(new URL(request.url).searchParams.get("limit") || "", 10);
  const limit = Number.isInteger(requested) && requested > 0 ? Math.min(requested, MAX_LIMIT) : DEFAULT_LIMIT;

  const { results } = await env.EVENTS_DB.prepare(
    "SELECT at, exact, type, detail, boot_id AS boot FROM events ORDER BY at DESC, seq DESC LIMIT ?1",
  ).bind(limit).all();

  return Response.json(
    { events: results.map((row) => ({ ...row, exact: row.exact === 1 })) },
    { headers: { "Cache-Control": "no-store" } },
  );
}
