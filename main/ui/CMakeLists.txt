SET(SOURCES components/ui_comp_worklogdropdwn.c
    components/ui_comp.c
    screens/ui_Screen2.c
    screens/ui_Screen1.c
    ui_theme_manager.c
    ui_themes.c
    ui.c
    components/ui_comp_hook.c
    ui_helpers.c
    ui_events.c
    images/ui_img_341444771.c
    images/ui_img_309495351.c
    images/ui_img_1046102298.c
    images/ui_img_1853963007.c
    images/ui_img_1149305480.c
    images/ui_img_1128437025.c
    images/ui_img_1130808739.c
    images/ui_img_1999550818.c
    images/ui_img_524079972.c
    images/ui_img_1825246870.c
    images/ui_img_1974457314.c
    images/ui_img_1773854058.c
    images/ui_img_board_1_png.c
    images/ui_img_179263254.c
    images/ui_img_1510141856.c
    images/ui_img_1158323141.c
    images/ui_img_531081969.c
    images/ui_img_1129694626.c
    images/ui_img_1117356060.c
    images/ui_img_1135552167.c
    images/ui_img_385075107.c
    images/ui_img_593984780.c
    images/ui_img_2011577406.c)

idf_component_register(SRCS ${SOURCES} INCLUDE_DIRS . REQUIRES lvgl driver lvgl_edit_handler)