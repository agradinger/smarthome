idf_component_register(SRCS "test_lamp_crypto.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES unity lamp_crypto lamp_core mbedtls esp_timer log)
