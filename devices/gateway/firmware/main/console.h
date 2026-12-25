/*
 * USB console (esp_console REPL on UART0): wifi_set <ssid> [password], wifi_status, wifi_forget.
 * The password is never printed back and never kept: the console keeps no history and wipes every line.
 */
#pragma once

#include "esp_err.h"

/** Start the REPL task. Call once, after gw_wifi_start(). */
esp_err_t gw_console_start(void);
