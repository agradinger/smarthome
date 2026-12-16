# Device test app for components/lamp_crypto: RFC 7914 PBKDF2 vectors, PBKDF2 timing, certificate.
# Runs on the ESP32-S3 (flash + monitor). Writes nothing to NVS.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(test_lamp_crypto)
