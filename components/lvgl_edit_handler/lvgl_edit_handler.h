#ifndef LVGL_EDIT_HANDLER_H
#define LVGL_EDIT_HANDLER_H
 
#include "esp_log.h"
#include "esp_spiffs.h"
 
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
 
#include "lv_demos.h"
#include "lvgl.h"
#include "driver/gpio.h"
 
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_st7701.h"
 
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_io_additions.h"
 
#include "lvgl_port.h"
#include "esp_io_expander_tca9554.h"
#include "ui/ui.h"
 
#include "stdio.h"
#include <time.h>
#include <sys/time.h>

// ====== I2C devices (from your scan) ======
#define I2C_RTC_IOX_PORT        I2C_NUM_0   // same as TOUCH_HOST
#define PCF85063_ADDR           0x51        // RTC
 
void UI_MAIN(void);
void Storage_write(void);
void Storage_read(void);
void Storage_erase(void);
void lvgl_edit_text_view(void);
void lvgl_edit_enter_data(void);
void kb_event_cb(lv_event_t *e);
void ta_focus_cb(lv_event_t *e);
void stop_function(lv_event_t * e);
void set_dropdown_mode(void);
void set_system_time_from_rtc_once(void);
void notification_refresh(const char *text);
void print_operator_logs(int operator_index, int count_value);
void print_operator_logs_date_range(int operator_index, int start_day, int start_month, int start_year, int end_day, int end_month, int end_year);
void print_operator_logs_date_range_completed(int start_day, int start_month, int start_year, int end_day, int end_month, int end_year);
void workLogRoller_refresh(void);
void print_operator_logs(int operator_index, int count_value);
void print_operator_logs_completed(int count_value);
#define MAX_COUNTS 40
typedef struct {
    uint8_t  completed;
    uint8_t  count;
    uint8_t  day;
    uint8_t  month;
    uint16_t time;            // HHMM (24h)
    uint16_t year;
    uint16_t elapsed_seconds; //
} __attribute__((packed)) data_log;
 
typedef struct {
    char     operator_name[10];     // ensure you NUL-terminate on write
    char     operator_password[10]; // ensure you NUL-terminate on write
} operator_log;
 
typedef struct {
    operator_log op;
    data_log     logs[MAX_COUNTS];
    char         store_cd_sec_count_value[3]; // "00"-"59" + '\0'
    char         store_cd_min_count_value[3];
    char         store_rt_sec_count_value[3];
    char         store_rt_min_count_value[3];
    uint8_t      log_count;

    char         store_recent_run_duration[16]; // "10:00" + '\0'
    char         store_cumulative_run_time[16];           // "20:30" + '\0'
    char         store_last_active_time_stamp[64];      // "08:00am, 12/09/2025" + '\0'
 
} __attribute__((packed)) operator_entry;
 
 
// Admin
typedef struct{
    char user_id[10];
    char password[10];

    char name[20];
    // add time and date of user creation
    uint8_t  day;
    uint8_t  month;
    uint16_t time;            // HHMM (24h)
    uint16_t year;
} user_entry;

 
typedef struct {
    uint8_t  idx;
    bool runtimer_flag;
 
    char store_cd_sec_count_value[12];   // countdown sec (00-59)
    char store_cd_min_count_value[12];   // countdown min (00-59)
    char store_rt_sec_count_value[12];   // running sec (00-59)
    char store_rt_min_count_value[12];   // running min (00-59)
    uint16_t used_seconds;               // elapsed seconds in current run
} runtime_data;
 
#endif // LVGL_EDIT_HANDLER_H