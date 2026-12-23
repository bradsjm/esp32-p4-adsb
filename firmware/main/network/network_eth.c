#include "network_eth.h"
#include "network_internal.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_eth_phy_802_3.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "esp_eth_netif_glue.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mdns.h"
#include "lwip/ip4_addr.h"
#include <string.h>

// The wired interface and its driver persist for the life of the process.
static esp_netif_t *eth_netif;
static esp_eth_handle_t eth_driver;
// Physical link evidence from driver events.
static atomic_bool eth_link;

// Drop cached leases at the first indication of link loss.
static void event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == ETH_EVENT) {
        // The driver posts a pointer to its own handle with link events.
        esp_eth_handle_t handle = data ? *(esp_eth_handle_t *)data : NULL;
        if (handle != eth_driver) return;
        if (id == ETHERNET_EVENT_CONNECTED) eth_link = true;
        if (id == ETHERNET_EVENT_DISCONNECTED) {
            eth_link = false;
            network_disconnects++;
            network_lease_lost();
        }
        return;
    }
    if (base != IP_EVENT || !data) return;
    // Got-ip and lost-ip events both carry the originating netif.
    if (((ip_event_got_ip_t *)data)->esp_netif != eth_netif) return;
    if (id == IP_EVENT_ETH_GOT_IP) network_lease_acquired();
    if (id == IP_EVENT_ETH_LOST_IP) network_lease_lost();
}

// Publish the lease only while link, DHCP evidence and address agree.
static bool refresh(void)
{
    // Sample the generation so a racing loss cannot publish an old address.
    const unsigned token = network_generation;
    esp_netif_ip_info_t address;
    network_state.link = eth_link;
    if (!eth_link || !network_leased || esp_netif_get_ip_info(eth_netif, &address) ||
        !address.ip.addr || network_generation != token) {
        network_state.ip[0] = 0;
        return false;
    }
    snprintf(network_state.ip, sizeof(network_state.ip), IPSTR, IP2STR(&address.ip));
    network_state.channel = 0;
    network_state.rssi = 0;
    return true;
}

// Advance the wired lease under the shared manager lock.
void network_eth_tick(void)
{
    // A blocked BOOT pin leaves the Ethernet-only image offline.
    if (!eth_driver) return;
    // Publish only the generation examined by refresh.
    const unsigned token = network_generation;
    bool online = refresh();
    if (!online && network_verified == token) network_generation++;
    network_verified = online ? token : 0;
    network_published = online ? token : 0;
}

// Validate, confirm and persist an identity change in one request.
esp_err_t network_save_identity(const char *name, const char *hostname, const char *local)
{
    if (network_storage) return ESP_FAIL;
    if (!name || !hostname || !local || !*local) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // Confirmation must arrive over the current verified lease.
    if (network_lease() == 0 || !refresh() || strcmp(local, network_state.ip)) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_STATE;
    }
    // Start from the saved record so credentials stay untouched.
    settings_t cfg = network_saved;
    if (strlen(name) >= sizeof(cfg.device_name) || strlen(hostname) >= sizeof(cfg.hostname) ||
        !settings_valid(&cfg)) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_ARG;
    }
    strcpy(cfg.device_name, name);
    strcpy(cfg.hostname, hostname);
    if (!settings_valid(&cfg)) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = settings_save(&cfg);
    if (!err) {
        network_saved = cfg;
        // The new label applies now. The hostname applies on restart.
        strcpy(network_state.name, cfg.device_name);
        strcpy(network_state.saved_hostname, cfg.hostname);
    }
    xSemaphoreGive(network_lock);
    return err;
}

#if CONFIG_ESP_HOSTED_ENABLED
// Read the PHY directly before the driver can publish link events or start DHCP.
static esp_err_t probe_link(void)
{
    // The first status read clears the latched link-loss bit.
    bmsr_reg_t status;
    // Both reads target the same basic status register.
    esp_eth_phy_reg_rw_data_t reg = {.reg_addr = ETH_PHY_BMSR_REG_ADDR, .reg_value_p = &status.val};
    // Bound the wait even if the link partner never powers up.
    const int64_t deadline = esp_timer_get_time() + 5000000;
    while (esp_timer_get_time() < deadline) {
        for (int read = 0; read < 2; read++) {
            // Failed MDIO transactions cannot establish carrier.
            esp_err_t err = esp_eth_ioctl(eth_driver, ETH_CMD_READ_PHY_REG, &reg);
            if (err) return err;
            if (status.val == 0xffff) return ESP_ERR_INVALID_RESPONSE;
        }
        if (status.link_status && esp_timer_get_time() < deadline) return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_ERR_NOT_FOUND;
}
#endif

// Reserve the EMAC without attaching an interface until the boot decision is final.
static esp_err_t install_driver(void)
{
    // Board wiring: SMI 31/52, external 50 MHz clock on GPIO50, reset on GPIO51.
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = 31;
    emac_cfg.smi_gpio.mdio_num = 52;
    emac_cfg.interface = EMAC_DATA_INTERFACE_RMII;
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.emac_dataif_gpio.rmii.tx_en_num = 49;
    emac_cfg.emac_dataif_gpio.rmii.txd0_num = 34;
    emac_cfg.emac_dataif_gpio.rmii.txd1_num = 35;
    emac_cfg.emac_dataif_gpio.rmii.crs_dv_num = 28;
    emac_cfg.emac_dataif_gpio.rmii.rxd0_num = 29;
    emac_cfg.emac_dataif_gpio.rmii.rxd1_num = 30;
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    // Release all probe resources before allowing a wireless boot.
    esp_err_t err = ESP_ERR_NO_MEM;
    // Address 1 with hardware reset matches the Waveshare board tables.
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = 1;
    phy_cfg.reset_gpio_num = 51;
#if CONFIG_ESP_HOSTED_ENABLED
    // The link timer handles negotiation after the short synchronous restart.
    phy_cfg.autonego_timeout_ms = 100;
#endif
    // The PHY remains owned by this backend even after driver removal.
    esp_eth_phy_t *phy = mac ? esp_eth_phy_new_ip101(&phy_cfg) : NULL;
    if (phy) {
        // Installing powers the PHY without starting the driver's link timer.
        esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
        err = esp_eth_driver_install(&eth_cfg, &eth_driver);
        if (!err) {
#if CONFIG_ESP_HOSTED_ENABLED
            err = probe_link();
            if (err) {
                ESP_ERROR_CHECK(esp_eth_driver_uninstall(eth_driver));
                eth_driver = NULL;
            } else return ESP_OK;
#else
            return ESP_OK;
#endif
        }
        ESP_ERROR_CHECK(phy->del(phy));
    }
    if (mac) ESP_ERROR_CHECK(mac->del(mac));
#if CONFIG_ESP_HOSTED_ENABLED
    if (err != ESP_ERR_NOT_FOUND) ESP_LOGW("net", "Ethernet probe failed: %s", esp_err_to_name(err));
    else ESP_LOGI("net", "No Ethernet link at startup");
    return ESP_ERR_NOT_FOUND;
#else
    return err;
#endif
}

// Attach only the selected interface. Subsequent errors must not select Wi-Fi.
esp_err_t network_eth_start(bool default_name)
{
    // Only an unsuccessful probe can decline wired ownership.
    esp_err_t err = install_driver();
    if (err) return err;
    strcpy(network_state.transport, "ethernet");
    // Create one netif for the lifetime of the selected backend.
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    eth_netif = esp_netif_new(&netif_cfg);
    if (!eth_netif) return ESP_ERR_NO_MEM;
    // The glue owns the netif's Ethernet event handlers.
    esp_eth_netif_glue_handle_t glue = esp_eth_new_netif_glue(eth_driver);
    if (!glue) return ESP_FAIL;
    err = esp_netif_attach(eth_netif, glue);
    if (err) return err;
    // Name the interface from its own MAC before DHCP starts.
    uint8_t addr[6];
    err = esp_eth_ioctl(eth_driver, ETH_CMD_G_MAC_ADDR, addr);
    if (err) return err;
    snprintf(network_state.mac, sizeof(network_state.mac), MACSTR, MAC2STR(addr));
    if (default_name)
        snprintf(network_saved.hostname, sizeof(network_saved.hostname), "adsb-p4-%02x%02x", addr[4], addr[5]);
    network_identify(&network_saved);
    // Ethernet needs no saved network to count as configured.
    network_state.configured = true;
    ESP_ERROR_CHECK(esp_netif_set_hostname(eth_netif, network_saved.hostname));
    ESP_ERROR_CHECK(mdns_hostname_set(network_saved.hostname));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    err = esp_eth_start(eth_driver);
    if (err) return err;
    ESP_LOGI("net", "Ethernet started. The address appears in diagnostics once DHCP completes.");
    return ESP_OK;
}
