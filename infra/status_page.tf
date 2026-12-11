# Status page on Cloudflare Pages behind Cloudflare Access with Google login only.
# The content (../status-page) is uploaded by infra/apply.sh with wrangler after the apply, so the page never
# goes live before Access protects it.

resource "cloudflare_pages_project" "status" {
  account_id        = var.cloudflare_account_id
  name              = "beacon-status"
  production_branch = "main"

  # Previews get the same settings: the API wants fail_open equal in both, and Access covers them too
  deployment_configs = {
    production = {
      compatibility_date = "2024-09-23"
      fail_open          = false
      kv_namespaces = {
        BEACON_ALERTS_KV = {
          namespace_id = var.beacon_alerts_kv_namespace_id
        }
      }
    }
    preview = {
      compatibility_date = "2024-09-23"
      fail_open          = false
      kv_namespaces = {
        BEACON_ALERTS_KV = {
          namespace_id = var.beacon_alerts_kv_namespace_id
        }
      }
    }
  }
}

resource "cloudflare_zero_trust_access_identity_provider" "google" {
  account_id = var.cloudflare_account_id
  name       = "Google"
  type       = "google"

  config = {
    client_id     = var.google_client_id
    client_secret = var.google_client_secret
  }
}

resource "cloudflare_zero_trust_access_policy" "status_viewers" {
  account_id = var.cloudflare_account_id
  name       = "Beacon status viewers"
  decision   = "allow"

  include = [
    for email_address in var.status_allowed_emails : {
      email = {
        email = email_address
      }
    }
  ]
}

resource "cloudflare_zero_trust_access_application" "status" {
  account_id                = var.cloudflare_account_id
  name                      = "Beacon status"
  type                      = "self_hosted"
  domain                    = cloudflare_pages_project.status.subdomain
  session_duration          = "168h"
  allowed_idps              = [cloudflare_zero_trust_access_identity_provider.google.id]
  auto_redirect_to_identity = true

  # Production and every deployment preview (<hash>.<project>.pages.dev)
  destinations = [
    {
      type = "public"
      uri  = cloudflare_pages_project.status.subdomain
    },
    {
      type = "public"
      uri  = "*.${cloudflare_pages_project.status.subdomain}"
    },
  ]

  policies = [{
    id         = cloudflare_zero_trust_access_policy.status_viewers.id
    precedence = 1
  }]
}
