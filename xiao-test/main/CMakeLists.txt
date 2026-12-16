idf_component_register(SRCS "main.c" "ble_scan.c" "portal.c" "imu.c" "duo.c" "oled.c" "button.c" "fx.c" "beeper.c" "ui.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_timer esp_driver_gpio
                                esp_http_server bt esp_driver_usb_serial_jtag lwip esp_driver_i2c esp_driver_uart esp_driver_rmt esp_driver_ledc)
