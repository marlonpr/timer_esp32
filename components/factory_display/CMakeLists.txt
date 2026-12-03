set(FACTORY_DISPLAY_SRCS
    "factory_display.cpp"
    "repetition_output.cpp"
    "warning_output.cpp"
    "cpu0_latency_monitor.cpp"
    "logo_bitmap.cpp"
)

if(IDF_TARGET STREQUAL "esp32")
    list(APPEND FACTORY_DISPLAY_SRCS
        "esp32/factory_display_backend_esp32.c"
    )
    set(FACTORY_DISPLAY_REQUIRES
        esp_driver_gpio
        esp_driver_ledc
        esp_driver_gptimer
        esp_timer
        esp_system
    )
elseif(IDF_TARGET STREQUAL "esp32s3")
    list(APPEND FACTORY_DISPLAY_SRCS
        "s3/factory_display_backend_s3.cpp"
    )
    set(FACTORY_DISPLAY_REQUIRES
        hub75
        esp_timer
    )
else()
    message(FATAL_ERROR "factory_display supports only ESP32 and ESP32-S3")
endif()

list(APPEND FACTORY_DISPLAY_REQUIRES rtc_discipline esp_driver_gpio)

idf_component_register(
    SRCS ${FACTORY_DISPLAY_SRCS}
    INCLUDE_DIRS "include" "."
    REQUIRES ${FACTORY_DISPLAY_REQUIRES}
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
