# Personal Cloudflare account token: Account · Workers Scripts · Edit. Used only by infra/apply.sh.
variable "cloudflare_api_token" {
  type      = string
  sensitive = true
}

# Looked up by infra/apply.sh from the token, so no account id lands in the (public) repository.
variable "cloudflare_account_id" {
  type = string
}

# The KV namespace the Opsgenie consumer writes activeAlerts to. infra/apply.sh reads it from the deployed
# Worker's binding; the namespace itself is not managed here.
variable "beacon_alerts_kv_namespace_id" {
  type = string
}

# Encrypts state and plans (OpenTofu pbkdf2 + aes_gcm). Kept in the Keychain by infra/apply.sh; at least 16 chars.
variable "state_passphrase" {
  type      = string
  sensitive = true
}
