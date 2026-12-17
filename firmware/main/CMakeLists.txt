idf_component_register(SRCS "app_main.c" "acquisition.c" "adaptive.c" "decoder.c" "shadow.c" "../../components/autogain/autogain.c" "modes.c" "beast.c" "feed.c" "feed_config.c" "network.c" "settings.c" "pd_net_dns.c"
                       "web.c" "diagnostics.c" "ota.c" "boot_policy.c"
                       EMBED_FILES "/ui/index.html.gz"
                       EMBED_TXTFILES "recovery.html"
                       INCLUDE_DIRS "." "../../components/autogain")
