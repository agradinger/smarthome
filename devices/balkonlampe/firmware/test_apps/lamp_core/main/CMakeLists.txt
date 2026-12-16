idf_component_register(SRCS "test_lamp_core.c" "test_name_host.c" "test_auth_hub.c" "test_pair_matrix.c"
                            "test_auth_edges.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES unity lamp_core)
