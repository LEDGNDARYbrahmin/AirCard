/**
 * ESP32 Portfolio Web Server — "Cosmic Portfolio"
 *
 * Creates a WiFi Access Point with captive portal.
 * When devices connect, they are automatically redirected
 * to a stunning dark-themed portfolio page served from SPIFFS.
 *
 * Features:
 *   - WiFi AP mode (no router needed)
 *   - Captive portal DNS (auto-popup on connect)
 *   - SPIFFS-based web content serving
 *   - mDNS (portfolio.local)
 *   - Live ESP32 stats API (/api/stats)
 *   - Handles captive portal detection URLs for Android/iOS/Windows
 */

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "mdns.h"
#include "nvs_flash.h"

#include "dns_server.h"
#include "qrcode.h"
#include "soc/gpio_num.h"
#include "wifi_config.h"

static const char *TAG = "portfolio";

/* ================================================================
 *  Micro_Web Runtime Config & MWEB Raw Bundle Support
 *
 *  MWEB Binary Layout at 'storage' partition (0x190000):
 *    [0..3]   Magic "MWEB"
 *    [4..7]   uint32_t config_len (little-endian JSON)
 *    [8..11]  uint32_t html_len   (little-endian HTML)
 *    [12..]   config.json bytes followed immediately by index.html
 *
 *  If "MWEB" magic is not present, firmware falls back to SPIFFS
 *  (/data/config.json and /data/index.html).
 * ================================================================ */
#define MWEB_MAGIC "MWEB"
#define MWEB_HEADER_SIZE 12

typedef struct {
  char ssid[33];
  char password[65];
  char hostname[33];
  uint8_t channel;
} micro_web_config_t;

static micro_web_config_t s_cfg;
static const esp_partition_t *s_mweb_part = NULL;
static uint32_t s_mweb_html_offset = 0;
static uint32_t s_mweb_html_len = 0;
static bool s_mweb_active = false;

static void extract_json_string(const char *json, const char *key, char *out,
                                size_t out_size) {
  char pattern[48];
  snprintf(pattern, sizeof(pattern), "\"%s\"", key);
  const char *p = strstr(json, pattern);
  if (!p)
    return;
  p += strlen(pattern);
  while (*p && (*p == ' ' || *p == '\t' || *p == ':'))
    p++;
  if (*p != '"')
    return;
  p++;
  size_t i = 0;
  while (*p && *p != '"' && i < out_size - 1) {
    if (*p == '\\' && *(p + 1)) {
      p++;
    }
    out[i++] = *p++;
  }
  out[i] = '\0';
}

static void parse_runtime_config(const char *json) {
  if (!json)
    return;
  char tmp[65];

  tmp[0] = '\0';
  extract_json_string(json, "ssid", tmp, sizeof(tmp));
  if (tmp[0] != '\0') {
    strlcpy(s_cfg.ssid, tmp, sizeof(s_cfg.ssid));
  }

  tmp[0] = '\0';
  extract_json_string(json, "password", tmp, sizeof(tmp));
  if (strlen(tmp) == 0 || strlen(tmp) >= 8) {
    strlcpy(s_cfg.password, tmp, sizeof(s_cfg.password));
  }

  tmp[0] = '\0';
  extract_json_string(json, "hostname", tmp, sizeof(tmp));
  if (tmp[0] != '\0') {
    strlcpy(s_cfg.hostname, tmp, sizeof(s_cfg.hostname));
  }
}

static bool try_init_mweb_bundle(void) {
  const esp_partition_t *part = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
  if (!part)
    return false;

  uint8_t hdr[MWEB_HEADER_SIZE];
  if (esp_partition_read(part, 0, hdr, sizeof(hdr)) != ESP_OK)
    return false;

  if (memcmp(hdr, MWEB_MAGIC, 4) != 0)
    return false;

  uint32_t cfg_len = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                     ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
  uint32_t html_len = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) |
                      ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);

  if (cfg_len > 2048 || html_len == 0 ||
      (MWEB_HEADER_SIZE + cfg_len + html_len) > part->size) {
    ESP_LOGW(TAG, "Invalid MWEB header lengths (cfg=%lu, html=%lu)",
             (unsigned long)cfg_len, (unsigned long)html_len);
    return false;
  }

  if (cfg_len > 0) {
    char *cfg_buf = malloc(cfg_len + 1);
    if (cfg_buf) {
      if (esp_partition_read(part, MWEB_HEADER_SIZE, cfg_buf, cfg_len) ==
          ESP_OK) {
        cfg_buf[cfg_len] = '\0';
        parse_runtime_config(cfg_buf);
      }
      free(cfg_buf);
    }
  }

  s_mweb_part = part;
  s_mweb_html_offset = MWEB_HEADER_SIZE + cfg_len;
  s_mweb_html_len = html_len;
  s_mweb_active = true;

  ESP_LOGI(TAG, "Loaded Micro_Web MWEB bundle (cfg=%lu B, html=%lu B)",
           (unsigned long)cfg_len, (unsigned long)html_len);
  return true;
}

static void init_runtime_config(void) {
  strlcpy(s_cfg.ssid, AP_SSID, sizeof(s_cfg.ssid));
  strlcpy(s_cfg.password, AP_PASSWORD, sizeof(s_cfg.password));
  strlcpy(s_cfg.hostname, MDNS_HOSTNAME, sizeof(s_cfg.hostname));
  s_cfg.channel = AP_CHANNEL;
}

static void load_spiffs_config(void) {
  FILE *f = fopen("/data/config.json", "r");
  if (!f)
    return;
  char buf[512];
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  if (n > 0) {
    buf[n] = '\0';
    parse_runtime_config(buf);
    ESP_LOGI(TAG, "Loaded /data/config.json from SPIFFS");
  }
}

/* ================================================================
 *  SPIFFS
 * ================================================================ */
static esp_err_t init_spiffs(void) {
  esp_vfs_spiffs_conf_t conf = {
      .base_path = "/data",
      .partition_label = "storage",
      .max_files = 5,
      .format_if_mount_failed = true,
  };

  esp_err_t ret = esp_vfs_spiffs_register(&conf);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to mount SPIFFS (%s)", esp_err_to_name(ret));
    return ret;
  }

  size_t total = 0, used = 0;
  esp_spiffs_info("storage", &total, &used);
  ESP_LOGI(TAG, "SPIFFS: total=%d, used=%d", total, used);

  return ESP_OK;
}

/* ================================================================
 *  WiFi AP
 * ================================================================ */
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
  if (event_id == WIFI_EVENT_AP_STACONNECTED) {
    wifi_event_ap_staconnected_t *event =
        (wifi_event_ap_staconnected_t *)event_data;
    ESP_LOGI(TAG, "Client connected — MAC: " MACSTR ", AID=%d",
             MAC2STR(event->mac), event->aid);
  } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
    wifi_event_ap_stadisconnected_t *event =
        (wifi_event_ap_stadisconnected_t *)event_data;
    ESP_LOGI(TAG, "Client disconnected — MAC: " MACSTR ", AID=%d",
             MAC2STR(event->mac), event->aid);
  }
}

static void init_wifi_ap(void) {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());

  esp_netif_create_default_wifi_ap();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));

  wifi_config_t wifi_config = {0};
  memcpy(wifi_config.ap.ssid, s_cfg.ssid, strlen(s_cfg.ssid));
  wifi_config.ap.ssid_len = strlen(s_cfg.ssid);
  wifi_config.ap.channel = s_cfg.channel;
  wifi_config.ap.max_connection = AP_MAX_CONN;
  wifi_config.ap.authmode = WIFI_AUTH_OPEN;
  wifi_config.ap.pmf_cfg.required = false;
  wifi_config.ap.pmf_cfg.capable = false;

  /* If password is set (>= 8 chars), use WPA2 */
  if (strlen(s_cfg.password) >= 8) {
    strlcpy((char *)wifi_config.ap.password, s_cfg.password,
            sizeof(wifi_config.ap.password));
    wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
  }

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));

  /* Enable Wi-Fi 6 (802.11ax) on the AP interface */
  ESP_ERROR_CHECK(esp_wifi_set_protocol(
      WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N |
                      WIFI_PROTOCOL_11AX));

  ESP_ERROR_CHECK(esp_wifi_start());

  ESP_LOGI(TAG, "╔══════════════════════════════════════╗");
  ESP_LOGI(TAG, "║   WiFi AP started: \"%s\"", s_cfg.ssid);
  ESP_LOGI(TAG, "║   Portal: http://%s", PORTAL_IP);
  ESP_LOGI(TAG, "║   mDNS:   http://%s.local", s_cfg.hostname);
  ESP_LOGI(TAG, "╚══════════════════════════════════════╝");
}

/* ================================================================
 *  mDNS
 * ================================================================ */
static void init_mdns(void) {
  ESP_ERROR_CHECK(mdns_init());
  mdns_hostname_set(s_cfg.hostname);
  mdns_instance_name_set(s_cfg.ssid);
  mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
  ESP_LOGI(TAG, "mDNS: http://%s.local", s_cfg.hostname);
}

/* ================================================================
 *  HTTP Server — File Serving
 * ================================================================ */

/**
 * Read a file from SPIFFS and send it as the HTTP response.
 */
static esp_err_t serve_file(httpd_req_t *req, const char *path,
                            const char *content_type) {
  FILE *f = fopen(path, "r");
  if (!f) {
    ESP_LOGE(TAG, "File not found: %s", path);
    httpd_resp_send_404(req);
    return ESP_FAIL;
  }

  httpd_resp_set_type(req, content_type);
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

  char buf[512];
  size_t read_bytes;
  while ((read_bytes = fread(buf, 1, sizeof(buf), f)) > 0) {
    httpd_resp_send_chunk(req, buf, read_bytes);
  }
  fclose(f);
  httpd_resp_send_chunk(req, NULL, 0);

  return ESP_OK;
}

/**
 * GET / — Serve the hosted page (from MWEB bundle or SPIFFS)
 */
static esp_err_t root_handler(httpd_req_t *req) {
  if (s_mweb_active && s_mweb_part) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char buf[512];
    uint32_t offset = s_mweb_html_offset;
    uint32_t remaining = s_mweb_html_len;
    while (remaining > 0) {
      size_t to_read = remaining < sizeof(buf) ? remaining : sizeof(buf);
      if (esp_partition_read(s_mweb_part, offset, buf, to_read) != ESP_OK) {
        ESP_LOGE(TAG, "MWEB flash read failed at offset 0x%lx",
                 (unsigned long)offset);
        httpd_resp_send_chunk(req, NULL, 0);
        return ESP_FAIL;
      }
      if (httpd_resp_send_chunk(req, buf, to_read) != ESP_OK) {
        return ESP_FAIL;
      }
      offset += to_read;
      remaining -= to_read;
    }
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
  }
  return serve_file(req, "/data/index.html", "text/html; charset=utf-8");
}

/**
 * GET /favicon.ico — Avoid unnecessary captive portal redirects
 */
static esp_err_t favicon_handler(httpd_req_t *req) {
  httpd_resp_set_status(req, "204 No Content");
  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

/**
 * GET /api/stats — JSON with live ESP32 hardware stats
 */
static esp_err_t stats_handler(httpd_req_t *req) {
  /* Get chip info */
  esp_chip_info_t chip_info;
  esp_chip_info(&chip_info);

  const char *chip_name = "ESP32";
  if (chip_info.model == CHIP_ESP32S2)
    chip_name = "ESP32-S2";
  else if (chip_info.model == CHIP_ESP32S3)
    chip_name = "ESP32-S3";
  else if (chip_info.model == CHIP_ESP32C3)
    chip_name = "ESP32-C3";
  else if (chip_info.model == CHIP_ESP32C6)
    chip_name = "ESP32-C6";
  else if (chip_info.model == CHIP_ESP32H2)
    chip_name = "ESP32-H2";

  /* Uptime in seconds */
  uint32_t uptime = (uint32_t)(esp_timer_get_time() / 1000000ULL);

  /* Connected clients */
  wifi_sta_list_t sta_list;
  esp_wifi_ap_get_sta_list(&sta_list);

  /* Build JSON */
  char json[256];
  snprintf(json, sizeof(json),
           "{\"chip\":\"%s\",\"cores\":%d,\"free_heap\":%lu,\"uptime\":%lu,"
           "\"clients\":%d}",
           chip_name, chip_info.cores, (unsigned long)esp_get_free_heap_size(),
           (unsigned long)uptime, sta_list.num);

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_sendstr(req, json);

  return ESP_OK;
}

static __thread httpd_req_t *current_qr_req = NULL;

static void my_qr_display_func(esp_qrcode_handle_t qrcode) {
  if (!current_qr_req)
    return;
  httpd_req_t *req = current_qr_req;

  /* Serve as SVG */
  httpd_resp_set_type(req, "image/svg+xml");
  httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");

  int size = esp_qrcode_get_size(qrcode);

  /* Buffer for chunking */
  char buf[1024];
  int len = snprintf(buf, sizeof(buf),
                     "<svg xmlns=\"http://www.w3.org/2000/svg\" "
                     "shape-rendering=\"crispEdges\" viewBox=\"0 0 %d %d\">"
                     "<rect width=\"100%%\" height=\"100%%\" fill=\"white\"/>",
                     size + 4, size + 4);

  /* Send SVG Paths (Rows) */
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      if (esp_qrcode_get_module(qrcode, x, y)) {
        /* If buffer is full, flush it */
        if (sizeof(buf) - len < 64) {
          httpd_resp_send_chunk(req, buf, len);
          len = 0;
        }
        len += snprintf(
            buf + len, sizeof(buf) - len,
            "<rect x=\"%d\" y=\"%d\" width=\"1\" height=\"1\" fill=\"black\"/>",
            x + 2, y + 2);
      }
    }
  }

  /* Flush remaining and close tags */
  if (len > 0) {
    httpd_resp_send_chunk(req, buf, len);
  }
  httpd_resp_send_chunk(req, "</svg>", 6);
  httpd_resp_send_chunk(req, NULL, 0); /* End chunked response */
}

/**
 * GET /api/qr?url=<url> - Generate and serve an SVG QR code
 */
static esp_err_t qr_handler(httpd_req_t *req) {
  /* Get the full query string length */
  size_t query_len = httpd_req_get_url_query_len(req);
  if (query_len == 0) {
    httpd_resp_send_404(req);
    return ESP_OK;
  }

  char *query_str = malloc(query_len + 1);
  if (!query_str) {
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  if (httpd_req_get_url_query_str(req, query_str, query_len + 1) != ESP_OK) {
    free(query_str);
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  /* Extract "url" param */
  char url[128] = {0};
  if (httpd_query_key_value(query_str, "url", url, sizeof(url)) != ESP_OK) {
    free(query_str);
    httpd_resp_send_404(req);
    return ESP_OK;
  }
  free(query_str);

  /* Decode URL component (Minimal decode for : and /) */
  char decoded_url[128] = {0};
  int d = 0;
  for (int i = 0; url[i] != '\0' && d < sizeof(decoded_url) - 1; i++) {
    if (url[i] == '%' && url[i + 1] != '\0' && url[i + 2] != '\0') {
      char hex[3] = {url[i + 1], url[i + 2], 0};
      decoded_url[d++] = (char)strtol(hex, NULL, 16);
      i += 2;
    } else {
      decoded_url[d++] = url[i];
    }
  }

  current_qr_req = req;

  /* Generate QR Code */
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
  cfg.max_qrcode_version = 10;
  cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  cfg.display_func = my_qr_display_func;

  if (esp_qrcode_generate(&cfg, decoded_url) != ESP_OK) {
    current_qr_req = NULL;
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  current_qr_req = NULL;
  return ESP_OK;
}

/* ================================================================
 *  Captive Portal Detection Handlers
 *
 *  Android, iOS, Windows, and macOS each check specific URLs
 *  to detect captive portals. We must respond correctly to
 *  trigger the automatic popup/redirect.
 * ================================================================ */

/**
 * Android captive portal check
 * Android expects a 204 for "connected" — we return 302 to trigger portal.
 */
static esp_err_t captive_android_handler(httpd_req_t *req) {
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://" PORTAL_IP "/");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_sendstr(req, "Redirecting to AirCard...");
  return ESP_OK;
}

/**
 * Apple/iOS captive portal check
 * Apple expects
 * "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>"
 * Returning anything else triggers the captive portal popup.
 */
static esp_err_t captive_apple_handler(httpd_req_t *req) {
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://" PORTAL_IP "/");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_sendstr(req, "Redirecting to AirCard...");
  return ESP_OK;
}

/**
 * Windows NCSI captive portal check
 */
static esp_err_t captive_windows_handler(httpd_req_t *req) {
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://" PORTAL_IP "/");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_sendstr(req, "Redirecting to AirCard...");
  return ESP_OK;
}

/**
 * Catch-all handler for any unknown URI — redirect to portfolio.
 * This ensures the captive portal works no matter what URL the device tries.
 */
static esp_err_t captive_catchall_handler(httpd_req_t *req) {
  /* If it's our own API, don't redirect */
  if (strncmp(req->uri, "/api/", 5) == 0) {
    httpd_resp_send_404(req);
    return ESP_OK;
  }

  /* Drain any POST body to avoid connection issues */
  if (req->content_len > 0) {
    char discard[64];
    int remaining = req->content_len;
    while (remaining > 0) {
      int to_read =
          remaining < (int)sizeof(discard) ? remaining : (int)sizeof(discard);
      int read = httpd_req_recv(req, discard, to_read);
      if (read <= 0)
        break;
      remaining -= read;
    }
  }

  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://" PORTAL_IP "/");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_sendstr(req, "Redirecting to AirCard...");
  return ESP_OK;
}

/* ================================================================
 *  HTTP Server Init
 * ================================================================ */
static httpd_handle_t start_webserver(void) {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.max_uri_handlers = 20;
  config.max_open_sockets = 13;
  config.max_uri_len = 1024;
  config.max_req_hdr_len = 2048;
  config.uri_match_fn = httpd_uri_match_wildcard;
  config.lru_purge_enable = true;
  config.stack_size = 8192;
  config.close_fn = NULL;

  httpd_handle_t server = NULL;
  if (httpd_start(&server, &config) != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start HTTP server");
    return NULL;
  }

  /* AirCard root */
  httpd_uri_t uri_root = {
      .uri = "/", .method = HTTP_GET, .handler = root_handler};
  httpd_register_uri_handler(server, &uri_root);

  /* Favicon 204 */
  httpd_uri_t uri_favicon = {
      .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_handler};
  httpd_register_uri_handler(server, &uri_favicon);

  /* Stats API */
  httpd_uri_t uri_stats = {
      .uri = "/api/stats", .method = HTTP_GET, .handler = stats_handler};
  httpd_register_uri_handler(server, &uri_stats);

  /* QR Generator API */
  httpd_uri_t uri_qr = {
      .uri = "/api/qr", .method = HTTP_GET, .handler = qr_handler};
  httpd_register_uri_handler(server, &uri_qr);

  /* ---- Captive portal detection endpoints ---- */

  /* Android */
  httpd_uri_t uri_gen204 = {.uri = "/generate_204",
                            .method = HTTP_GET,
                            .handler = captive_android_handler};
  httpd_register_uri_handler(server, &uri_gen204);

  httpd_uri_t uri_gen204_2 = {.uri = "/gen_204",
                              .method = HTTP_GET,
                              .handler = captive_android_handler};
  httpd_register_uri_handler(server, &uri_gen204_2);

  /* Apple */
  httpd_uri_t uri_hotspot = {.uri = "/hotspot-detect.html",
                             .method = HTTP_GET,
                             .handler = captive_apple_handler};
  httpd_register_uri_handler(server, &uri_hotspot);

  httpd_uri_t uri_library = {.uri = "/library/test/success.html",
                             .method = HTTP_GET,
                             .handler = captive_apple_handler};
  httpd_register_uri_handler(server, &uri_library);

  /* Windows */
  httpd_uri_t uri_ncsi = {.uri = "/ncsi.txt",
                          .method = HTTP_GET,
                          .handler = captive_windows_handler};
  httpd_register_uri_handler(server, &uri_ncsi);

  httpd_uri_t uri_connect = {.uri = "/connecttest.txt",
                             .method = HTTP_GET,
                             .handler = captive_windows_handler};
  httpd_register_uri_handler(server, &uri_connect);

  httpd_uri_t uri_redirect = {.uri = "/redirect",
                              .method = HTTP_GET,
                              .handler = captive_windows_handler};
  httpd_register_uri_handler(server, &uri_redirect);

  /* Firefox */
  httpd_uri_t uri_firefox = {.uri = "/canonical.html",
                             .method = HTTP_GET,
                             .handler = captive_windows_handler};
  httpd_register_uri_handler(server, &uri_firefox);

  /* Catch-all GET: any other URL → redirect to portal */
  httpd_uri_t uri_catchall = {
      .uri = "/*", .method = HTTP_GET, .handler = captive_catchall_handler};
  httpd_register_uri_handler(server, &uri_catchall);

  /* Catch-all POST: handle captive portal POST requests (e.g. /chat) */
  httpd_uri_t uri_catchall_post = {
      .uri = "/*", .method = HTTP_POST, .handler = captive_catchall_handler};
  httpd_register_uri_handler(server, &uri_catchall_post);

  ESP_LOGI(TAG, "HTTP server started on port 80");
  return server;
}

/* ================================================================
 *  MAIN
 * ================================================================ */
void app_main(void) {
  ESP_LOGI(TAG, "");
  ESP_LOGI(TAG, "╔══════════════════════════════════════╗");
  ESP_LOGI(TAG, "║         AirCard — ESP32              ║");
  ESP_LOGI(TAG, "╚══════════════════════════════════════╝");
  ESP_LOGI(TAG, "");

  /* Initialize NVS */
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  /* Load default runtime config, then check MWEB bundle or SPIFFS */
  init_runtime_config();
  if (!try_init_mweb_bundle()) {
    ESP_ERROR_CHECK(init_spiffs());
    load_spiffs_config();
  }

  /* Configure Seeed Studio XIAO ESP32-C6 Antenna and LED */
  /* GPIO 3 (WIFI_ENABLE) = LOW to enable RF Switch */
  /* GPIO 14 (WIFI_ANT_CONFIG) = LOW to select Onboard Ceramic Antenna */
  ESP_LOGI(TAG, "Configuring RF Switch for Onboard Ceramic Antenna");
  gpio_reset_pin(GPIO_NUM_3);
  gpio_set_direction(GPIO_NUM_3, GPIO_MODE_OUTPUT);
  gpio_set_level(GPIO_NUM_3, 0);

  gpio_reset_pin(GPIO_NUM_14);
  gpio_set_direction(GPIO_NUM_14, GPIO_MODE_OUTPUT);
  gpio_set_level(GPIO_NUM_14, 0);

  ESP_LOGI(TAG, "Turning on built-in yellow LED (GPIO 15)");
  gpio_reset_pin(GPIO_NUM_15);
  gpio_set_direction(GPIO_NUM_15, GPIO_MODE_OUTPUT);
  /* On XIAO boards, the builtin LED is generally active-low */
  gpio_set_level(GPIO_NUM_15, 0);

  /* Start WiFi AP */
  init_wifi_ap();

  /* Start mDNS */
  init_mdns();

  /* Start DNS captive portal */
  ESP_ERROR_CHECK(dns_server_start());

  /* Start HTTP server */
  start_webserver();

  ESP_LOGI(TAG, "");
  ESP_LOGI(TAG, "🚀 AirCard is LIVE!");
  ESP_LOGI(TAG, "   Connect to WiFi: \"%s\"", s_cfg.ssid);
  ESP_LOGI(TAG, "   The portal will pop up automatically.");
  ESP_LOGI(TAG, "   Or visit: http://%s", PORTAL_IP);
  ESP_LOGI(TAG, "");
}
