# Pure C parts of the gateway, no ESP-IDF dependencies: host tested (test_apps/host/build.bat).
idf_component_register(SRCS "gate.c" "text.c" "scan.c"
                       INCLUDE_DIRS "include")
