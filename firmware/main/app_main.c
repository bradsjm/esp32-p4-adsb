#include "network.h"
#include "history.h"
#include "crash.h"
#include "web.h"
#include "feed.h"
#include "ota.h"
#include "acquisition.h"

// Initialize the hosted radio before exposing device management.
void app_main(void)
{
    crash_prepare();
    boot_start();
    ESP_ERROR_CHECK(network_start());
    crash_load();
    if (!boot_recovery()) {
        acquisition_restore();
        feed_start();
    }
    web_start();
    boot_online();
    if (!boot_recovery()) {
        acquisition_start();
        history_start();
    }
}
