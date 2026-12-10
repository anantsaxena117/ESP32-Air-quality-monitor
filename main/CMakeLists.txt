idf_component_register(SRCS "softap_example_main.c"
                    PRIV_REQUIRES esp_wifi esp_http_server nvs_flash esp_netif esp_event
                    INCLUDE_DIRS "."
                    EMBED_TXTFILES "index.html")
