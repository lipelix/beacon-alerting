terraform {
  required_version = ">= 1.10" # use_lockfile on S3, early-evaluated variables in backend and encryption

  required_providers {
    cloudflare = {
      source  = "cloudflare/cloudflare"
      version = "5.22.0"
    }
  }

  # State in Cloudflare R2 through the S3 API. R2 honours the conditional PutObject (If-None-Match) behind
  # use_lockfile, so no lock table is needed. Credentials: AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY of an R2
  # API token scoped to the bucket.
  backend "s3" {
    bucket = var.state_bucket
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

  # State and plans are encrypted before they leave the machine. Without the passphrase the state cannot be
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
