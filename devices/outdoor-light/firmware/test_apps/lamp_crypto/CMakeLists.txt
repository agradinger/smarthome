# Device test app for components/lamp_crypto: RFC 7914 PBKDF2 vectors, PBKDF2 timing, certificate, OLP1 vectors.
# BUILD ONLY for the installed light: its partition table differs, flashing it can damage the light's NVS.
# Run it only on a spare XIAO ESP32-S3. Writes nothing to NVS itself.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(test_lamp_crypto)
