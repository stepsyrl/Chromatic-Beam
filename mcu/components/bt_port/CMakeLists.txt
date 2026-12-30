cmake_minimum_required(VERSION 3.22)

idf_component_register(SRCS "bt_port.c" "game_store.c" "cart_write.c" INCLUDE_DIRS "." PRIV_REQUIRES bt nvs_flash esp_timer app_update esp_partition spi_flash mbedtls esp_rom)
