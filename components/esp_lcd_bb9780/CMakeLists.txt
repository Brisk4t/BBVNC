idf_component_register(
    SRCS "src/bb9780_io.c" "src/bb9780_panel.c" "src/bb9780_touch.c" "src/bb9780_codec.c" "src/bb9780_rfb.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_lcd lwip
    PRIV_REQUIRES esp_timer esp_hw_support
)
