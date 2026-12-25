# OLP1 message framing (BLE GATT packets and the LAN stream). Pure C, no ESP-IDF dependencies: testable on the host
# (devices/outdoor-light/firmware/test_apps/host).
idf_component_register(SRCS "ble_frame.c" "lan_frame.c"
                       INCLUDE_DIRS "include")
