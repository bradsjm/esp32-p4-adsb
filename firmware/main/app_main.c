#include "network.h"
#include "web.h"

// Initialize the hosted radio before exposing device management.
void app_main(void)
{
    ESP_ERROR_CHECK(network_start());
    web_start();
}
