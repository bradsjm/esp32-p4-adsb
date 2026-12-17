#include "network.h"
#include "web.h"
#include "ota.h"
#include "acquisition.h"

// Initialize the hosted radio before exposing device management.
void app_main(void)
{
    boot_start();
    ESP_ERROR_CHECK(network_start());
    web_start();
    boot_online();
    if (!boot_recovery()) acquisition_start();
}
