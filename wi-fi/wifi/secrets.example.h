// Copy to secrets.h (gitignored) and fill in your Wi-Fi credentials.
#define WIFI_SSID "<SSID>"
#define WIFI_PASSWORD "<PASSWORD>"
// Password for firmware upload over the air (wi-fi/ota-upload.sh reads it from secrets.h)
#define OTA_PASSWORD "<OTA_PASSWORD>"
// Shared with the worker (BEACON_STATUS_TOKEN): only reports carrying it reach the status page
#define STATUS_TOKEN "<STATUS_TOKEN>"
