terraform {
  required_providers {
    cloudflare = {
      source  = "cloudflare/cloudflare"
      version = "5.22.0"
    }
  }

  required_version = ">= 1.10" # use_lockfile on S3, early-evaluated variables in backend and encryption

  # State in Cloudflare R2 (personal account), bucket lipelix-tofu-state, one key per stack. R2 honours the
  # conditional PutObject (If-None-Match) behind use_lockfile, so no lock table is needed. Moved off HCP Terraform,
  # which was suspended on 2026-12-09 after unauthorized access. Credentials: AWS_ACCESS_KEY_ID and
  # AWS_SECRET_ACCESS_KEY from an R2 API token scoped to the bucket (infra/apply.sh sets them).
  backend "s3" {
    bucket = "lipelix-tofu-state"
    key    = "beacon-alerting/terraform.tfstate"
    region = "auto"

    endpoints = {
      s3 = "https://${var.cloudflare_account_id}.r2.cloudflarestorage.com"
    }

    use_lockfile                = true
    use_path_style              = true
    skip_credentials_validation = true
    skip_region_validation      = true
    skip_requesting_account_id  = true
    skip_metadata_api_check     = true
    skip_s3_checksum            = true
  }

  # State and plans are encrypted before they leave this machine: whoever reads the bucket learns nothing.
  # The passphrase is in the Keychain (beacon-alerting-infra / state_passphrase); without it the state cannot be
  # read, but the import block in workers.tf rebuilds it from Cloudflare.
  encryption {
    key_provider "pbkdf2" "state" {
      passphrase = var.state_passphrase
    }

    method "aes_gcm" "state" {
      keys = key_provider.pbkdf2.state
    }

    state {
      method   = method.aes_gcm.state
      enforced = true
    }

    plan {
      method   = method.aes_gcm.state
      enforced = true
    }
  }
}

provider "cloudflare" {
  api_token = var.cloudflare_api_token
}
