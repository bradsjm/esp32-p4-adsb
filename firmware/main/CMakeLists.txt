idf_component_register(SRCS "app_main.c" "acquisition.c" "adaptive.c" "decoder.c" "decoder_options.c" "shadow.c" "../../components/autogain/autogain.c" "modes.c" "beast.c" "feed.c" "feed_config.c" "network.c" "settings.c" "pd_net_dns.c"
                       "history.c" "history_disk.c" "history_sample.c"
                       "web.c" "diagnostics.c" "ota.c" "boot_policy.c" "health.c" "crash.c"
                       EMBED_FILES "/ui/index.html.gz"
                       EMBED_TXTFILES "recovery.html"
                       INCLUDE_DIRS "." "../../components/autogain")

# Tag each IDF backtrace with its CPU without replacing the panic handler.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=panic_print_backtrace")
