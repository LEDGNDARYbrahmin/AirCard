/**
 * WiFi Configuration for ESP32 Portfolio Web Server
 *
 * The ESP32 creates its own WiFi Access Point.
 * When devices connect, a captive portal automatically
 * opens the portfolio in their browser.
 */

#ifndef WIFI_CONFIG_H
#define WIFI_CONFIG_H

/* Access Point Configuration */
#define AP_SSID "Know Me By Jagannath"
#define AP_PASSWORD "" /* Empty = open network (no password needed) */
#define AP_CHANNEL 1
#define AP_MAX_CONN 4

/* mDNS hostname — also accessible at http://portfolio.local */
#define MDNS_HOSTNAME "portfolio"

/* Captive portal redirect IP (default AP gateway) */
#define PORTAL_IP "192.168.4.1"

#endif /* WIFI_CONFIG_H */
