#include "ota.h"
#include "network.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_log.h"
#include <stdatomic.h>

// Keep trial and deadline transitions mutually exclusive.
enum phase { NORMAL, TRIAL, CONFIRMING, RESTART, EXPIRED };
// Only the supervisor and HTTP task can transition an active trial.
static atomic_int phase;
// Record the start of continuous healthy management service in boot seconds.
static atomic_uint healthy;
// Do not query the driver until the network and web tasks exist.
static atomic_bool online;
// Uninitialized RTC data survives watchdog and panic resets.
RTC_NOINIT_ATTR static uint32_t crashes;
// Recovery selection is fixed for the whole boot.
static bool recovery;

// Compare boot-relative times, never the potentially unset wall clock.
static unsigned seconds(void)
{
    return esp_timer_get_time()/1000000;
}

// Require a full 30 seconds after the first healthy sample.
static bool eligible(unsigned now, unsigned since)
{
    return since && now > since && now - since >= 31 && now < 180;
}

// Keep deadline handling independent of the web and network locks.
static void supervise(void *arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    for (;;) {
        // A hung confirmation must not defeat the deadline.
        unsigned now = seconds();
        if (now >= 180) {
            // Exactly one task can claim a pending image.
            int expected = TRIAL;
            if (atomic_compare_exchange_strong(&phase, &expected, EXPIRED)) {
                ESP_LOGE("boot", "Trial expired; reverting firmware");
                ESP_LOGE("boot", "Rollback returned %s", esp_err_to_name(esp_ota_mark_app_invalid_rollback_and_reboot()));
                esp_restart();
            }
            if (expected == CONFIRMING && now >= 185) esp_restart();
        }
        if (phase == RESTART) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
        if (online && (phase == TRIAL || (phase == NORMAL && crashes))) {
            // The watchdog resets a stalled network manager even when the CPU is idle.
            if (phase == TRIAL) {
                // Scans and settings changes are disabled during trials.
                network_t net = network_status();
                if (!net.ip[0] || !net.c5[0] || net.stage) healthy = 0;
                else if (!healthy) healthy = now;
            }
            if (now >= 60 && phase == NORMAL) crashes = 0;
        }
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

// Start supervision before any potentially blocking driver initialization.
void boot_start(void)
{
    // Reject unreadable metadata rather than silently bypassing trial checks.
    esp_ota_img_states_t state;
    ESP_ERROR_CHECK(esp_ota_get_state_partition(esp_ota_get_running_partition(), &state));
    phase = state == ESP_OTA_IMG_PENDING_VERIFY ? TRIAL : NORMAL;
    // Only count consecutive abnormal boots of confirmed firmware.
    esp_reset_reason_t reason = esp_reset_reason();
    if (phase == NORMAL && (reason == ESP_RST_PANIC || reason == ESP_RST_WDT ||
        reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT)) crashes = crashes < 3 ? crashes + 1 : 3;
    else crashes = 0;
    recovery = crashes >= 3;
    if (xTaskCreate(supervise, "boot", 4096, NULL, 6, NULL) != pdPASS) abort();
}

// Start the health interval after the HTTP routes exist.
void boot_online(void) { online = true; }
// Recovery omits the main web application.
bool boot_recovery(void) { return recovery; }
// Block conflicting requests during transitions.
bool boot_locked(void) { return phase != NORMAL; }
// Expose the trial gate to reconnecting clients.
bool boot_ready(void) { return phase == TRIAL && eligible(seconds(), healthy); }
// Commit only a healthy pending image.
esp_err_t boot_confirm(void)
{
    // Refuse confirmation once the rollback task has won the race.
    int expected = TRIAL;
    if (!boot_ready() || !atomic_compare_exchange_strong(&phase, &expected, CONFIRMING)) return ESP_ERR_INVALID_STATE;
    // Confirm through the bootloader's two-copy metadata protocol.
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    phase = err ? TRIAL : NORMAL;
    return err;
}
// Defer the reset so the TCP stack can finish its response.
void boot_restart(void) { phase = RESTART; }
