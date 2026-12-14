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

# Google OAuth client for the Access login (redirect URI https://<team>.cloudflareaccess.com/cdn-cgi/access/callback).
variable "google_client_id" {
  type      = string
  sensitive = true
}

variable "google_client_secret" {
  type      = string
  sensitive = true
}

# Single Google accounts allowed to open the status page (outside the allowed domains).
variable "status_allowed_emails" {
  type      = list(string)
  sensitive = true
}

# E-mail domains whose Google accounts may open the status page, e.g. ["example.com"].
variable "status_allowed_email_domains" {
  type      = list(string)
  sensitive = true

  validation {
    condition     = alltrue([for domain in var.status_allowed_email_domains : can(regex("^[a-z0-9.-]+\\.[a-z]{2,}$", domain))])
    error_message = "Domains without @ or wildcards, e.g. example.com."
  }
}
