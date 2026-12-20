/**
 * Captive Portal DNS Server Implementation
 *
 * Responds to ALL DNS queries with the ESP32's AP IP (192.168.4.1).
 * This triggers the captive portal popup on connecting devices.
 *
 * DNS packet format (simplified):
 *   - Header:  12 bytes (ID, flags, counts)
 *   - Question: variable (QNAME + QTYPE + QCLASS)
 *   - Answer:  we append an A record pointing to our IP
 */

#include "dns_server.h"
#include "wifi_config.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "dns_server";

#define DNS_PORT 53
#define DNS_BUF_SIZE 512
#define DNS_TASK_STACK 4096
#define DNS_TASK_PRIO 5

/* DNS header flags */
#define DNS_FLAG_QR (1 << 15) /* Response */
#define DNS_FLAG_AA (1 << 10) /* Authoritative */
#define DNS_FLAG_RD (1 << 8)  /* Recursion Desired (echo) */

static int s_dns_socket = -1;
static TaskHandle_t s_dns_task = NULL;
static bool s_running = false;

/**
 * Parse the question section to find its total length.
 * DNS names are encoded as length-prefixed labels ending with 0x00.
 */
static int dns_question_len(const uint8_t *buf, int buf_len, int offset) {
  int pos = offset;
  /* Walk the QNAME labels */
  while (pos < buf_len && buf[pos] != 0) {
    int label_len = buf[pos];
    pos += 1 + label_len;
  }
  if (pos >= buf_len)
    return -1;
  pos += 1; /* skip the terminating 0x00 */
  pos += 4; /* skip QTYPE (2) + QCLASS (2) */
  return pos - offset;
}

/**
 * Build a DNS response that answers with our captive portal IP.
 * We echo back the question and append an A record answer.
 */
static int dns_build_response(const uint8_t *query, int query_len,
                              uint8_t *resp, int resp_size) {
  if (query_len < 12)
    return -1; /* Too short for DNS header */

  /* Copy the entire query as base for our response */
  if (query_len > resp_size)
    return -1;
  memcpy(resp, query, query_len);

  /* Set response flags: QR=1, AA=1, echo RD from query */
  uint16_t flags = DNS_FLAG_QR | DNS_FLAG_AA;
  if (query[2] & 0x01)
    flags |= DNS_FLAG_RD; /* echo RD bit */
  resp[2] = (flags >> 8) & 0xFF;
  resp[3] = flags & 0xFF;

  /* Set answer count = 1 (bytes 6-7) */
  resp[6] = 0;
  resp[7] = 1;

  /* Find end of question section */
  int q_len = dns_question_len(query, query_len, 12);
  if (q_len < 0)
    return -1;

  int ans_offset = 12 + q_len;

  /* Build the answer record */
  uint8_t answer[] = {
      0xC0, 0x0C,             /* Name pointer to question QNAME (offset 12) */
      0x00, 0x01,             /* TYPE  = A (IPv4 address) */
      0x00, 0x01,             /* CLASS = IN (Internet) */
      0x00, 0x00, 0x00, 0x0A, /* TTL   = 10 seconds */
      0x00, 0x04,             /* RDLENGTH = 4 bytes */
      0,    0,    0,    0     /* RDATA = IP address (filled below) */
  };

  /* Fill in the IP address (192.168.4.1) */
  struct in_addr addr;
  inet_aton(PORTAL_IP, &addr);
  memcpy(&answer[12], &addr.s_addr, 4);

  if (ans_offset + sizeof(answer) > resp_size)
    return -1;
  memcpy(resp + ans_offset, answer, sizeof(answer));

  return ans_offset + sizeof(answer);
}

/**
 * DNS server task — receives queries and sends captive portal responses.
 */
static void dns_server_task(void *pvParams) {
  uint8_t rx_buf[DNS_BUF_SIZE];
  uint8_t tx_buf[DNS_BUF_SIZE];

  ESP_LOGI(TAG, "DNS captive portal server started on port %d", DNS_PORT);

  while (s_running) {
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    int len = recvfrom(s_dns_socket, rx_buf, sizeof(rx_buf), 0,
                       (struct sockaddr *)&client_addr, &addr_len);

    if (len < 0) {
      if (s_running && errno != EAGAIN && errno != EWOULDBLOCK) {
        ESP_LOGE(TAG, "recvfrom failed: errno %d", errno);
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      continue;
    }

    /* Build and send response */
    int resp_len = dns_build_response(rx_buf, len, tx_buf, sizeof(tx_buf));
    if (resp_len > 0) {
      sendto(s_dns_socket, tx_buf, resp_len, 0, (struct sockaddr *)&client_addr,
             addr_len);
    }
  }

  ESP_LOGI(TAG, "DNS server task stopped");
  vTaskDelete(NULL);
}

esp_err_t dns_server_start(void) {
  if (s_running) {
    ESP_LOGW(TAG, "DNS server already running");
    return ESP_OK;
  }

  /* Create UDP socket */
  s_dns_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s_dns_socket < 0) {
    ESP_LOGE(TAG, "Failed to create socket: errno %d", errno);
    return ESP_FAIL;
  }

  /* Bind to port 53 */
  struct sockaddr_in server_addr = {
      .sin_family = AF_INET,
      .sin_port = htons(DNS_PORT),
      .sin_addr.s_addr = htonl(INADDR_ANY),
  };

  if (bind(s_dns_socket, (struct sockaddr *)&server_addr, sizeof(server_addr)) <
      0) {
    ESP_LOGE(TAG, "Failed to bind socket: errno %d", errno);
    close(s_dns_socket);
    s_dns_socket = -1;
    return ESP_FAIL;
  }

  /* Set socket timeout so we can check s_running flag */
  struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
  setsockopt(s_dns_socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  s_running = true;

  /* Start the DNS server task */
  xTaskCreate(dns_server_task, "dns_server", DNS_TASK_STACK, NULL,
              DNS_TASK_PRIO, &s_dns_task);

  return ESP_OK;
}

void dns_server_stop(void) {
  s_running = false;

  if (s_dns_socket >= 0) {
    close(s_dns_socket);
    s_dns_socket = -1;
  }

  if (s_dns_task) {
    /* Task will self-delete after loop exits */
    s_dns_task = NULL;
  }

  ESP_LOGI(TAG, "DNS server stopped");
}
