idf_component_register(
    SRCS "main.c" "controls.c" "settings.c" "ui.c" "diagnostics.c" "save.c"
         "usb/transport.c" "usb/commands.c"
         "infrared/link.c" "infrared/diode.c" "infrared/transmit.c" "infrared/receive.c"
         "infrared/report.c" "infrared/measure.S" "infrared/aim.c" "infrared/read.c"
         "board/board.c" "board/display.c" "board/audio.c"
    PRIV_INCLUDE_DIRS "." "board" "usb"
    PRIV_REQUIRES esp_app_format pokewalker nvs_flash esp_timer esp_hw_support esp_partition esp_pm
                  esp_driver_gpio esp_driver_i2c esp_driver_i2s
                  esp_driver_rmt esp_driver_spi esp_driver_ledc esp_driver_usb_serial_jtag
    WHOLE_ARCHIVE
    EMBED_FILES "board/bmi270_config.bin")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)
# Process a full G5 ring inside the peer timeout. At -Os the compiler
# emits two out-of-line calls per bank just to extract the high counts.
set_source_files_properties("infrared/read.c" PROPERTIES COMPILE_OPTIONS "-O2")
