# Cloudflare token with Account · Workers Scripts · Edit.
variable "cloudflare_api_token" {
  type      = string
  sensitive = true
}

# Looked up by infra/apply.sh from the token.
variable "cloudflare_account_id" {
  type = string
}

# The KV namespace the Opsgenie consumer writes activeAlerts to. infra/apply.sh reads it from the deployed
# Worker's binding; the namespace itself is not managed here.
variable "beacon_alerts_kv_namespace_id" {
  type = string
}

# R2 bucket that holds the state (S3 API).
variable "state_bucket" {
  type = string
}

# Encrypts state and plans (OpenTofu pbkdf2 + aes_gcm), at least 16 characters.
variable "state_passphrase" {
  type      = string
  sensitive = true
}

# Shared secret of the beacon's status reports; the same value is STATUS_TOKEN in wi-fi/wifi/secrets.h.
variable "beacon_status_token" {
  type      = string
  sensitive = true
}
