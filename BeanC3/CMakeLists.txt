cmake_minimum_required(VERSION 3.16)
set(IDF_TARGET "esp32c3")
set(PROJECT_VER "0.5.3")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(BeanC3)

# Fixed GATT database, single-handle notifications only.
idf_component_get_property(bean_bt bt COMPONENT_LIB)
target_compile_definitions(${bean_bt} PUBLIC MYNEWT_VAL_BLE_ATT_SVR_NOTIFY_MULTI=0)
