/**
 * Captive Portal DNS Server
 *
 * A lightweight DNS server that responds to ALL DNS queries
 * with the ESP32's IP address. This forces devices that connect
 * to the AP to redirect to the portfolio web server, triggering
 * the automatic captive portal popup on Android/iOS/Windows.
 */

#ifndef DNS_SERVER_H
#define DNS_SERVER_H

#include "esp_err.h"

/**
 * Start the captive portal DNS server.
 * Listens on UDP port 53 and responds to every DNS query
 * with the given IP address (typically the AP gateway IP).
 */
esp_err_t dns_server_start(void);

/**
 * Stop the DNS server and free resources.
 */
void dns_server_stop(void);

#endif /* DNS_SERVER_H */
