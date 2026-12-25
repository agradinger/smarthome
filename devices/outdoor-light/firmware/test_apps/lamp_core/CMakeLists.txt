# Unity test app for components/lamp_core (build only, runs on an ESP32-S3)
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "../../components" "../../../../../shared/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(test_lamp_core)
