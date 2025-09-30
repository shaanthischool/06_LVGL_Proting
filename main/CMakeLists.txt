idf_component_register(
    SRCS "main.c" "lvgl_port.c"
    INCLUDE_DIRS "."
    REQUIRES lvgl driver ui spiffs lvgl_edit_handler)

# spiffs_create_partition_image(storage ../partitions FLASH_IN_PROJECT)

set(SPIFFS_IMAGE_DIR ../partitions/spiffs)  # folder: main/spiffs
spiffs_create_partition_image(storage ../partitions FLASH_IN_PROJECT)


idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${lvgl_lib} PRIVATE -Wno-format)



# idf_component_register(SRCS ${SOURCES} INCLUDE_DIRS . REQUIRES lvgl driver lvgl_edit_handler)  ##for ui