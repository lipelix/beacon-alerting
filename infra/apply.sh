#!/usr/bin/env bash
# Deploys the beacon-alerts Worker with OpenTofu (>= 1.10). State: encrypted, in Cloudflare R2 (see versions.tf).
#
# Values come from infra/local.env (gitignored, template local.env.example). The account id and the KV namespace
# id are looked up with the Cloudflare token, so neither lands in the repository.
#
#   ./infra/apply.sh          plan, ask, apply
#   ./infra/apply.sh --plan   plan only
#   ./infra/apply.sh --yes    plan and apply without asking
set -euo pipefail

cd "$(dirname "$0")"
SCRIPT_NAME="beacon-alerts"
KV_BINDING="BEACON_ALERTS_KV"
MODE="ask"
case "${1:-}" in
  "") ;;
  --plan) MODE="plan" ;;
  --yes) MODE="yes" ;;
  *) echo "usage: $0 [--plan | --yes]" >&2; exit 2 ;;
esac

for tool in tofu curl python3 npx; do
  command -v "$tool" >/dev/null 2>&1 || { echo "Missing required tool: $tool" >&2; exit 1; }
done

# Credentials of other accounts in this shell must not reach the provider or the backend.
unset CF_API_TOKEN CLOUDFLARE_API_TOKEN CLOUDFLARE_API_KEY CLOUDFLARE_EMAIL
unset AWS_PROFILE AWS_DEFAULT_PROFILE AWS_SESSION_TOKEN AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY

if [ ! -f local.env ]; then
  echo "Missing infra/local.env: copy infra/local.env.example and fill it in." >&2
  exit 1
fi
# shellcheck source=/dev/null
. ./local.env

for name in TF_VAR_cloudflare_api_token AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY TF_VAR_state_bucket TF_VAR_state_passphrase \
  TF_VAR_beacon_status_token TF_VAR_google_client_id TF_VAR_google_client_secret TF_VAR_status_allowed_emails \
  TF_VAR_status_allowed_email_domains; do
  if [ -z "${!name:-}" ]; then
    echo "Missing required value in infra/local.env: $name" >&2
    exit 1
  fi
done
export TF_VAR_cloudflare_api_token AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY TF_VAR_state_bucket TF_VAR_state_passphrase \
  TF_VAR_beacon_status_token TF_VAR_google_client_id TF_VAR_google_client_secret TF_VAR_status_allowed_emails \
  TF_VAR_status_allowed_email_domains

# cf <path>: GET from the Cloudflare API, prints the JSON result or fails with the API errors
cf() {
  curl -sS -m 20 -H "Authorization: Bearer $TF_VAR_cloudflare_api_token" "https://api.cloudflare.com/client/v4$1" |
    python3 -c '
import json, sys
d = json.load(sys.stdin)
if not d.get("success"):
    sys.exit("Cloudflare API error: %s" % d.get("errors"))
print(json.dumps(d["result"]))'
}

TF_VAR_cloudflare_account_id="$(cf /accounts | python3 -c '
import json, sys
accounts = json.load(sys.stdin)
if len(accounts) != 1:
    sys.exit("The token sees %d accounts, expected exactly one" % len(accounts))
print(accounts[0]["id"])')"

TF_VAR_beacon_alerts_kv_namespace_id="$(cf "/accounts/$TF_VAR_cloudflare_account_id/workers/scripts/$SCRIPT_NAME/settings" | python3 -c '
import json, sys
binding = sys.argv[1]
ids = [b["namespace_id"] for b in json.load(sys.stdin).get("bindings", [])
       if b.get("type") == "kv_namespace" and b.get("name") == binding]
if len(ids) != 1:
    sys.exit("Worker has no KV binding %s" % binding)
print(ids[0])' "$KV_BINDING")"
export TF_VAR_cloudflare_account_id TF_VAR_beacon_alerts_kv_namespace_id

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

# Event log schema (idempotent: CREATE ... IF NOT EXISTS)
CLOUDFLARE_API_TOKEN="$TF_VAR_cloudflare_api_token" CLOUDFLARE_ACCOUNT_ID="$TF_VAR_cloudflare_account_id" \
  npx -y wrangler@4 d1 execute beacon-events --remote --yes --file events-schema.sql

# Upload the status page only now, and only when Access protects its domain: never publish it open.
if ! tofu state show cloudflare_zero_trust_access_application.status >/dev/null 2>&1; then
  echo "Access application missing in the state: the status page is not deployed." >&2
  exit 1
fi
echo "Deploying the status page..."
(
  cd ../status-page
  CLOUDFLARE_API_TOKEN="$TF_VAR_cloudflare_api_token" CLOUDFLARE_ACCOUNT_ID="$TF_VAR_cloudflare_account_id" \
    npx -y wrangler@4 pages deploy public --project-name beacon-status --branch main --commit-dirty=true
)
echo "Status page: $(tofu output -raw status_page_url)"
