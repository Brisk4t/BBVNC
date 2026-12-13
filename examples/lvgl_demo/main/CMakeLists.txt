idf_component_register(
    SRCS "main.c" "wifi.c" "test_screen.c" "shell.c" "lighten.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_lcd
)
