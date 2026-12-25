idf_component_register(SRCS "test_lamp_core.c" "test_name_host.c" "test_auth_hub.c" "test_pair_matrix.c"
                            "test_auth_edges.c" "test_ble_core.c" "test_olp1.c" "test_net_policy.c"
                            "test_log_tail.c" "test_light_fx.c" "test_lan_frame.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES unity lamp_core olp_frame
                       WHOLE_ARCHIVE) # keep the TEST_CASEs of every file, not only those of the file with app_main
