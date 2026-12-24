# Pure C, no ESP-IDF dependencies: testable on its own (also on the host, see test_apps/host).
idf_component_register(SRCS "light_core.c" "power_cycle.c" "wifi_cred.c" "name.c" "host_check.c"
                            "auth_core.c" "hub_data.c" "pair_code.c" "matrix_half.c" "ble_frame.c"
                            "pair_gate.c" "phone_table.c" "cmd_ops.c" "olp1.c" "net_policy.c"
                            "log_tail.c" "light_fx.c"
                       INCLUDE_DIRS "include")
