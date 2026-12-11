output "beacon_alerts_script" {
  value = cloudflare_workers_script.beacon_alerts.script_name
}

output "status_page_url" {
  value = "https://${cloudflare_pages_project.status.subdomain}"
}
