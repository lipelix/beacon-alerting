# WebSocket server the beacon connects to: polls KV every 5 s and sends ON/OFF.
# The Opsgenie consumer is not managed here yet: it holds a secret binding.

import {
  to = cloudflare_workers_script.beacon_alerts
  id = "${var.cloudflare_account_id}/beacon-alerts"
}

resource "cloudflare_workers_script" "beacon_alerts" {
  account_id  = var.cloudflare_account_id
  script_name = "beacon-alerts"

  content     = file("${path.module}/../clouflare-worker/beacon-alerts.js")
  main_module = "worker.js"

  # Pinned to what the Worker has run with since 2024: a newer date can change runtime behaviour.
  compatibility_date = "2024-01-31"

  bindings = [
    {
      name         = "BEACON_ALERTS_KV"
      type         = "kv_namespace"
      namespace_id = var.beacon_alerts_kv_namespace_id
    },
    {
      name = "EVENTS_DB"
      type = "d1"
      id   = cloudflare_d1_database.events.id
    },
    {
      # Status reports from the beacon must carry it (STATUS_TOKEN in the firmware's secrets.h)
      name = "BEACON_STATUS_TOKEN"
      type = "secret_text"
      text = var.beacon_status_token
    },
  ]
}
