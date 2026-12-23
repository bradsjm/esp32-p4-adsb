set(MAIN_SRCS
    "app_main.c"
    "receiver/acquisition.c" "receiver/shadow.c" "receiver/autogain.c"
    "decoder/decoder.c" "decoder/decoder_options.c" "decoder/modes.c"
    "output/beast.c" "output/feed.c" "output/feed_config.c"
    "network/network.c"
    "history/history.c" "history/history_disk.c" "history/history_sample.c"
    "web/web.c" "web/metrics.c" "web/ota.c"
    "system/settings.c" "system/diagnostics.c" "system/boot_policy.c" "system/health.c" "system/crash.c" "system/startup.c")

# Include only the physical interfaces available on this board.
if(CONFIG_ESP_HOSTED_ENABLED)
    list(APPEND MAIN_SRCS "network/network_wifi.c" "network/wifi_health.c" "network/pd_net_dns.c")
endif()
if(ADSB_HAS_ETH)
    list(APPEND MAIN_SRCS "network/network_eth.c")
endif()

if(CONFIG_IDF_TARGET_ESP32P4)
    list(APPEND MAIN_SRCS "decoder/modes_mag_pie.S" "decoder/modes_scan_pie.S" "receiver/gain_mag_pie.S")
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    EMBED_FILES "/ui/index.html.gz"
    EMBED_TXTFILES "web/recovery.html"
    INCLUDE_DIRS "receiver" "decoder" "output" "network" "history" "web" "system")

# Share the same board capability with C dispatch and settings handlers.
target_compile_definitions(${COMPONENT_LIB} PRIVATE ADSB_HAS_ETH=${ADSB_HAS_ETH})

# Tag each IDF backtrace with its CPU without replacing the panic handler.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=panic_print_backtrace")

# Optimize the per-sample demodulation and gain-metering loops more aggressively than global -O2.
set_source_files_properties("decoder/modes.c" "receiver/autogain.c" PROPERTIES COMPILE_OPTIONS "-O3")
