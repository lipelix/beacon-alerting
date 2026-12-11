-- Beacon event log. Idempotent: infra/apply.sh runs it on every apply.
-- (boot_id, seq) identifies an event; resends after a lost ACK are ignored.
CREATE TABLE IF NOT EXISTS events (
  boot_id     INTEGER NOT NULL,  -- random per firmware start
  seq         INTEGER NOT NULL,  -- per boot, 0 = "events dropped" summary row
  at          INTEGER NOT NULL,  -- unix seconds: device clock when exact, else estimated from uptime
  exact       INTEGER NOT NULL,  -- 1 when the device had NTP time
  uptime_s    INTEGER NOT NULL,
  received_at INTEGER NOT NULL,
  type        TEXT    NOT NULL,
  detail      TEXT    NOT NULL,
  PRIMARY KEY (boot_id, seq)
);

CREATE INDEX IF NOT EXISTS events_at ON events (at);
