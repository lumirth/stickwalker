idf_component_register(
    SRCS "main.c" "management.c" "diagnostics.c" "board.c" "display.c" "audio.c"
         "infrared/diode.c" "infrared/infrared_esp32.c" "infrared/infrared_trace.c"
         "infrared/ir_physics.c" "infrared/infrared_decoder.c"
         "infrared/infrared_measure.S" "save.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_app_format esp_adc esp_driver_touch_sens pokewalker nvs_flash esp_timer esp_hw_support esp_partition esp_pm
                  esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_rmt
                  esp_driver_spi esp_driver_ledc esp_driver_usb_serial_jtag
    EMBED_FILES "bmi270_config.bin")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)
# A measurement build counts the decoder's work (ir_verify's headroom census reads it).
if(DEFINED ENV{IR_COST_BUILD})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE IR_DECODER_COST=ir_cost_counters)
endif()
# The ingest floor: readings are converted and summed, nothing decoded.
if(DEFINED ENV{IR_INGEST_ONLY})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE IR_INGEST_ONLY=1)
endif()
set_source_files_properties(
    "infrared/ir_physics.c" "infrared/infrared_decoder.c"
    "infrared/infrared_esp32.c" "infrared/infrared_trace.c"
    PROPERTIES COMPILE_OPTIONS "-O2")
