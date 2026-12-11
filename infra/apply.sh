#!/usr/bin/env bash
# Deploys the beacon-alerts Worker with OpenTofu (local state in infra/terraform.tfstate, see versions.tf).
#
# The Cloudflare token (personal account, Account · Workers Scripts · Edit) lives in the macOS Keychain, service
# "beacon-alerting-infra", account "cloudflare_api_token". Save it once, typed hidden:
#   security add-generic-password -U -s beacon-alerting-infra -a cloudflare_api_token -w
# The account id and the KV namespace id are looked up with that token, so neither lands in the repository.
#
#   ./infra/apply.sh          plan, ask, apply
#   ./infra/apply.sh --plan   plan only
#   ./infra/apply.sh --yes    plan and apply without asking
set -euo pipefail

cd "$(dirname "$0")"
SERVICE="beacon-alerting-infra"
SCRIPT_NAME="beacon-alerts"
KV_BINDING="BEACON_ALERTS_KV"
MODE="ask"
case "${1:-}" in
  "") ;;
  --plan) MODE="plan" ;;
  --yes) MODE="yes" ;;
  *) echo "usage: $0 [--plan | --yes]" >&2; exit 2 ;;
esac

for tool in tofu curl python3 security; do
  command -v "$tool" >/dev/null 2>&1 || { echo "Missing required tool: $tool" >&2; exit 1; }
done

# Cloudflare credentials of other accounts in this shell must not reach the provider.
unset CF_API_TOKEN CLOUDFLARE_API_TOKEN CLOUDFLARE_API_KEY CLOUDFLARE_EMAIL

TOKEN="$(security find-generic-password -s "$SERVICE" -a cloudflare_api_token -w 2>/dev/null || true)"
if [ -z "$TOKEN" ]; then
  if [ ! -t 0 ]; then
    echo "Missing Cloudflare token. Save it once (typed hidden):" >&2
    echo "  security add-generic-password -U -s $SERVICE -a cloudflare_api_token -w" >&2
    exit 1
  fi
  read -r -s -p "Cloudflare token (personal account, Workers Scripts Edit, hidden): " TOKEN; echo
  TOKEN="$(printf '%s' "$TOKEN" | tr -d '[:space:]')"
  [ -n "$TOKEN" ] || { echo "No token given." >&2; exit 1; }
  security add-generic-password -U -s "$SERVICE" -a cloudflare_api_token -w "$TOKEN"
  echo "Saved in the Keychain."
fi

# cf <path>: GET from the Cloudflare API, prints the JSON result or fails with the API errors
cf() {
  curl -sS -m 20 -H "Authorization: Bearer $TOKEN" "https://api.cloudflare.com/client/v4$1" |
    python3 -c '
import json, sys
d = json.load(sys.stdin)
if not d.get("success"):
    sys.exit("Cloudflare API error: %s" % d.get("errors"))
print(json.dumps(d["result"]))'
}

ACCOUNT_ID="$(cf /accounts | python3 -c '
import json, sys
accounts = json.load(sys.stdin)
if len(accounts) != 1:
    sys.exit("The token sees %d accounts, expected exactly one (the personal account)" % len(accounts))
print(accounts[0]["id"])')"

KV_ID="$(cf "/accounts/$ACCOUNT_ID/workers/scripts/$SCRIPT_NAME/settings" | python3 -c '
import json, sys
binding = sys.argv[1]
ids = [b["namespace_id"] for b in json.load(sys.stdin).get("bindings", [])
       if b.get("type") == "kv_namespace" and b.get("name") == binding]
if len(ids) != 1:
    sys.exit("Worker has no KV binding %s" % binding)
print(ids[0])' "$KV_BINDING")"

export TF_VAR_cloudflare_api_token="$TOKEN"
export TF_VAR_cloudflare_account_id="$ACCOUNT_ID"
export TF_VAR_beacon_alerts_kv_namespace_id="$KV_ID"

tofu init -input=false >/dev/null

PLAN="$(mktemp -t beacon-alerting-plan)"
trap 'rm -f "$PLAN"' EXIT
tofu plan -input=false -out="$PLAN"

case "$MODE" in
  plan) echo "Plan only: nothing was changed."; exit 0 ;;
  ask)
    read -r -p "Apply this plan? Type yes: " answer
    [ "$answer" = "yes" ] || { echo "Nothing was changed."; exit 0; }
    ;;
esac
tofu apply -input=false "$PLAN"
