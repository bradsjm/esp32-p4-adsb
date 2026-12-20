/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
/**
 * Captive DNS server of the setup hotspot: answers every A query from the hotspot subnet with the hotspot IP.
 * Owner: core. Contract: network.h. The manager task in pd_net.c starts it when the hotspot runs and
 * stops it before the hotspot stops; it owns its task, socket, and completion signal.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "network_wifi.h"

/** Log tag of this module. */
static const char *TAG = "ps_net";

/** Longest wait of one captive DNS socket receive or send, in milliseconds. It bounds the time that a stop request needs. */
#define DNS_SOCK_TIMEOUT_MS 200
/** Wait between two captive DNS socket attempts, in milliseconds. */
#define DNS_RETRY_MS 5000

/** Hotspot network interface answered for, set by pd_net_dns_start(). */
static esp_netif_t *s_ap_netif;
/** Handle of the captive DNS task, NULL while none runs. */
static TaskHandle_t s_dns_task;
/** Set by the manager to ask the captive DNS task to close its socket and finish. */
static atomic_bool s_dns_stop;
/** Given by the captive DNS task once its socket is closed. Created on the first start. */
static SemaphoreHandle_t s_dns_done;

/**
 * Builds a DNS reply for one query. Every A query gets the given IPv4 address. Other types get
 * an empty answer. Returns the reply length, or 0 when the packet is not a plain query.
 */
static size_t dns_reply(const uint8_t *q, size_t qlen, const uint8_t ip[4], uint8_t *out, size_t out_max)
{
    size_t i = 12;      /* Read position in the question. */
    uint16_t flags;     /* Query flags. */
    uint16_t qtype;     /* Question type. */
    uint16_t qclass;    /* Question class. */
    bool answer;        /* True when an A record is added. */
    size_t n;           /* Reply length. */

    if (qlen < 17 || qlen + 16 > out_max) {
        return 0;
    }
    flags = (uint16_t)((q[2] << 8) | q[3]);
    if ((flags & 0x8000) != 0 || ((flags >> 11) & 0x0F) != 0 || q[4] != 0 || q[5] != 1) {
        return 0; /* A response, a non-query opcode, or not exactly one question. */
    }
    while (i < qlen && q[i] != 0) {
        if ((q[i] & 0xC0) != 0) {
            return 0; /* Compression pointers do not occur in a plain question. */
        }
        i += (size_t)q[i] + 1;
    }
    if (i + 5 > qlen) {
        return 0;
    }
    i++; /* Terminating zero of the name. */
    qtype = (uint16_t)((q[i] << 8) | q[i + 1]);
    qclass = (uint16_t)((q[i + 2] << 8) | q[i + 3]);
    i += 4;

    memcpy(out, q, i);
    out[2] = (uint8_t)(0x80 | (q[2] & 0x01)); /* Response, copy the recursion-desired bit. */
    out[3] = 0x80;                            /* Recursion available, no error. */
    answer = (qtype == 1 && qclass == 1);
    out[6] = 0;
    out[7] = answer ? 1 : 0;
    out[8] = out[9] = out[10] = out[11] = 0;
    n = i;
    if (answer) {
        static const uint8_t rr[] = {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x04};
        /* Name pointer to the question, type A, class IN, TTL 30 s, length 4. */
        memcpy(out + n, rr, sizeof(rr));
        n += sizeof(rr);
        memcpy(out + n, ip, 4);
        n += 4;
    }
    return n;
}

/**
 * Captive DNS task: answers every A query from the hotspot subnet with the hotspot IP. It runs only while the
 * hotspot runs. It owns its socket and closes it before it signals the stop request. After that it waits for the
 * manager to delete it.
 */
static void dns_task(void *arg)
{
    uint8_t buf[512];                 /* Query packet. */
    uint8_t out[560];                 /* Reply packet. */
    struct sockaddr_in addr;          /* Local bind address. */
    struct sockaddr_in from;          /* Sender of the query. */
    struct timeval timeout;           /* Receive and send timeout of the socket. */
    socklen_t flen;                   /* Size of the sender address. */
    int sock = -1;                    /* UDP socket. */
    int len;                          /* Bytes received. */
    size_t rlen;                      /* Reply length. */
    int waited;                       /* Milliseconds waited in one retry pause. */
    esp_netif_ip_info_t info;         /* Hotspot address and mask. */

    (void)arg;
    timeout.tv_sec = 0;
    timeout.tv_usec = DNS_SOCK_TIMEOUT_MS * 1000;
    for (;;) {
        if (atomic_load(&s_dns_stop)) {
            break;
        }
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock >= 0) {
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons(53);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
                setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
                break;
            }
            close(sock);
            sock = -1;
        }
        ESP_LOGW(TAG, "captive DNS socket failed, retrying");
        for (waited = 0; waited < DNS_RETRY_MS && !atomic_load(&s_dns_stop); waited += DNS_SOCK_TIMEOUT_MS) {
            vTaskDelay(pdMS_TO_TICKS(DNS_SOCK_TIMEOUT_MS));
        }
    }
    if (sock >= 0) {
        ESP_LOGI(TAG, "captive DNS on UDP 53");
    }
    while (sock >= 0 && !atomic_load(&s_dns_stop)) {
        flen = sizeof(from);
        len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (atomic_load(&s_dns_stop)) {
            break;
        }
        if (len <= 0) {
            continue;
        }
        if (esp_netif_get_ip_info(s_ap_netif, &info) != ESP_OK || info.ip.addr == 0) {
            continue;
        }
        if ((from.sin_addr.s_addr & info.netmask.addr) != (info.ip.addr & info.netmask.addr)) {
            continue; /* Not from the hotspot subnet. */
        }
        rlen = dns_reply(buf, (size_t)len, (const uint8_t *)&info.ip.addr, out, sizeof(out));
        if (rlen > 0) {
            if (atomic_load(&s_dns_stop)) {
                break;
            }
            sendto(sock, out, rlen, 0, (struct sockaddr *)&from, flen);
        }
    }
    if (sock >= 0) {
        close(sock);
    }
    xSemaphoreGive(s_dns_done);
    for (;;) {
        vTaskSuspend(NULL); /* The manager deletes this task after it takes the semaphore. */
    }
}

bool pd_net_dns_start(esp_netif_t *ap)
{
    TaskHandle_t task = NULL; /* Handle of the new task. */

    if (s_dns_task != NULL) {
        return true;
    }
    if (s_dns_done == NULL) {
        s_dns_done = xSemaphoreCreateBinary();
        if (s_dns_done == NULL) {
            return false;
        }
    }
    s_ap_netif = ap;
    atomic_store(&s_dns_stop, false);
    while (xSemaphoreTake(s_dns_done, 0) == pdTRUE) {
        /* Drain a completion that no stop request took. */
    }
    if (xTaskCreate(dns_task, "ps_dns", 4096, NULL, 4, &task) != pdPASS) {
        s_ap_netif = NULL;
        return false;
    }
    s_dns_task = task;
    return true;
}

void pd_net_dns_stop(void)
{
    TaskHandle_t task = s_dns_task; /* Task to stop, or NULL. */

    if (task == NULL) {
        return;
    }
    atomic_store(&s_dns_stop, true);
    xSemaphoreTake(s_dns_done, portMAX_DELAY);
    vTaskDelete(task);
    s_dns_task = NULL;
}
