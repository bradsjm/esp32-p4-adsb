#pragma once
#include "network.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>

// Serialize management requests with transport transitions, never with callbacks.
extern SemaphoreHandle_t network_lock;
// Published snapshot. Backends touch it only under network_lock.
extern network_t network_state;
// Last confirmed record. Backends touch it only under network_lock.
extern settings_t network_saved;
// Storage failure from settings_load. Nonzero keeps settings read-only.
extern esp_err_t network_storage;
// True while the last matching event reported a DHCP lease.
extern atomic_bool network_leased;
// Event generation advanced on every lease acquisition and loss.
extern atomic_uint network_generation;
// Last generation the manager verified for senders.
extern atomic_uint network_verified;
// Generation whose address currently sits in the snapshot.
extern atomic_uint network_published;
// Link-loss counters copied into snapshots.
extern atomic_uint network_disconnects, network_disconnect_reason;

// Record a fresh lease event. Advances the generation without the lock.
void network_lease_acquired(void);
// Record link or address loss. Advances the generation and revokes tokens.
void network_lease_lost(void);
// Check the receiving interface while holding the manager lock.
bool network_can_save(const char *local, unsigned generation);
// Copy an identity into the snapshot. Caller must hold network_lock.
void network_identify(const settings_t *cfg);
#if ADSB_HAS_ETH
// Select the wired route only after probing the link on dual boards.
esp_err_t network_eth_start(bool default_name);
// Advance the wired route with network_lock held.
void network_eth_tick(void);
#endif
#if CONFIG_ESP_HOSTED_ENABLED
// Start the radio only on a Wi-Fi boot.
esp_err_t network_wifi_start(void);
// Advance station transitions with network_lock held.
void network_wifi_tick(int64_t now);
#endif
