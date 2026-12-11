#!/usr/bin/env bash
# Deploys the beacon-alerts Worker with OpenTofu. State: encrypted, in Cloudflare R2 (see versions.tf).
#
# Everything comes from the macOS Keychain; save each value once, typed hidden (-w without a value prompts):
#   security add-generic-password -U -s beacon-alerting-infra -a cloudflare_api_token -w   # Workers Scripts Edit
#   security add-generic-password -U -s tofu-state-r2 -a access_key_id -w                  # R2 token for the state
#   security add-generic-password -U -s tofu-state-r2 -a secret_access_key -w               # bucket (Object R/W)
# The state passphrase (beacon-alerting-infra / state_passphrase) is generated on first use: back it up.
# The account id and the KV namespace id are looked up with the Cloudflare token, so neither lands in the repository.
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

for tool in tofu curl python3 security openssl; do
  command -v "$tool" >/dev/null 2>&1 || { echo "Missing required tool: $tool" >&2; exit 1; }
done

# Credentials of other accounts in this shell must not reach the provider or the backend.
unset CF_API_TOKEN CLOUDFLARE_API_TOKEN CLOUDFLARE_API_KEY CLOUDFLARE_EMAIL
unset AWS_PROFILE AWS_SESSION_TOKEN AWS_DEFAULT_PROFILE

# keychain <service> <account>: the saved value, or fail with the command that saves it
keychain() {
  local value
  value="$(security find-generic-password -s "$1" -a "$2" -w 2>/dev/null || true)"
  if [ -z "$value" ]; then
    echo "Missing $1 / $2 in the Keychain. Save it once (typed hidden):" >&2
    echo "  security add-generic-password -U -s $1 -a $2 -w" >&2
    exit 1
  fi
  printf '%s' "$value"
}

AWS_ACCESS_KEY_ID="$(keychain tofu-state-r2 access_key_id)"
AWS_SECRET_ACCESS_KEY="$(keychain tofu-state-r2 secret_access_key)"
export AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY

PASSPHRASE="$(security find-generic-password -s "$SERVICE" -a state_passphrase -w 2>/dev/null || true)"
if [ -z "$PASSPHRASE" ]; then
  PASSPHRASE="$(openssl rand -base64 36)"
  security add-generic-password -U -s "$SERVICE" -a state_passphrase -w "$PASSPHRASE"
  echo "Generated the state passphrase (Keychain $SERVICE / state_passphrase). Back it up: without it the state" >&2
  echo "cannot be read (the import block in workers.tf rebuilds it). Another machine needs the same value." >&2
fi
export TF_VAR_state_passphrase="$PASSPHRASE"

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
