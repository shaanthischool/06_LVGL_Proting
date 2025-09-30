idf_component_register(
    SRCS "lvgl_edit_handler.c"
    INCLUDE_DIRS "."
    REQUIRES lvgl driver main spiffs esp_lcd_touch_gt911 esp_lcd_st7701 esp_lcd_panel_io_additions esp_io_expander_tca9554
    )


# idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
#     target_compile_options(${lvgl_lib} PRIVATE -Wno-format)


# spiffs_create_partition_image(storage ../partitions FLASH_IN_PROJECT)

# set(SPIFFS_IMAGE_DIR ../partitions/spiffs)  # folder: main/spiffs
# spiffs_create_partition_image(storage ../partitions FLASH_IN_PROJECT)


# idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
# target_compile_options(${lvgl_lib} PRIVATE -Wno-format)



# idf_component_register(SRCS ${SOURCES} INCLUDE_DIRS . REQUIRES lvgl driver)  ##for ui