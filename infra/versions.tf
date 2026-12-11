terraform {
  required_version = ">= 1.6"

  required_providers {
    cloudflare = {
      source  = "cloudflare/cloudflare"
      version = "5.22.0"
    }
  }

  # Local state (infra/terraform.tfstate, gitignored). HCP Terraform, where the other lipelix stacks keep state,
  # has been suspended since 2026-12-09 after unauthorized access. The state holds no secrets and the import block
  # in workers.tf rebuilds it from Cloudflare; move it with tofu init -migrate-state once a remote backend is chosen.
}

provider "cloudflare" {
  api_token = var.cloudflare_api_token
}
