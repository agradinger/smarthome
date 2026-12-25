idf_component_register(SRCS "app_main.c" "console.c" "gatt.c" "route.c" "setup.c" "wifi.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES olp_frame gw_core mbedtls bt esp_wifi esp_netif esp_event nvs_flash console lwip esp_timer
                                     esp_app_format log)

# The console keeps no command history: every line may hold the Wi-Fi password (also a mistyped command). Calls of
# the console's REPL to these functions go to console.c (__wrap_...): no line is ever added to the history, the
# console's parse copy of each line is overwritten after it ran, and every line buffer is wiped before it is freed.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=linenoiseHistoryAdd" "-Wl,--wrap=linenoiseFree"
                                                 "-Wl,--wrap=esp_console_run")
