# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/main/*.c)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "../include"
                       REQUIRES esp_partition esp_netif nvs_flash esp_driver_uart esp-tls ds18x20
                       PRIV_REQUIRES esp_driver_gpio esp_eth app_update esp_app_format esp_http_server)
