# Thin PSA / mbedTLS layer: random, SHA-256, PBKDF2, self-signed certificate.
# Needs CONFIG_MBEDTLS_X509_CREATE_C=y (certificate writing).
idf_component_register(SRCS "lamp_crypto.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES mbedtls freertos log)
