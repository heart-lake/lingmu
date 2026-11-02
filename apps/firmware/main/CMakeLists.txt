## @brief 兼容 ESP-IDF 脚本式依赖扫描；正常配置阶段自动检查 C 源文件增删。
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB component_sources "${CMAKE_CURRENT_LIST_DIR}/*.c")
else()
    file(GLOB component_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.c")
endif()

idf_component_register(
    SRCS ${component_sources}
    PRIV_REQUIRES esp_driver_gpio esp_driver_gptimer esp_driver_uart esp_timer freertos log
)
