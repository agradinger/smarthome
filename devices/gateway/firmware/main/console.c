#include "console.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_console.h"
#include "esp_log.h"
#include "wifi.h"

static const char *TAG = "console";

static void wipe(char *s)
{
    if (s != NULL) {
        volatile char *p = s;
        while (*p != '\0') {
            *p++ = '\0';
        }
    }
}

/* ---------------------------------------------------------------- no history (linker wraps, main/CMakeLists.txt) */

#define LINE_MAX_LEN 256 /* the console's default command line length (ESP_CONSOLE_REPL_CONFIG_DEFAULT) */

int __real_linenoiseHistoryAdd(const char *line);
void __real_linenoiseFree(void *ptr);
esp_err_t __real_esp_console_run(const char *cmdline, int *cmd_ret);
int __wrap_linenoiseHistoryAdd(const char *line);
void __wrap_linenoiseFree(void *ptr);
esp_err_t __wrap_esp_console_run(const char *cmdline, int *cmd_ret);

/* The REPL adds every line, before it runs it: nothing is kept (up/down arrows do nothing). */
int __wrap_linenoiseHistoryAdd(const char *line)
{
    (void)line;
    return 0;
}

/* The REPL frees every line after it ran: the buffer linenoise edited in is wiped first. */
void __wrap_linenoiseFree(void *ptr)
{
    wipe(ptr);
    __real_linenoiseFree(ptr);
}

/* esp_console_run() parses a copy of the line in a static buffer that stays after the command (also after an
 * unknown one): run again with blanks of the same length, which overwrite it (an empty command, nothing runs). */
esp_err_t __wrap_esp_console_run(const char *cmdline, int *cmd_ret)
{
    const esp_err_t err = __real_esp_console_run(cmdline, cmd_ret);
    char blank[LINE_MAX_LEN + 1];
    const size_t n = cmdline != NULL ? strnlen(cmdline, LINE_MAX_LEN) : 0;
    memset(blank, ' ', n);
    blank[n] = '\0';
    int unused = 0;
    (void)__real_esp_console_run(blank, &unused);
    return err;
}

/* ---------------------------------------------------------------- commands */

static int cmd_wifi_set(int argc, char **argv)
{
    const esp_err_t err =
        argc == 2 || argc == 3 ? gw_wifi_set(argv[1], argc == 3 ? argv[2] : "") : ESP_ERR_INVALID_SIZE;
    /* the password is never printed and never kept: wipe the parsed copy (the line itself: __wrap_linenoiseFree) */
    for (int i = 2; i < argc; i++) {
        wipe(argv[i]);
    }
    if (err == ESP_ERR_INVALID_SIZE) {
        printf("Usage: wifi_set <ssid> [password]   (quotes for spaces: wifi_set \"My Wi-Fi\" secret)\n");
    } else if (err == ESP_ERR_INVALID_ARG) {
        printf("The SSID needs 1 to 32 bytes, the password 8 to 63 characters (or none for an open network).\n");
    } else if (err != ESP_OK) {
        printf("The network could not be saved: %s\n", esp_err_to_name(err));
    } else {
        printf("Saved \"%s\", connecting. Check with wifi_status.\n", argv[1]);
    }
    return err == ESP_OK ? 0 : 1;
}

static int cmd_wifi_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gw_wifi_status_t st;
    gw_wifi_get_status(&st);
    if (st.state == GW_WIFI_NONE) {
        printf("Wi-Fi: none (set one with wifi_set <ssid> [password])\n");
        return 0;
    }
    printf("Wi-Fi: %s\nSSID: %s\n", gw_wifi_state_text(st.state), st.ssid);
    if (st.state == GW_WIFI_CONNECTED) {
        printf("IP: " IPSTR "\n", IP2STR(&st.ip));
        if (st.have_rssi) {
            printf("Signal: %d dBm\n", st.rssi);
        }
    }
    return 0;
}

static int cmd_wifi_forget(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const esp_err_t err = gw_wifi_forget();
    if (err != ESP_OK) {
        printf("The network could not be erased: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Wi-Fi forgotten.\n");
    return 0;
}

esp_err_t gw_console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = "gateway>";
    cfg.task_stack_size = 6144; /* NVS writes and Wi-Fi calls */
    esp_console_dev_uart_config_t uart = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uart, &cfg, &repl), TAG, "repl");

    const esp_console_cmd_t cmds[] = {
        {
            .command = "wifi_set",
            .help = "Save the Wi-Fi network in NVS and connect. Without a password the network is open. "
                    "Use quotes for spaces.",
            .hint = "<ssid> [password]",
            .func = cmd_wifi_set,
        },
        {
            .command = "wifi_status",
            .help = "Show the Wi-Fi state (connected, connecting or none), SSID, IP and signal.",
            .func = cmd_wifi_status,
        },
        {
            .command = "wifi_forget",
            .help = "Disconnect and erase the saved Wi-Fi network.",
            .func = cmd_wifi_forget,
        },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&cmds[i]), TAG, "register %s", cmds[i].command);
    }
    ESP_RETURN_ON_ERROR(esp_console_register_help_command(), TAG, "help");
    return esp_console_start_repl(repl);
}
