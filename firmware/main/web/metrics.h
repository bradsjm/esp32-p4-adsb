#pragma once
#include "esp_http_server.h"
#include "network.h"

// Send a Prometheus snapshot using the network state checked by the route.
esp_err_t metrics_send(httpd_req_t *req, const network_t *net);
