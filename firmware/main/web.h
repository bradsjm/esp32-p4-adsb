#pragma once
#include "esp_http_server.h"
#include "cJSON.h"

// Register the management endpoints on one serialized server task.
void web_start(void);
// Probe the serialized HTTP task without network traffic.
void web_probe(void);
// Build the device snapshot for the selected endpoint.
cJSON *diagnostics(const char *path);
// Return the complete running ELF identity as lowercase hex.
void running_digest(char hex[65]);
// Send a bounded error and close any unread request body.
esp_err_t reject(httpd_req_t *req, int status, const char *reason);
// Return the local IPv4 address for a management request.
void local_address(httpd_req_t *req, char address[16]);
