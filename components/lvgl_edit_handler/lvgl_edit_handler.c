#include "lvgl_edit_handler.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
 
#define OPERATORS_MAX_LEN 15
#define USERS_MAX_LEN 5

// ---------- RTC ----------
static inline uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static inline uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

operator_entry* operators_storage[OPERATORS_MAX_LEN];
operator_entry  operators[OPERATORS_MAX_LEN];
 
user_entry* users_storage[USERS_MAX_LEN];
user_entry  users[USERS_MAX_LEN];
 
runtime_data runtime_data_storage;
 
char sel_str[32] = {0};
char sel_str_log_type[32] = {0};
int selected_index_individual = -1; // -1 means none selected
int idx_home_drp_down = 0; // -1 means none selected
char roller_buf[8];
// ---- Default buffers
char countdown_min_value[3] = "00";
char countdown_sec_value[3] = "30";
char running_time_min_value[3] = "05";
char running_time_sec_value[3] = "00";
 
// ---- temp buffers for run-time changes (used to restore UI)
char temp_countdown_min_value[3];
char temp_countdown_sec_value[3];
char temp_running_time_min_value[3];
char temp_running_time_sec_value[3];
 
// ---- Safe (12-byte) buffers for %02d formatting in tasks (writes only)
char cd_min[12];
char cd_sec[12];
char rt_min[12];
char rt_sec[12];
 
static uint16_t s_userlog_add_new_index = 0;  // index of the "Add New User" option
 uint8_t buf[8];
// ============================ TASKS =================================
 
// ---- RTOS task handles
static TaskHandle_t s_task_cd = NULL;
static TaskHandle_t s_task_rt = NULL;
 
// ===================== Sequencing + LVGL safety ======================
static SemaphoreHandle_t s_countdown_done = NULL;   // signal when countdown finishes
static volatile bool s_stop_requested = false;
 
// Snapshots captured on Start (tasks will only use these)
static int snap_cd_min = 0, snap_cd_sec = 0;
static int snap_rt_min = 0, snap_rt_sec = 0;
 
// Safely update panel flags using lv_async_call
typedef struct {
    lv_obj_t *panel;
    uint32_t flag;
    uint32_t mode;
} panel_flag_t;
 
static void panel_flag_cb(void *p) {
    panel_flag_t *pf = (panel_flag_t *)p;
    if (pf) {
        _ui_flag_modify(pf->panel, pf->flag, pf->mode);
        free(pf);
    }
}
 
// ---------- Safe async updater for TextAreas from RTOS tasks ----------
typedef struct {
    lv_obj_t *ta;
    char text[12];
} ta_update_t;
 
static void ta_update_cb(void *p) {
    ta_update_t *u = (ta_update_t *)p;
    if (u && u->ta) lv_textarea_set_text(u->ta, u->text);
    free(u);
}
 
static inline void ta_set_text_async(lv_obj_t *ta, const char *txt) {
    ta_update_t *u = (ta_update_t *)malloc(sizeof(ta_update_t));
    if (!u) return;
    u->ta = ta;
    snprintf(u->text, sizeof(u->text), "%s", txt);  // always NUL-terminated
    lv_async_call(ta_update_cb, u);
}

// ============================ RTC =================================
 
static esp_err_t pcf85063_read_tm(struct tm *out)
{
    uint8_t reg = 0x04, d[7] = {0};
    esp_err_t err = i2c_master_write_read_device(I2C_RTC_IOX_PORT, PCF85063_ADDR,
                                                 &reg, 1, d, 7, pdMS_TO_TICKS(100));
    if (err != ESP_OK) return err;
 
    out->tm_sec  = bcd2bin(d[0] & 0x7F);
    out->tm_min  = bcd2bin(d[1] & 0x7F);
    out->tm_hour = bcd2bin(d[2] & 0x3F);
    out->tm_mday = bcd2bin(d[3] & 0x3F);
    out->tm_wday = (d[4] & 0x07) % 7;      // 0..6
    out->tm_mon  = bcd2bin(d[5] & 0x1F) - 1;
    out->tm_year = 2000 + bcd2bin(d[6]) - 1900;
    return ESP_OK;
}
 
void set_system_time_from_rtc_once(void)
    {
    struct tm tm = {0};
    esp_err_t e = pcf85063_read_tm(&tm);
    if (e == ESP_OK) {
        struct timeval tv = { .tv_sec = mktime(&tm), .tv_usec = 0 };
        settimeofday(&tv, NULL);
        ESP_LOGI("RTC", "System time set: %02d/%02d/%02d-%02d:%02d",
                 tm.tm_mday, tm.tm_mon + 1, (tm.tm_year + 1900) % 100,
                 tm.tm_hour, tm.tm_min); // Example: 09/09/25-10:07
    } else {
        ESP_LOGW("RTC", "RTC read failed at boot: %s (keeping default epoch)", esp_err_to_name(e));
    }
}
static void pcf85063_set_time_example(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    time_t now = time(NULL);
    struct tm tm_now; localtime_r(&now, &tm_now);

    // Get dropdown selection
    //char sel_str[32] = {0};
    lv_dropdown_get_selected_str(ui_Dropdown1, sel_str, sizeof(sel_str));
    printf("Dropdown changed: selected='%s'\n", sel_str);

    // // Calendar event: set date
    // if ((code == LV_EVENT_VALUE_CHANGED || code == LV_EVENT_CLICKED)) {
    //     lv_calendar_date_t sel_date;

    //         // lv_calendar_set_pressed_date(ui_Calendar2, &sel_date);     

    //     if (lv_calendar_get_pressed_date(ui_Calendar2, &sel_date)) {
    //         printf("Selected date: %02d/%02d/%04d\n", sel_date.day, sel_date.month, sel_date.year);

    //          lv_calendar_set_today_date(ui_Calendar2, sel_date.year, sel_date.month, sel_date.day);
   
    //         buf[1] = bin2bcd(0); // seconds
    //         buf[2] = bin2bcd(tm_now.tm_min); // keep current minutes
    //         buf[3] = bin2bcd(tm_now.tm_hour); // keep current hour
    //         buf[4] = bin2bcd(sel_date.day); // day
    //       //  buf[5] = sel_date.weekday; // weekday (if available)
    //         buf[6] = bin2bcd(sel_date.month); // month
    //         buf[7] = bin2bcd(sel_date.year % 100); // year (last two digits)


    //     } else {
    //         printf("No date selected on calendar\n");
    //     }
    // }

    // Roller events: set time
    if (code == LV_EVENT_VALUE_CHANGED) {
        if (target == ui_hourRoller || target == ui_ampmRoller) {
            char hour_txt[8];
            lv_roller_get_selected_str(ui_hourRoller, hour_txt, sizeof(hour_txt));
            int hour = atoi(hour_txt);
            char ampm_txt[8];
            lv_roller_get_selected_str(ui_ampmRoller, ampm_txt, sizeof(ampm_txt));
            if (strcmp(ampm_txt, "PM") == 0 && hour < 12) hour += 12;
            if (strcmp(ampm_txt, "AM") == 0 && hour == 12) hour = 0;
            buf[3] = bin2bcd(hour);  // hours in 24-hour format
        } else if (target == ui_minRoller) {
            char min_txt[8];
            lv_roller_get_selected_str(ui_minRoller, min_txt, sizeof(min_txt));
            buf[2] = bin2bcd(atoi(min_txt));  // minutes
        }

        buf[0] = 0x04;
        buf[1] = bin2bcd(0); // seconds always set to 0
        buf[4] = bin2bcd(tm_now.tm_mday); // day
        buf[5] = tm_now.tm_wday; // weekday
        buf[6] = bin2bcd(tm_now.tm_mon + 1); // month
        buf[7] = bin2bcd((tm_now.tm_year + 1900) % 100); // year

        // Do not write to RTC here, only on done button
    }

    // Dropdown selection: show/hide panels
    if (target == ui_Dropdown1 && code == LV_EVENT_VALUE_CHANGED) {
        if (strcmp(sel_str, "TIME") == 0) {
            lv_obj_clear_flag(ui_timePanel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_hourRoller, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_minRoller, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_ampmRoller, LV_OBJ_FLAG_HIDDEN);
        } else if (strcmp(sel_str, "DATE") == 0) {
            lv_obj_add_flag(ui_timePanel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN);
        } else {
            printf("No selection made\n");
        }
    }
}

// // Example: set RTC time only when "TIME" or "DATE" is selected and dropdown is clicked
// static void pcf85063_set_time_example(lv_event_t *e)
// {
//     lv_event_code_t code = lv_event_get_code(e);
//     // Dropdown changed: if "TIME" or "DATE" selected, set RTC and show notification
//     if (lv_event_get_target(e) == ui_Dropdown1 && code == LV_EVENT_VALUE_CHANGED) {
//         char sel_str[32] = {0};
//         lv_dropdown_get_selected_str(ui_Dropdown1, sel_str, sizeof(sel_str));

//         printf("Dropdown changed: selected='%s'\n", sel_str);

//         if (strcmp(sel_str, "TIME") == 0) {
//             // Set RTC time to 2024-06-08 09:48:00 Sat
//             printf("Dropdown Selected as TIME\n");
//             notification_refresh("RTC TIME set to 09:48:00");
//             // Example: set time
//             uint8_t buf[8];
//             buf[0] = 0x04;
//             buf[1] = bin2bcd(0);        // seconds
//             buf[2] = bin2bcd(48);       // minutes
//             buf[3] = bin2bcd(9);        // hours
//             buf[4] = bin2bcd(8);        // day
//             buf[5] = 6;                 // weekday (Saturday)
//             buf[6] = bin2bcd(6);        // month (June)
//             buf[7] = bin2bcd(24);       // year 2024

//             esp_err_t err = i2c_master_write_to_device(I2C_RTC_IOX_PORT, PCF85063_ADDR,
//                                                        buf, sizeof(buf), pdMS_TO_TICKS(100));
//             if (err != ESP_OK) ESP_LOGE("RTC", "set time failed: %s", esp_err_to_name(err));
//         } 
//         else if (strcmp(sel_str, "DATE") == 0) {
//             // Set RTC date to 2024-06-08
//             printf("Dropdown Selected as DATE\n");
//             notification_refresh("RTC DATE set to 2024-06-08");
//             // Example: set date only (keep time unchanged)
//             uint8_t buf[8];
//             buf[0] = 0x04;
//             buf[1] = bin2bcd(0);        // seconds
//             buf[2] = bin2bcd(0);        // minutes
//             buf[3] = bin2bcd(0);        // hours
//             buf[4] = bin2bcd(8);        // day
//             buf[5] = 6;                 // weekday (Saturday)
//             buf[6] = bin2bcd(6);        // month (June)
//             buf[7] = bin2bcd(24);       // year 2024

//             esp_err_t err = i2c_master_write_to_device(I2C_RTC_IOX_PORT, PCF85063_ADDR,
//                                                        buf, sizeof(buf), pdMS_TO_TICKS(100));
//             if (err != ESP_OK) ESP_LOGE("RTC", "set date failed: %s", esp_err_to_name(err));
//         }
//         else {
//             // If nothing is selected, show a notification or clear previous notification
//             notification_refresh("No selection made");
//         }
//     }
// }
// Function to update time on the label
static void update_time_label(lv_timer_t *timer) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
 
    char buf[32];
    int hour12 = (tm_now.tm_hour % 12 == 0) ? 12 : tm_now.tm_hour % 12;
    const char *ampm = (tm_now.tm_hour >= 12) ? "PM" : "AM";
 
    snprintf(buf, sizeof(buf), "%02d:%02d %s\n%02d/%02d/%02d",
             hour12,
             tm_now.tm_min,
             ampm,
             tm_now.tm_mday,
             tm_now.tm_mon + 1,
             (tm_now.tm_year + 1900) % 100);
 
    lv_label_set_text(ui_timeLabel16, buf);
}



// ========================== Storage BEGIN ============================================
void Storage_write(void) {
    FILE* f = fopen("/storage/operators.bin", "wb");
    if (f) {
        fwrite(operators, sizeof(operator_entry), OPERATORS_MAX_LEN, f);
        fclose(f);
    }
    f = fopen("/storage/users.bin", "wb");
    if (f) {
        fwrite(users, sizeof(user_entry), USERS_MAX_LEN, f);
        fclose(f);
    }
    f = fopen("/storage/runtime_data.bin", "wb");
    if (f) {
        fwrite(&runtime_data_storage, sizeof(runtime_data), 1, f);
        fclose(f);
    }
 
}
 
void Storage_read(void) {
    FILE* f = fopen("/storage/operators.bin", "rb");
    if (f) {
        fread(operators, sizeof(operator_entry), OPERATORS_MAX_LEN, f);
        fclose(f);
    }
    f = fopen("/storage/users.bin", "rb");
    if (f) {
        fread(users, sizeof(user_entry), USERS_MAX_LEN, f);
        fclose(f);
    }
    f = fopen("/storage/runtime_data.bin", "rb");
    if (f) {
        fread(&runtime_data_storage, sizeof(runtime_data), 1, f);
        fclose(f);
    }
}
 
void Storage_erase(void) {
    remove("/storage/operators.bin");
    remove("/storage/users.bin");
    remove("/storage/runtime_data.bin");

    // Clear in-memory structures
    memset(operators, 0, sizeof(operators));
    memset(users, 0, sizeof(users));
    memset(&runtime_data_storage, 0, sizeof(runtime_data_storage));

    Storage_write(); // Write cleared data to storage
    Storage_read();  // Reinitialize in-memory structures
}
// ========================= Storage END ============================================
 
/////////////////////////////////////////////////// edit area //////////////////////////////////////////////////////////
 
void main_dropdown_mode(void) {
    char options[512];
    size_t off = 0;
    for (int i = 0; i < OPERATORS_MAX_LEN; ++i) {
        if (operators[i].op.operator_name[0] != '\0') {
            int n = snprintf(options + off, sizeof(options) - off, "%s\n", operators[i].op.operator_name);
            if (n < 0 || (size_t)n >= sizeof(options) - off) break;
            off += (size_t)n;
        }
    }
    // Remove trailing newline if present
    if (off > 0 && options[off - 1] == '\n') options[off - 1] = '\0';
    lv_dropdown_set_options(uic_Dropdown2, options);
}
 
////////////////////////////////////// SABARI NA BEGIN //////////////////////////////////////////////////////////


// ======================= CALENDAR =======================

void callender_init(void)
{
    // Initialize calendar to current date if year is 00 (i.e., not set) set default to 2024-06-08
    time_t now = time(NULL);
    struct tm tm_now; localtime_r(&now, &tm_now);
    printf("Current system date: %02d/%02d/%04d\n", tm_now.tm_mday, tm_now.tm_mon + 1, tm_now.tm_year + 1900);
    if (tm_now.tm_year == 2000 - 1900) {
        // If year is 00 (not set), use default date
        lv_calendar_set_today_date(ui_Calendar2, 2025, 7, 21);
        lv_calendar_set_showed_date(ui_Calendar2, 2025, 7);
    } else {
        lv_calendar_set_today_date(ui_Calendar2, tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
        lv_calendar_set_showed_date(ui_Calendar2, tm_now.tm_year + 1900, tm_now.tm_mon + 1);
    }

}

void callender_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    time_t now = time(NULL);
    struct tm tm_now; localtime_r(&now, &tm_now);

    // Get dropdown selection
  //  char sel_str[32] = {0};
  //  lv_dropdown_get_selected_str(ui_Dropdown1, sel_str, sizeof(sel_str));
    printf("calendar_changed: selected='%s'\n", sel_str);

    // Calendar event: set date
    if ((code == LV_EVENT_VALUE_CHANGED || code == LV_EVENT_CLICKED)) {
        lv_calendar_date_t sel_date;

            // lv_calendar_set_pressed_date(ui_Calendar2, &sel_date);     

        if (lv_calendar_get_pressed_date(ui_Calendar2, &sel_date)) {
            printf("Selected date: %02d/%02d/%04d\n", sel_date.day, sel_date.month, sel_date.year);
             lv_calendar_set_today_date(ui_Calendar2, sel_date.year, sel_date.month, sel_date.day);
   
            } else {
            printf("No date selected on calendar\n");
            }

            if (strcmp(sel_str, "DATE") == 0){
            buf[1] = bin2bcd(0); // seconds
            buf[2] = bin2bcd(tm_now.tm_min); // keep current minutes
            buf[3] = bin2bcd(tm_now.tm_hour); // keep current hour
            buf[4] = bin2bcd(sel_date.day); // day
          //  buf[5] = sel_date.weekday; // weekday (if available)
            buf[6] = bin2bcd(sel_date.month); // month
            buf[7] = bin2bcd(sel_date.year % 100); // year (last two digits)
        }
        if (strcmp(sel_str, "dateRange_start") == 0){
            char date_buf[32];
            snprintf(date_buf, sizeof(date_buf), "%02d/%02d/%04d", sel_date.day, sel_date.month, sel_date.year);
            lv_textarea_set_text(ui_dateRange1, date_buf);
    
        }
        if (strcmp(sel_str, "dateRange_end") == 0){
            char date_buf[32];
            snprintf(date_buf, sizeof(date_buf), "%02d/%02d/%04d", sel_date.day, sel_date.month, sel_date.year);
            lv_textarea_set_text(ui_dateRange2, date_buf);
           
          
        }
    }

}

void callender_done_button_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);
    // Done button: write time to RTC
    if ((target == ui_doneButton || target == ui_Button14) && code == LV_EVENT_CLICKED) {
        printf("Done button clicked\n");

     //   if (strcmp(sel_str, "DATE") == 0) {
        printf("Setting RTC time to %02d/%02d/%02d/%02d/%02d/%02d\n",
            buf[1], buf[2], buf[3], buf[4], buf[6], buf[7]);
        esp_err_t err = i2c_master_write_to_device(I2C_RTC_IOX_PORT, PCF85063_ADDR, buf, sizeof(buf), pdMS_TO_TICKS(100));
        if (err != ESP_OK) ESP_LOGE("RTC", "set time failed: %s", esp_err_to_name(err));
        set_system_time_from_rtc_once();
   // }
}
}

// ======================= PRINT_BUTTON ========================


typedef enum {
    PRINT_LOG_NONE = 0,
    PRINT_LOG_COMPLETE,
    PRINT_LOG_INDIVIDUAL,
    PRINT_LOG_INDIVIDUAL_HOME,
    PRINT_LOG_SESSION_COUNTS,
    PRINT_LOG_SESSION_COUNTS_COMPLETED
} print_log_type_t;

// Helper to map sel_str_log_type to enum
static print_log_type_t get_print_log_type(const char *type_str) {
    if (strcmp(type_str, "COMPLETE") == 0) return PRINT_LOG_COMPLETE;
    if (strcmp(type_str, "INDIVIDUAL") == 0) return PRINT_LOG_INDIVIDUAL;
    if (strcmp(type_str, "INDIVIDUAL_HOME") == 0) return PRINT_LOG_INDIVIDUAL_HOME;
    if (strcmp(type_str, "SESSION_COUNTS") == 0) return PRINT_LOG_SESSION_COUNTS;
    if (strcmp(type_str, "SESSION_COUNTS_COMPLETED") == 0) return PRINT_LOG_SESSION_COUNTS_COMPLETED;
    return PRINT_LOG_NONE;
}

void print_button_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    if (target == ui_print && code == LV_EVENT_CLICKED) {
        printf("Print button clicked\n");

        print_log_type_t log_type = get_print_log_type(sel_str_log_type);
        lv_obj_add_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);

        switch (log_type) {
            case PRINT_LOG_COMPLETE: {
                // Retrieve start date from ui_dateRange1
                const char *start_date_str = lv_textarea_get_text(ui_dateRange1);
                int start_day, start_month, start_year;
                sscanf(start_date_str, "%02d/%02d/%04d", &start_day, &start_month, &start_year);
                printf("Parsed start date: %02d/%02d/%04d\n", start_day, start_month, start_year);

                // Retrieve end date from ui_dateRange2
                const char *end_date_str = lv_textarea_get_text(ui_dateRange2);
                int end_day, end_month, end_year;
                sscanf(end_date_str, "%02d/%02d/%04d", &end_day, &end_month, &end_year);
                printf("Parsed end date: %02d/%02d/%04d\n", end_day, end_month, end_year);

                print_operator_logs_date_range_completed(start_day, start_month, start_year, end_day, end_month, end_year);
                break;
            }
            case PRINT_LOG_INDIVIDUAL: {
                const char *start_date_str = lv_textarea_get_text(ui_dateRange1);
                int start_day, start_month, start_year;
                sscanf(start_date_str, "%02d/%02d/%04d", &start_day, &start_month, &start_year);
                printf("Parsed start date: %02d/%02d/%04d\n", start_day, start_month, start_year);

                const char *end_date_str = lv_textarea_get_text(ui_dateRange2);
                int end_day, end_month, end_year;
                sscanf(end_date_str, "%02d/%02d/%04d", &end_day, &end_month, &end_year);
                printf("Parsed end date: %02d/%02d/%04d\n", end_day, end_month, end_year);

                print_operator_logs_date_range(selected_index_individual, start_day, start_month, start_year, end_day, end_month, end_year);
                break;
            }
            case PRINT_LOG_INDIVIDUAL_HOME: {
                const char *start_date_str = lv_textarea_get_text(ui_dateRange1);
                int start_day, start_month, start_year;
                sscanf(start_date_str, "%02d/%02d/%04d", &start_day, &start_month, &start_year);
                printf("Parsed start date: %02d/%02d/%04d\n", start_day, start_month, start_year);

                const char *end_date_str = lv_textarea_get_text(ui_dateRange2);
                int end_day, end_month, end_year;
                sscanf(end_date_str, "%02d/%02d/%04d", &end_day, &end_month, &end_year);
                printf("Parsed end date: %02d/%02d/%04d\n", end_day, end_month, end_year);

                print_operator_logs_date_range(idx_home_drp_down, start_day, start_month, start_year, end_day, end_month, end_year);
                break;
            }
            case PRINT_LOG_SESSION_COUNTS: {
                char session_count_str[8];
                lv_roller_get_selected_str(ui_sessionRoller, session_count_str, sizeof(session_count_str));
                int session_count = atoi(session_count_str);
                printf("Selected session count: %d\n", session_count);
                print_operator_logs(idx_home_drp_down, session_count);
                break;
            }
            case PRINT_LOG_SESSION_COUNTS_COMPLETED: {
                char session_count_str[8];
                lv_roller_get_selected_str(ui_sessionRoller, session_count_str, sizeof(session_count_str));
                int session_count = atoi(session_count_str);
                printf("Selected session count: %d\n", session_count);
                print_operator_logs_completed(session_count);
                break;
            }
            default:
                printf("No valid log type selected for printing.\n");
                break;
        }
    }
}
////////////////////////////work log /////////////////////////////////

typedef enum {
    WORK_LOG_NONE = 0,
    WORK_LOG_INDIVIDUAL,
    WORK_LOG_COMPLETE,
    WORK_LOG_DATE_RANGE_START,
    WORK_LOG_DATE_RANGE_END,
    WORK_LOG_SESSION_ROLLER
} work_log_event_type_t;

static work_log_event_type_t get_work_log_event_type(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    if (target == ui_worklogDrdn && code == LV_EVENT_VALUE_CHANGED)
        return WORK_LOG_INDIVIDUAL;
    if (target == ui_dateRange1 && code == LV_EVENT_CLICKED)
        return WORK_LOG_DATE_RANGE_START;
    if (target == ui_dateRange2 && code == LV_EVENT_CLICKED)
        return WORK_LOG_DATE_RANGE_END;
    if (target == ui_sessionRoller && code == LV_EVENT_VALUE_CHANGED)
        return WORK_LOG_SESSION_ROLLER;
    if ((code == LV_EVENT_VALUE_CHANGED || code == LV_EVENT_CLICKED) && (target == ui_Calendar2))
        return WORK_LOG_COMPLETE;
    return WORK_LOG_NONE;
}

void work_log_event_cb(lv_event_t *e) {
    static lv_obj_t *active_date_field = NULL;
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    time_t now = time(NULL);
    struct tm tm_now; localtime_r(&now, &tm_now);

    lv_dropdown_get_selected_str(ui_worklogDrdn, sel_str, sizeof(sel_str));
    printf("Dropdown changed: selected='%s'\n", sel_str);

    work_log_event_type_t event_type = get_work_log_event_type(e);

    switch (event_type) {
        case WORK_LOG_DATE_RANGE_START: {
            printf("ui_dateRange1 clicked\n");

            active_date_field = ui_dateRange1; // User is picking FROM date
            lv_obj_clear_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN); // Show calendar
            lv_obj_clear_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN); // Show calendar
            lv_obj_clear_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN); // Show calendar
            lv_obj_clear_flag(ui_Calendar2, LV_OBJ_FLAG_HIDDEN); // Show calendar
            snprintf(sel_str, sizeof(sel_str), "dateRange_start");
            break;
        }
        case WORK_LOG_DATE_RANGE_END: {
            printf("ui_dateRange2 clicked\n");
            active_date_field = ui_dateRange2; // User is picking TO date

            lv_obj_clear_flag(ui_Calendar2, LV_OBJ_FLAG_HIDDEN); // Show calendar
            lv_obj_clear_flag(ui_datePanel, LV_OBJ_FLAG_HIDDEN);
            snprintf(sel_str, sizeof(sel_str), "dateRange_end");
            break;
        }
        case WORK_LOG_SESSION_ROLLER: {
            lv_obj_add_flag(ui_dateRange1, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui_dateRange2, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_sessionRoller, LV_OBJ_FLAG_HIDDEN);
            printf("ui_sessionRoller clicked\n");
            lv_roller_get_selected_str(ui_sessionRoller, roller_buf, sizeof(roller_buf));
            printf("Selected session: %s\n", roller_buf);
            printf("ui_SessionRoller clicked\n");
            if(strcmp(sel_str, "INDIVIDUAL") == 0)
                strcpy(sel_str_log_type, "SESSION_COUNTS");
            else if(strcmp(sel_str, "COMPLETE") == 0)
                strcpy(sel_str_log_type, "SESSION_COUNTS_COMPLETED");
            active_date_field = ui_sessionRoller;
            break;
        }
        case WORK_LOG_INDIVIDUAL: {
            if (strcmp(sel_str, "INDIVIDUAL") == 0) {
                printf("Work log INDIVIDUAL\n");
                lv_obj_clear_flag(ui_workLogDropDwn, LV_OBJ_FLAG_HIDDEN);
                lv_dropdown_set_selected(ui_workLogDropDwn, 0);
                lv_dropdown_open(ui_workLogDropDwn);
                strcpy(sel_str_log_type, "INDIVIDUAL");
                lv_obj_clear_flag(ui_dateRange1, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_dateRange2, LV_OBJ_FLAG_HIDDEN);
            } else if (strcmp(sel_str, "COMPLETE") == 0) {
                printf("Work log COMPLETE\n");
                lv_obj_add_flag(ui_workLogDropDwn, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_closeButton, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_dateRange1, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_dateRange2, LV_OBJ_FLAG_HIDDEN);
                strcpy(sel_str_log_type, "COMPLETE");
            } else {
                printf("No selection made\n");
            }
            break;
        }
        case WORK_LOG_COMPLETE: {
            lv_obj_add_flag(ui_sessionRoller, LV_OBJ_FLAG_HIDDEN);
            lv_calendar_date_t sel_date;
            printf("lv_calendar_set_today_date called with: %04d-%02d-%02d\n", tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
            if ( lv_calendar_get_pressed_date(ui_Calendar2, &sel_date)) {
                lv_obj_add_flag(ui_workLogDropDwn, LV_OBJ_FLAG_HIDDEN);
                printf("Selected date: %02d/%02d/%04d\n", sel_date.day, sel_date.month, sel_date.year);
                lv_obj_clear_flag(active_date_field, LV_OBJ_FLAG_HIDDEN);
                char date_buf[32];
                snprintf(date_buf, sizeof(date_buf), "%02d/%02d/%04d", sel_date.day, sel_date.month, sel_date.year);
                lv_textarea_set_text(active_date_field, date_buf);
            } else {
                printf("No date selected on calendar\n");
            }
            break;
        }
        case WORK_LOG_NONE:
        default:
            // No action
            break;
    }
}
//======================== HOME_INDIVIDUAL WORK LOG BUTTON =======================

void homeworklog_button_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    if (target == ui_worklogButton && code == LV_EVENT_CLICKED) {
        printf("Home work log button clicked\n");
        strcpy(sel_str_log_type, "INDIVIDUAL_HOME");
        lv_obj_clear_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
        //hide dropdown2, ui_cddelayPanel, ui_reprintPanel, ui_rtTimePanel
        lv_obj_add_flag(uic_Dropdown2, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_cddelayPanel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_reprintPanel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_rtTimePanel, LV_OBJ_FLAG_HIDDEN);
        //display a operator name worklogName
        //get operator name from index of dropdown2 and display worklogName
        char operator_name[64] = {0};
        lv_dropdown_get_selected_str(uic_Dropdown2, operator_name, sizeof(operator_name));
        printf("Selected operator for work log: %s\n", operator_name);
        lv_label_set_text(ui_worklogName, operator_name);
        idx_home_drp_down = lv_dropdown_get_selected(uic_Dropdown2);

      //  lv_obj_clear_flag(ui_dateRange1, LV_OBJ_FLAG_HIDDEN);
       // lv_obj_clear_flag(ui_dateRange2, LV_OBJ_FLAG_HIDDEN);
       // lv_obj_add_flag(ui_Dropdown2, LV_OBJ_FLAG_HIDDEN);

    }
}

//======================== INDIVIDUAL WORK LOG =======================

typedef enum {
    INDIVIDUAL_WORK_LOG_NONE = 0,
    INDIVIDUAL_WORK_LOG_SELECT
} individual_work_log_event_type_t;

static individual_work_log_event_type_t get_individual_work_log_event_type(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);

    if (target == ui_workLogDropDwn && code == LV_EVENT_VALUE_CHANGED)
        return INDIVIDUAL_WORK_LOG_SELECT;
    return INDIVIDUAL_WORK_LOG_NONE;
}

void individual_work_log_event_cb(lv_event_t *e) {


    printf("individual_work_log_event_cb called\n");

    char selected_name[64] = {0};
    lv_dropdown_get_selected_str(ui_workLogDropDwn, selected_name, sizeof(selected_name));

    individual_work_log_event_type_t event_type = get_individual_work_log_event_type(e);
    
    // Select and highlight ui_workLogDropDwn
    lv_obj_add_flag(ui_workLogDropDwn, LV_PART_SELECTED);

    switch (event_type) {
        case INDIVIDUAL_WORK_LOG_SELECT: {
            selected_index_individual = lv_dropdown_get_selected(ui_workLogDropDwn);
            printf("Selected index for work log: %d\n", selected_index_individual);
            printf("Selected user for work log: %s\n", selected_name);
            lv_obj_add_flag(ui_workLogDropDwn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
            //display a operator name worklogName
            //get operator name from index of workLogDropDwn and display worklogName
            lv_label_set_text(ui_worklogName, selected_name);
            lv_obj_clear_flag(ui_closeButton, LV_OBJ_FLAG_HIDDEN);
            break;
        }
        case INDIVIDUAL_WORK_LOG_NONE:
        default:
            // No action
            break;
    }
}

    

// ======================= DEVICE LOG =======================
void device_log_event_cb(lv_event_t *e) {
    //recent run duration (10:00)  min:sec
    //last or recent operator login recent run duration  (10:00)  min:sec
    int idx = lv_dropdown_get_selected(uic_Dropdown2);
    if (idx < 0 || idx >= OPERATORS_MAX_LEN) idx = 0; // fallback to admin
        printf("Selected index: %d\n", idx);
 
        // Update UI
        ta_set_text_async(ui_TextArea10, operators[idx].store_recent_run_duration);
        // Update last active timestamp
        lv_textarea_set_text(ui_TextArea9, operators[idx].store_last_active_time_stamp);
        printf("Last Active Timestamp: %s\n", operators[idx].store_last_active_time_stamp);
 
 
        // Update cumulative run time
        int32_t total_seconds = 0;
        for (int i = 0; i < OPERATORS_MAX_LEN; ++i) {
            for (int j = 0; j < MAX_COUNTS; ++j) {
                total_seconds += operators[i].logs[j].elapsed_seconds;
            }
        }
 
        int total_hours = total_seconds / 3600;
        int total_minutes = (total_seconds % 3600) / 60;
 
        snprintf(operators[idx].store_cumulative_run_time, sizeof(operators[idx].store_cumulative_run_time), "%02d:%02d",
             total_hours, total_minutes);
        printf("Cumulative Run Time: %s\n", operators[idx].store_cumulative_run_time);
 
        ta_set_text_async(ui_TextArea6, operators[idx].store_cumulative_run_time);
 
}
// ======================= FACTORY RESET =======================
void factory_reset_event_cb(lv_event_t *e) {
    // Implement factory reset logic here
    lv_obj_add_flag(ui_factoryResettingpanel, LV_OBJ_FLAG_HIDDEN);
    Storage_erase();
    notification_refresh("Factory Reset Done");
}

// ======================= SERVICE RESET =======================
void service_reset_event_cb(lv_event_t *e) {
    // Implement service reset logic here
    lv_obj_add_flag(ui_ServicenotificationPanel, LV_OBJ_FLAG_HIDDEN);
    notification_refresh("Service Reset Done");

    time_t now = time(NULL);
    struct tm tm_now; localtime_r(&now, &tm_now);
    users[1].day = tm_now.tm_mday;
    users[1].month = tm_now.tm_mon + 1;
    users[1].time = (tm_now.tm_hour * 100) + tm_now.tm_min;
    users[1].year = tm_now.tm_year + 1900;
    Storage_write();
    printf("Service Reset: Date set to %02d/%02d/%04d %02d:%02d\n", users[1].day, users[1].month, users[1].year, tm_now.tm_hour, tm_now.tm_min);


    if((tm_now.tm_mon + 1 - users[1].month) >= 3 || (tm_now.tm_mday - users[1].day) >= 90) {  // 3 months or 90 days reached , now test set to 0
        notification_refresh("Service Due: Call Service Person");
        printf("Service Due: Call Service Person\n");
    } else {
        printf("Service Not Due\n");
        printf("Service Not Due: Current Date %02d/%02d, Last Service Date %02d/%02d\n", tm_now.tm_mday, tm_now.tm_mon + 1, users[1].day, users[1].month);
    }
}

// ======================= NOTIFICATION REFRESH =======================

static void notification_hide_cb(lv_timer_t *timer) {
    lv_obj_add_flag(ui_notificationTextArea1, LV_OBJ_FLAG_HIDDEN);
    lv_timer_del(timer);
}

void notification_refresh(const char *text) {
    lv_textarea_set_text(ui_notificationTextArea1, text ? text : "");
    lv_obj_clear_flag(ui_notificationTextArea1, LV_OBJ_FLAG_HIDDEN);
    // Hide after 5 seconds (5000 ms)
    lv_timer_t *timer = lv_timer_create(notification_hide_cb, 5000, NULL);
    (void)timer;
}

// ======================= workLogRollerREFRESH =======================

void workLogRoller_refresh(void) {
    char options[512] = {0};
    size_t off = 0;

    for (int i = 0; i < OPERATORS_MAX_LEN; ++i) {
        if (operators[i].op.operator_name[0] != '\0') {

            // --- prevent duplicate names ---
            if (strstr(options, operators[i].op.operator_name) != NULL) {
                continue; // already added
            }

            int n = snprintf(options + off, sizeof(options) - off,
                             "%s\n", operators[i].op.operator_name);
            if (n < 0) { options[off] = '\0'; break; }
            if ((size_t)n >= sizeof(options) - off) {
                options[sizeof(options) - 1] = '\0';
                off = sizeof(options) - 1;
                break;
            }
            off += (size_t)n;
        }
    }

    if (off > 0 && options[off - 1] == '\n') {
        options[off - 1] = '\0';
    }
    lv_dropdown_set_options(ui_workLogDropDwn, options);

}



// ======================= USER DROPDOWN REFRESH =======================
// static uint16_t s_userlog_add_new_index = 0;  // index of the "Add New User" option
 
static void user_dropdown_refresh(void) {
    // Build options: existing users (skip admin at index 0) + "Add New User"
    char options[512];
    size_t off = 0;
    uint16_t count = 0;
 
    for (int i = 1; i < OPERATORS_MAX_LEN; ++i) {
        if (operators[i].op.operator_name[0] != '\0') {
            int n = snprintf(options + off, sizeof(options) - off, "%s\n", operators[i].op.operator_name);
            if (n < 0) { options[off] = '\0'; break; }
            if ((size_t)n >= sizeof(options) - off) { // truncation guard
                options[sizeof(options) - 1] = '\0';
                off = sizeof(options) - 1;
                break;
            }
            off += (size_t)n;
            count++;
        }
    }
    // Append the "Add New User" option (no trailing newline)
    snprintf(options + off, sizeof(options) - off, "%s", "Add New User");
 
    lv_dropdown_set_options(ui_userlogDrdn, options);

    s_userlog_add_new_index = count;  // last entry index
 
    /////////////////////////////////// main_dropdown_mode ///////////////////////////
    main_dropdown_mode();
}
// ========================= Delete storage =========================
 
void yes_button_event_cb(lv_event_t *e) {
    uint16_t sel = lv_dropdown_get_selected(ui_userlogDrdn);
    // Find the correct user index by name (skip admin at index 0)
    char selected_name[64] = {0};
    lv_dropdown_get_selected_str(ui_userlogDrdn, selected_name, sizeof(selected_name));
    int del_idx = -1;
    for (int i = 1; i < OPERATORS_MAX_LEN; ++i) {
        if (strcmp(operators[i].op.operator_name, selected_name) == 0) {
            del_idx = i;
            break;
        }
    }
    if (del_idx > 0 && del_idx < OPERATORS_MAX_LEN) {
        operators[del_idx].op.operator_name[0] = '\0';
        operators[del_idx].op.operator_password[0] = '\0';
        Storage_write();
        user_dropdown_refresh();
        workLogRoller_refresh(); // Refresh workLogRoller after deletion
        // Always select "Add New User" after deletion
        lv_dropdown_set_selected(ui_userlogDrdn, s_userlog_add_new_index);
 
        lv_textarea_set_text(ui_userlogUser, "");
        lv_textarea_set_text(ui_userlogPass, "");
        printf("Deleted user: %s (slot %d)\n", selected_name, del_idx);
    } else {
        printf("Invalid user slot for deletion: %d\n", del_idx);
    }
 
    lv_obj_add_flag(ui_AdminPanel2, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui_deletePanel, LV_OBJ_FLAG_HIDDEN);
}
 
// ========================= ADD NEW USER FLOW =========================
typedef enum {
    NEW_USER_EVENT_NONE = 0,
    NEW_USER_EVENT_DROPDOWN_CHANGED,
    NEW_USER_EVENT_KEYBOARD_READY,
    NEW_USER_EVENT_KEYBOARD_CANCEL
} new_user_event_type_t;

static new_user_event_type_t get_new_user_event_type(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target(e);
    if (target == ui_userlogDrdn && code == LV_EVENT_VALUE_CHANGED)
        return NEW_USER_EVENT_DROPDOWN_CHANGED;
    if (target == ui_userlogKeyboard && code == LV_EVENT_READY)
        return NEW_USER_EVENT_KEYBOARD_READY;
    if (target == ui_userlogKeyboard && code == LV_EVENT_CANCEL)
        return NEW_USER_EVENT_KEYBOARD_CANCEL;
    return NEW_USER_EVENT_NONE;
}

void new_user_add_cb(lv_event_t * e) {
    lv_obj_t *kb = ui_userlogKeyboard; // keyboard widget
    new_user_event_type_t event_type = get_new_user_event_type(e);

    switch (event_type) {
    case NEW_USER_EVENT_DROPDOWN_CHANGED: {
        uint16_t sel = lv_dropdown_get_selected(ui_userlogDrdn);
        if (sel == s_userlog_add_new_index) {
            // Add new user: clear fields
            lv_textarea_set_text(ui_userlogUser, "");
            lv_textarea_set_text(ui_userlogPass, "");
            lv_obj_clear_flag(kb, LV_OBJ_FLAG_HIDDEN);
            notification_refresh("Adding new user");
        } else {
            // Edit existing user: fill fields with selected user's data
            notification_refresh("Editing existing user");
            char selected_name[64] = {0};
            lv_dropdown_get_selected_str(ui_userlogDrdn, selected_name, sizeof(selected_name));
            int idx = -1;
            for (int i = 1; i < OPERATORS_MAX_LEN; ++i) {
                if (strcmp(operators[i].op.operator_name, selected_name) == 0) {
                    idx = i;
                    break;
                }
            }
            if (idx > 0 && idx < OPERATORS_MAX_LEN) {
                lv_textarea_set_text(ui_userlogUser, operators[idx].op.operator_name);
                lv_textarea_set_text(ui_userlogPass, operators[idx].op.operator_password);
                printf("Editing user: %s (slot %d)\n", operators[idx].op.operator_name, idx);
            } else {
                lv_textarea_set_text(ui_userlogUser, "");
                lv_textarea_set_text(ui_userlogPass, "");
                printf("No user found for selection: %s\n", selected_name);
            }
            lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        }
        lv_keyboard_set_textarea(kb, ui_userlogUser);
        lv_obj_clear_state(ui_userlogUser, LV_STATE_FOCUSED);
        lv_obj_add_state(ui_userlogUser, LV_STATE_FOCUSED);
        break;
    }
    case NEW_USER_EVENT_KEYBOARD_READY: {
        const char *user_txt = lv_textarea_get_text(ui_userlogUser);
        const char *pass_txt = lv_textarea_get_text(ui_userlogPass);
        if (!user_txt) user_txt = "";
        if (!pass_txt) pass_txt = "";

        if (user_txt[0] == '\0') {
            printf("Cannot add empty user name.\n");
            notification_refresh("Cannot add empty user name");
            lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
            break;
        }

        uint16_t sel = lv_dropdown_get_selected(ui_userlogDrdn);
        if (sel != s_userlog_add_new_index) {
            char selected_name[64] = {0};
            lv_dropdown_get_selected_str(ui_userlogDrdn, selected_name, sizeof(selected_name));
            int idx = -1;
            for (int i = 1; i < OPERATORS_MAX_LEN; ++i) {
                if (strcmp(operators[i].op.operator_name, selected_name) == 0) {
                    idx = i;
                    break;
                }
            }
            if (idx > 0 && idx < OPERATORS_MAX_LEN) {
                snprintf(operators[idx].op.operator_name, sizeof(operators[idx].op.operator_name), "%s", user_txt);
                snprintf(operators[idx].op.operator_password, sizeof(operators[idx].op.operator_password), "%s", pass_txt);
                Storage_write();
                lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
                user_dropdown_refresh();
                workLogRoller_refresh();
                lv_dropdown_set_selected(ui_userlogDrdn, sel);
                printf("Updated user: %s (slot %d)\n", operators[idx].op.operator_name, idx);
                lv_textarea_set_text(ui_userlogUser, "");
                lv_textarea_set_text(ui_userlogPass, "");
                lv_obj_add_flag(ui_AdminPanel2, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(ui_userlogDrdn, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_state(ui_userlogDrdn, LV_STATE_FOCUS_KEY);
                lv_event_send(ui_userlogDrdn, LV_EVENT_CLICKED, LV_KEY_ENTER);
                break;
            }
        }

        int idx = -1;
        int free_idx = -1;
        for (int i = 1; i < OPERATORS_MAX_LEN; ++i) {
            if (strcmp(operators[i].op.operator_name, user_txt) == 0) {
                idx = i;
                break;
            }
            if (operators[i].op.operator_name[0] == '\0' && free_idx < 0) {
                free_idx = i;
            }
        }

        if (idx >= 0) {
            snprintf(operators[idx].op.operator_password, sizeof(operators[idx].op.operator_password), "%s", pass_txt);
        } else {
            int add_idx = (free_idx >= 0) ? free_idx : (OPERATORS_MAX_LEN - 1);
            snprintf(operators[add_idx].op.operator_name, sizeof(operators[add_idx].op.operator_name), "%s", user_txt);
            snprintf(operators[add_idx].op.operator_password, sizeof(operators[add_idx].op.operator_password), "%s", pass_txt);
            idx = add_idx;
        }

        Storage_write();
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        user_dropdown_refresh();
        workLogRoller_refresh();
        lv_dropdown_set_selected(ui_userlogDrdn, idx);

        printf("New/updated user: %s (slot %d)\n", operators[idx].op.operator_name, idx);
        notification_refresh("User added/updated");
        lv_textarea_set_text(ui_userlogUser, "");
        lv_textarea_set_text(ui_userlogPass, "");

        lv_obj_add_flag(ui_AdminPanel2, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_userlogDrdn, LV_OBJ_FLAG_HIDDEN);

        lv_obj_add_state(ui_userlogDrdn, LV_STATE_FOCUS_KEY);
        lv_event_send(ui_userlogDrdn, LV_EVENT_CLICKED, LV_KEY_ENTER);
        break;
    }
    case NEW_USER_EVENT_KEYBOARD_CANCEL:
        lv_obj_add_flag(ui_AdminPanel2, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(ui_userlogUser, "");
        lv_textarea_set_text(ui_userlogPass, "");
        lv_dropdown_set_selected(ui_userlogDrdn, s_userlog_add_new_index);
        break;
    default:
        break;
    }
}
 
 
// ========================= Admin Button =========================
 
void admin_button_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        printf("Admin button clicked\n");
        lv_obj_add_flag(ui_stopButton, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_startButton, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_Dropdown2, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
        stop_function(NULL);

    }
}
// ===== Admin login focus/keyboard =====
 
void ta_focus_cb_1(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED && code != LV_EVENT_FOCUSED) return;
 
    lv_obj_t *ta = lv_event_get_target(e);
    lv_keyboard_set_textarea(ui_adminKeyboard, ta);          // one kb, switch target
    lv_obj_clear_flag(ui_adminKeyboard, LV_OBJ_FLAG_HIDDEN); // show kb
   
}
 // =============== SERVICE RESET ADMIN USER NAME PASSWORD ================
void kb_service_cb_1(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
 
    lv_obj_t *kb = lv_event_get_target(e);
    lv_obj_t *ta = lv_keyboard_get_textarea(kb);
    if (!ta) return;
 
        // Show current value in textarea
        // lv_textarea_set_text(ui_serviceuserTextArea, users[1].user_id);
        // Show current value in textarea
   // lv_textarea_set_text(uic_servicepassTextArea1, users[1].password);
    lv_obj_clear_flag(ui_serviceKeyboard, LV_OBJ_FLAG_HIDDEN);

    if (code == LV_EVENT_VALUE_CHANGED) {
        const char *txt = lv_textarea_get_text(ta);
 
        if (ta == uic_servicepassTextArea1) {
            printf("In Service Pass Area\n");
            strncpy(users[1].password, txt, sizeof(users[1].password) - 1);
            users[1].password[sizeof(users[1].password) - 1] = '\0';

        } else if (ta == ui_serviceuserTextArea) {
            printf("In Service text area\n");
            strncpy(users[1].user_id, txt, sizeof(users[1].user_id) - 1);
            users[1].user_id[sizeof(users[1].user_id) - 1] = '\0';

        }
        return;
    }
   if (code == LV_EVENT_READY) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        // print service pass and text
        printf("Admin Username: %s\n", users[1].user_id);
        printf("Admin Password: %s\n", users[1].password);
        Storage_write(); // persist once
        lv_obj_add_flag(ui_serviceadminPanel, LV_OBJ_FLAG_HIDDEN);

   }


    }


void kb_event_cb_1(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
 
    lv_obj_t *kb = lv_event_get_target(e);
    lv_obj_t *ta = lv_keyboard_get_textarea(kb);
    if (!ta) return;
 
    if (code == LV_EVENT_VALUE_CHANGED) {
        const char *txt = lv_textarea_get_text(ta);
 
        if (ta == ui_adminUser) {
            strncpy(users[0].user_id, txt, sizeof(users[0].user_id) - 1);
            users[0].user_id[sizeof(users[0].user_id) - 1] = '\0';
        } else if (ta == ui_adminPass) {
            strncpy(users[0].password, txt, sizeof(users[0].password) - 1);
            users[0].password[sizeof(users[0].password) - 1] = '\0';
        }
        return;
    }
 
    if (code == LV_EVENT_READY) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
 

        users[1].user_id[sizeof(users[1].user_id) - 1] = '\0';
        users[1].password[sizeof(users[1].password) - 1] = '\0';

        bool admin = false;

        if (users[1].user_id[0] != '\0' && users[1].password[0] != '\0') {
            admin = (strcmp(users[0].user_id, users[1].user_id) == 0) &&
                (strcmp(users[0].password, users[1].password) == 0);
        } else {
            admin = (strcmp(users[0].user_id, "admin") == 0) &&
                (strcmp(users[0].password, "1234") == 0);
        }


 
        const bool service = (strcmp(users[0].user_id, "service") == 0) &&
                        (strcmp(users[0].password, "1234") == 0);
        if (admin) {
 
           // printf("Admin login successful.\n");
            Storage_write(); // persist once
 
            // Optional: tweak panels if needed
            _ui_flag_modify(ui_Dropdown2,LV_OBJ_FLAG_HIDDEN, _UI_MODIFY_FLAG_ADD);
 
            // Clear focus/caret
            lv_obj_clear_state(ui_adminUser, LV_STATE_FOCUSED);
            lv_obj_clear_state(ui_adminPass, LV_STATE_FOCUSED);
 
            lv_textarea_set_text(ui_adminUser, "");
            lv_textarea_set_text(ui_adminPass, "");
            lv_indev_reset(NULL, ui_adminUser);
 
            printf("Admin login successful.\n");
            notification_refresh("Admin login successful !");
          //  lv_obj_add_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
         //   lv_obj_add_flag(ui_userlogDrdn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui_admin, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui_Image5, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(ui_userlogDrdn, LV_OBJ_FLAG_HIDDEN);

           
           
        }
        else if (service)
        {
            /* code */
            printf("Service login successful.\n");
            lv_obj_clear_flag(ui_ServicePanel, LV_OBJ_FLAG_HIDDEN);
            notification_refresh("Service login successful !");
        }
        else {
            printf("Invalid credentials.\n");
            notification_refresh("Invalid credentials entered !");
           // lv_obj_clear_flag(ui_passerrorPanel6, LV_OBJ_FLAG_HIDDEN);
 
        }
        return;
    }
 
    if (code == LV_EVENT_CANCEL) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        return;
    }
}

// =========================== HOME BUTTON =========================
void home_button_event_cb(lv_event_t *e) {
    notification_refresh("    SVM ENTERPRISE !");
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        printf("Home button clicked\n");
        lv_obj_add_flag(ui_AdminPanel_1, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_userlogDrdn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_Dropdown2, LV_OBJ_FLAG_HIDDEN);
 
      //  lv_obj_add_flag(ui_Panel11, LV_OBJ_FLAG_HIDDEN);
     //   lv_obj_add_flag(ui_Panel16, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_ServicePanel, LV_OBJ_FLAG_HIDDEN);
 
        lv_obj_clear_flag(ui_admin, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_Image5, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_Dropdown2, LV_OBJ_FLAG_HIDDEN);
       // lv_obj_clear_flag(ui_Label9, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
        
        lv_textarea_set_text(ui_adminUser, "");
        lv_textarea_set_text(ui_adminPass, "");
        lv_indev_reset(NULL, ui_adminUser);
    }
    set_dropdown_mode();
}
 
 
////////////////////////////////////// SABARI NA END //////////////////////////////////////////////////////////
 
void lvgl_edit_enter_data(void) {

    Storage_write();
}
 
void lvgl_edit_text_view(void) {
;
}
 
// 1) Textarea focus/tap → attach keyboard to that TA and show it
void ta_focus_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED && code != LV_EVENT_FOCUSED) return;
 
    lv_obj_t *ta = lv_event_get_target(e);
    (void)ta; // keep to avoid unused warning if you don't use it here
}
 
// 2) roller for countdown/running time inputs
void roll_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    (void)code;
 
    lv_obj_t *roller = lv_event_get_target(e);
    // show roller (if needed)
    lv_obj_clear_flag(roller, LV_OBJ_FLAG_HIDDEN);  // clear hidden flag
    roller = lv_event_get_target(e);
    if (!roller) return;
 
    // update the corresponding textarea
    char txt[32];
    lv_roller_get_selected_str(roller, txt, sizeof(txt));
 
    int idx = lv_dropdown_get_selected(uic_Dropdown2);
    if (idx < 0 || idx >= OPERATORS_MAX_LEN) idx = 0; // fallback to admin
 
    // get roller selected value to display a textarea
    if (roller == ui_cdminRoller) {
        lv_textarea_set_text(ui_cdMin, txt);
        lv_obj_add_flag(roller, LV_OBJ_FLAG_HIDDEN);
        printf("countdownDelay min = %s\n", txt);
        strcpy(operators[idx].store_cd_min_count_value, txt);       // also store operator value
    } else if (roller == ui_cdsecRoller) {
        lv_textarea_set_text(ui_cdSec, txt);
        lv_obj_add_flag(roller, LV_OBJ_FLAG_HIDDEN);
        printf("countdownDelay sec = %s\n", txt);
        strcpy(operators[idx].store_cd_sec_count_value, txt);        // also store operator value
    } else if (roller == ui_rtminRoller) {
        lv_textarea_set_text(ui_rtMin, txt);
        lv_obj_add_flag(roller, LV_OBJ_FLAG_HIDDEN);
        printf("runningTime min = %s\n", txt);
        strcpy(operators[idx].store_rt_min_count_value, txt);        // also store operator value
    } else if (roller == ui_rtsecRoller) {
        lv_textarea_set_text(ui_rtSec, txt);
        lv_obj_add_flag(roller, LV_OBJ_FLAG_HIDDEN);
        printf("runningTime sec = %s\n", txt);
        strcpy(operators[idx].store_rt_sec_count_value, txt);               // also store operator value
    }
 
    if (s_task_cd || s_task_rt) {
        ta_set_text_async(ui_cdMin, operators[idx].store_cd_min_count_value);
        ta_set_text_async(ui_cdSec, operators[idx].store_cd_sec_count_value);
        ta_set_text_async(ui_rtMin, operators[idx].store_rt_min_count_value);
        ta_set_text_async(ui_rtSec, operators[idx].store_rt_sec_count_value);
        stop_function(NULL);   // stop tasks and reset timers
        }
 
    Storage_write(); // persist changes on sec change
}
 
 
 
void set_dropdown_mode(void) {
    strcpy(operators[0].op.operator_name, "DEFAULT MODE");
    strcpy(operators[0].store_cd_min_count_value, countdown_min_value);
    strcpy(operators[0].store_cd_sec_count_value, countdown_sec_value);
    strcpy(operators[0].store_rt_min_count_value, running_time_min_value);
    strcpy(operators[0].store_rt_sec_count_value, running_time_sec_value);
 
    main_dropdown_mode();
    lv_dropdown_set_selected(uic_Dropdown2, 0);
 
    // DEFAULT mode → put defaults on screen (UI-thread calls)
    lv_textarea_set_text(ui_cdMin, operators[0].store_cd_min_count_value);
    lv_textarea_set_text(ui_cdSec, operators[0].store_cd_sec_count_value);
    lv_textarea_set_text(ui_rtMin, operators[0].store_rt_min_count_value);
    lv_textarea_set_text(ui_rtSec, operators[0].store_rt_sec_count_value);
 
    //dropdown index get
    int idx = lv_dropdown_get_selected(uic_Dropdown2);
    if (idx < 0 || idx >= OPERATORS_MAX_LEN) idx = 0; // fallback to admin
 
    runtime_data_storage.idx = idx;
    runtime_data_storage.runtimer_flag = 0; // clear flag to indicate no countdown/running time has run yet
    // strcpy(runtime_data_storage.store_cd_min_count_value, operators[idx].store_cd_min_count_value);
    // strcpy(runtime_data_storage.store_cd_sec_count_value, operators[idx].store_cd_sec_count_value);
    // strcpy(runtime_data_storage.store_rt_min_count_value, operators[idx].store_rt_min_count_value);
    // strcpy(runtime_data_storage.store_rt_sec_count_value, operators[idx].store_rt_sec_count_value);
    Storage_write();
    printf("Operators and users read from storage. %d\n", runtime_data_storage.idx);
}
 
// 3) password textarea event callback
void password_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target(e);
 
    if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) {
        // one keyboard, point it to the focused textarea
        lv_keyboard_set_textarea(ui_passKeyboard, ta);
    }
    else if (code == LV_EVENT_DEFOCUSED) {
        // optional: detach when leaving the field
        lv_keyboard_set_textarea(ui_passKeyboard, NULL);
    }
}
 
 
// keyboard ready event callback (✓ pressed)
static void kb_ready_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_READY) return;
    lv_obj_t *kb = lv_event_get_target(e);
    lv_obj_t *ta = lv_keyboard_get_textarea(kb);
    const char *pass_txt = lv_textarea_get_text(ta);
 
    int idx = lv_dropdown_get_selected(uic_Dropdown2);
    if (idx < 0 || idx >= OPERATORS_MAX_LEN) idx = 0;
 
    if (strcmp(pass_txt, operators[idx].op.operator_password) == 0) {
        lv_textarea_set_text(ta, "");
        lv_obj_add_flag(ui_passwordPanel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(ui_passerrorPanel6, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(ta, "");   // clear once; no VALUE_CHANGED loop now
   
    }
}
 
 
 
void dropdown_event_cb(lv_event_t * e) {
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code != LV_EVENT_VALUE_CHANGED) return;
 
        idx_home_drp_down = lv_dropdown_get_selected(uic_Dropdown2);
        printf("Selected index: %d\n", idx_home_drp_down);

            if(idx_home_drp_down==0)
            {
                lv_obj_add_flag(ui_passwordPanel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(ui_passerrorPanel6, LV_OBJ_FLAG_HIDDEN);
            }

            if (idx_home_drp_down != 0) {
                lv_obj_clear_flag(ui_passwordPanel, LV_OBJ_FLAG_HIDDEN);
                lv_textarea_set_text(ui_passTextArea, "");
                lv_keyboard_set_textarea(ui_passKeyboard, ui_passTextArea);
            }
 
        // Update UI
        ta_set_text_async(ui_cdMin, operators[idx_home_drp_down].store_cd_min_count_value);
        ta_set_text_async(ui_cdSec, operators[idx_home_drp_down].store_cd_sec_count_value);
        ta_set_text_async(ui_rtMin, operators[idx_home_drp_down].store_rt_min_count_value);
        ta_set_text_async(ui_rtSec, operators[idx_home_drp_down].store_rt_sec_count_value);
 
        //dropdown index get
        if (idx_home_drp_down < 0 || idx_home_drp_down >= OPERATORS_MAX_LEN) idx_home_drp_down = 0; // fallback to admin

        runtime_data_storage.idx = idx_home_drp_down;
        runtime_data_storage.runtimer_flag = 0; // clear flag to indicate no countdown/running time has run yet
        // strcpy(runtime_data_storage.store_cd_min_count_value, operators[idx].store_cd_min_count_value);
        // strcpy(runtime_data_storage.store_cd_sec_count_value, operators[idx].store_cd_sec_count_value);
        // strcpy(runtime_data_storage.store_rt_min_count_value, operators[idx].store_rt_min_count_value);
        // strcpy(runtime_data_storage.store_rt_sec_count_value, operators[idx].store_rt_sec_count_value);
        Storage_write();
 
}
 
 
 
// Stop function (Stop button)
void stop_function(lv_event_t * e) {
    (void)e;
    printf("Stop pressed\n");
 
    // request stop for running tasks
    s_stop_requested = true;
 
    // Delete tasks if alive (force stop)
    if (s_task_cd) {
        vTaskDelete(s_task_cd);
        s_task_cd = NULL;
    }
    if (s_task_rt) {
        vTaskDelete(s_task_rt);
        s_task_rt = NULL;
    }
 
    // Drain semaphore so blocked/left state doesn't leak into next run
    if (s_countdown_done) {
        (void)xSemaphoreTake(s_countdown_done, 0);
    }
 
    // Restore UI to snapshot values (safe via async)
    ta_set_text_async(ui_cdMin, temp_countdown_min_value);
    ta_set_text_async(ui_cdSec, temp_countdown_sec_value);
    ta_set_text_async(ui_rtMin, temp_running_time_min_value);
    ta_set_text_async(ui_rtSec, temp_running_time_sec_value);
 
    // Toggle panels (use async helper)
    panel_flag_t *pf1 = malloc(sizeof(panel_flag_t));
    if (pf1) { pf1->panel = ui_stopButton; pf1->flag = LV_OBJ_FLAG_HIDDEN; pf1->mode = _UI_MODIFY_FLAG_ADD; lv_async_call(panel_flag_cb, pf1); }
    panel_flag_t *pf2 = malloc(sizeof(panel_flag_t));
    if (pf2) { pf2->panel = ui_startButton; pf2->flag = LV_OBJ_FLAG_HIDDEN; pf2->mode = _UI_MODIFY_FLAG_REMOVE; lv_async_call(panel_flag_cb, pf2); }
 
runtime_data_storage.runtimer_flag = 0;
runtime_data_storage.used_seconds = 0;
Storage_write();
}
 
static void start_countdown(void *pvParameters) {
    (void)pvParameters;
 
    int min = snap_cd_min;
    int sec = snap_cd_sec;
 
 
 
    // countdown loop — respects stop flag
    while ((min > 0 || sec > 0) && !s_stop_requested) {
        if (sec == 0) { if (min > 0) { min--; sec = 59; } }
        else { sec--; }
 
        snprintf(cd_min, sizeof(cd_min), "%02d", min);
        snprintf(cd_sec, sizeof(cd_sec), "%02d", sec);
        ta_set_text_async(ui_cdMin, cd_min);
        ta_set_text_async(ui_cdSec, cd_sec);
 
        vTaskDelay(pdMS_TO_TICKS(1000));
 
        snprintf(runtime_data_storage.store_cd_min_count_value, sizeof(runtime_data_storage.store_cd_min_count_value), "%02d", min);
        snprintf(runtime_data_storage.store_cd_sec_count_value, sizeof(runtime_data_storage.store_cd_sec_count_value), "%02d", sec);
 
        runtime_data_storage.runtimer_flag = 1; // set flag to indicate countdown has run
        Storage_write();
    }
 
 
    // only give semaphore if countdown completed naturally (not stopped)
    if (!s_stop_requested && s_countdown_done) {
        xSemaphoreGive(s_countdown_done);
    }
 
    runtime_data_storage.runtimer_flag = 0; // clear flag to indicate countdown done
    Storage_write();
    // mark handle cleared and exit current task
    s_task_cd = NULL;
    vTaskDelete(NULL);
}
static void start_running_time(void *pvParameters) {
    (void)pvParameters;
 
    if (s_countdown_done) xSemaphoreTake(s_countdown_done, portMAX_DELAY);
 
    if (s_stop_requested) { s_task_rt = NULL; vTaskDelete(NULL); }
 
    int min = snap_rt_min;  // 5min
    int sec = snap_rt_sec;   // 0sec
 
    // Operator index (guard against bad index)
    int idx = lv_dropdown_get_selected(uic_Dropdown2);
    if (idx < 0) idx = 0;
 
    // Create new log entry
    int log_index = operators[idx].log_count;
    if (log_index < MAX_COUNTS) {
        operators[idx].logs[log_index].count = (uint8_t)(log_index + 1);
        operators[idx].log_count++;
        time_t now = time(NULL);
        struct tm tm_now; localtime_r(&now, &tm_now);
        operators[idx].logs[log_index].time  = (uint16_t)(tm_now.tm_hour * 100 + tm_now.tm_min);
        operators[idx].logs[log_index].day   = (uint8_t)tm_now.tm_mday;
        operators[idx].logs[log_index].month = (uint8_t)(tm_now.tm_mon + 1);
        operators[idx].logs[log_index].year  = (uint16_t)(tm_now.tm_year + 1900);
        operators[idx].logs[log_index].elapsed_seconds = 0;
        operators[idx].logs[log_index].completed = 0;
        Storage_write();
 
        printf("Log Start Time: %04d-%02d-%02d %02d:%02d\n",
            operators[idx].logs[log_index].year,
            operators[idx].logs[log_index].month,
            operators[idx].logs[log_index].day,
            tm_now.tm_hour, tm_now.tm_min);
    }
    printf("New log created for operator %s at index %d (log count now %d)\n",
        operators[idx].op.operator_name, log_index, operators[idx].log_count);
 
 
    while ((min > 0 || sec > 0) && !s_stop_requested) {
        // tick: 1 second elapsed
        vTaskDelay(pdMS_TO_TICKS(1000));
        runtime_data_storage.used_seconds++;
 
        // decrement remaining time
        if (sec == 0) { if (min > 0) { min--; sec = 59; } }
        else { sec--; }
 
        // update UI
        snprintf(rt_min, sizeof(rt_min), "%02d", min);
        snprintf(rt_sec, sizeof(rt_sec), "%02d", sec);
        ta_set_text_async(ui_rtMin, rt_min);
        ta_set_text_async(ui_rtSec, rt_sec);
 
        // persist snapshot
        snprintf(runtime_data_storage.store_rt_min_count_value,
                 sizeof(runtime_data_storage.store_rt_min_count_value), "%02d", min);
        snprintf(runtime_data_storage.store_rt_sec_count_value,
                 sizeof(runtime_data_storage.store_rt_sec_count_value), "%02d", sec);
 
        runtime_data_storage.runtimer_flag = 1;
 
        //     // write each tick:
        operators[idx].logs[log_index].elapsed_seconds = runtime_data_storage.used_seconds;
 
        uint16_t es = operators[idx].logs[log_index].elapsed_seconds;
 
        operators[idx].logs[log_index].completed = 0;
        printf("Running Time min Log: %u\n", (unsigned)(es / 60));
        printf("Running Time sec Log: %u\n", (unsigned)(es % 60));
        printf("Running Time Log: Incomplete\n");
 
        operators[idx].store_recent_run_duration[0] = '\0';  // Reset recent run duration
        snprintf(operators[idx].store_recent_run_duration, sizeof(operators[idx].store_recent_run_duration), "%u : %u", (unsigned)(es / 60),(unsigned)(es % 60));
        printf("Recent Run Duration: %s\n", operators[idx].store_recent_run_duration);
 
        // Update last active timestamp
        time_t now = time(NULL);
        struct tm tm_now; localtime_r(&now, &tm_now);
        int hour12 = (tm_now.tm_hour % 12 == 0) ? 12 : tm_now.tm_hour % 12;
        const char *ampm = (tm_now.tm_hour >= 12) ? "PM" : "AM";
        snprintf(operators[idx].store_last_active_time_stamp, sizeof(operators[idx].store_last_active_time_stamp),
             "%02d:%02d %s, %02d/%02d/%04d",
             hour12, tm_now.tm_min, ampm, tm_now.tm_mday, tm_now.tm_mon + 1, tm_now.tm_year + 1900);
        printf("Last Active Time Stamp: %s\n", operators[idx].store_last_active_time_stamp);
        Storage_write();
    }
 
    // Finish: restore UI, mark completed if not stopped
    if (!s_stop_requested) {
        ta_set_text_async(ui_cdMin, temp_countdown_min_value);
        ta_set_text_async(ui_cdSec, temp_countdown_sec_value);
        ta_set_text_async(ui_rtMin,  temp_running_time_min_value);
        ta_set_text_async(ui_rtSec,  temp_running_time_sec_value);
 
        panel_flag_t *pf1 = malloc(sizeof(panel_flag_t));
        if (pf1) { pf1->panel = ui_stopButton;  pf1->flag = LV_OBJ_FLAG_HIDDEN; pf1->mode = _UI_MODIFY_FLAG_ADD;    lv_async_call(panel_flag_cb, pf1); }
        panel_flag_t *pf2 = malloc(sizeof(panel_flag_t));
        if (pf2) { pf2->panel = ui_startButton; pf2->flag = LV_OBJ_FLAG_HIDDEN; pf2->mode = _UI_MODIFY_FLAG_REMOVE; lv_async_call(panel_flag_cb, pf2); }
 
        operators[idx].logs[log_index].completed = 1;
        printf("Running Time  min Log: %u\n", (unsigned)(operators[idx].logs[log_index].elapsed_seconds / 60));
        printf("Running Time  sec Log: %u\n", (unsigned)(operators[idx].logs[log_index].elapsed_seconds % 60));
        printf("Running Time Log: Completed\n");
 
        runtime_data_storage.used_seconds = 0; // reset for next run
        Storage_write();
    }
 
    runtime_data_storage.runtimer_flag = 0;
    Storage_write();
 
    s_task_rt = NULL;
    vTaskDelete(NULL);
}
  
// ============================ START =================================
void start_function(lv_event_t * e) {
    (void)e;
 
    // Reset stop request
    s_stop_requested = false;
 
    // Prevent multiple starts
    if (s_task_cd || s_task_rt) {
        printf("Session already running\n");
        return;
    }
 
    // (Re)create or drain semaphore so running_time will always block until countdown gives
    if (!s_countdown_done) {
        s_countdown_done = xSemaphoreCreateBinary();
        configASSERT(s_countdown_done);
        printf("Created countdown semaphore\n");
    } else {
        // drain any stale 'given' from previous run
        (void)xSemaphoreTake(s_countdown_done, 0);
        printf("Drained countdown semaphore\n");
    }
 
    int cdMin, cdSec, rtMin, rtSec;
 
    if(runtime_data_storage.runtimer_flag){
            // Snapshot UI values ON LVGL thread (safe reads)
        ta_set_text_async(ui_cdMin, runtime_data_storage.store_cd_min_count_value);
        ta_set_text_async(ui_cdSec, runtime_data_storage.store_cd_sec_count_value);
        ta_set_text_async(ui_rtMin, runtime_data_storage.store_rt_min_count_value);
        ta_set_text_async(ui_rtSec, runtime_data_storage.store_rt_sec_count_value);
 
        cdMin = atoi(runtime_data_storage.store_cd_min_count_value);
        cdSec = atoi(runtime_data_storage.store_cd_sec_count_value);
        rtMin = atoi(runtime_data_storage.store_rt_min_count_value);
        rtSec = atoi(runtime_data_storage.store_rt_sec_count_value);
        printf("Runtimer flag is set. Restarting timers...\n");
 
        runtime_data_storage.runtimer_flag = false;
    } else{
        // Snapshot UI values ON LVGL thread (safe reads)
        cdMin = atoi(lv_textarea_get_text(ui_cdMin));
        cdSec = atoi(lv_textarea_get_text(ui_cdSec));
        rtMin = atoi(lv_textarea_get_text(ui_rtMin));
        rtSec = atoi(lv_textarea_get_text(ui_rtSec));
 
        strncpy(runtime_data_storage.store_cd_min_count_value, lv_textarea_get_text(ui_cdMin), sizeof(runtime_data_storage.store_cd_min_count_value) - 1);
        runtime_data_storage.store_cd_min_count_value[sizeof(runtime_data_storage.store_cd_min_count_value) - 1] = '\0';
        strncpy(runtime_data_storage.store_cd_sec_count_value, lv_textarea_get_text(ui_cdSec), sizeof(runtime_data_storage.store_cd_sec_count_value) - 1);
        runtime_data_storage.store_cd_sec_count_value[sizeof(runtime_data_storage.store_cd_sec_count_value) - 1] = '\0';
        strncpy(runtime_data_storage.store_rt_min_count_value, lv_textarea_get_text(ui_rtMin), sizeof(runtime_data_storage.store_rt_min_count_value) - 1);
        runtime_data_storage.store_rt_min_count_value[sizeof(runtime_data_storage.store_rt_min_count_value) - 1] = '\0';
        strncpy(runtime_data_storage.store_rt_sec_count_value, lv_textarea_get_text(ui_rtSec), sizeof(runtime_data_storage.store_rt_sec_count_value) - 1);
        runtime_data_storage.store_rt_sec_count_value[sizeof(runtime_data_storage.store_rt_sec_count_value) - 1] = '\0';
 
        runtime_data_storage.used_seconds = 0;
    }
 
    snap_cd_min = cdMin; snap_cd_sec = cdSec;
    snap_rt_min = rtMin; snap_rt_sec = rtSec;
 
    // Store human-readable snapshot strings to restore later
    snprintf(temp_countdown_min_value, sizeof(temp_countdown_min_value), "%02d", cdMin);
    snprintf(temp_countdown_sec_value, sizeof(temp_countdown_sec_value), "%02d", cdSec);
    snprintf(temp_running_time_min_value, sizeof(temp_running_time_min_value), "%02d", rtMin);
    snprintf(temp_running_time_sec_value, sizeof(temp_running_time_sec_value), "%02d", rtSec);
 
    printf("Start pressed: CD %02d:%02d, RT %02d:%02d\n", cdMin, cdSec, rtMin, rtSec);
 
    // Toggle panels (async)
    panel_flag_t *pf1 = malloc(sizeof(panel_flag_t));
    if (pf1) { pf1->panel = ui_startButton; pf1->flag = LV_OBJ_FLAG_HIDDEN; pf1->mode = _UI_MODIFY_FLAG_ADD; lv_async_call(panel_flag_cb, pf1); }
    panel_flag_t *pf2 = malloc(sizeof(panel_flag_t));
    if (pf2) { pf2->panel = ui_stopButton; pf2->flag = LV_OBJ_FLAG_HIDDEN; pf2->mode = _UI_MODIFY_FLAG_REMOVE; lv_async_call(panel_flag_cb, pf2); }
   
    Storage_write(); // persist once
 
    // Launch tasks (they will use the snapshot variables)
    xTaskCreatePinnedToCore(start_countdown,    "Countdown",   8192, NULL, 5, &s_task_cd, 0);
    xTaskCreatePinnedToCore(start_running_time, "RunningTime", 8192, NULL, 5, &s_task_rt, 0);
}
 
    // Add dropdown reset callback
void dropdown_reset_if_running_cb(lv_event_t *e) {
    if (s_task_cd || s_task_rt) {
        // Optional: Refresh UI values based on new dropdown selection
        int idx = lv_dropdown_get_selected(uic_Dropdown2);
        if (idx < 0 || idx >= OPERATORS_MAX_LEN) idx = 0; // fallback to admin
        // Update UI
        ta_set_text_async(ui_cdMin, operators[idx].store_cd_min_count_value);
        ta_set_text_async(ui_cdSec, operators[idx].store_cd_sec_count_value);
        ta_set_text_async(ui_rtMin, operators[idx].store_rt_min_count_value);
        ta_set_text_async(ui_rtSec, operators[idx].store_rt_sec_count_value);
        stop_function(NULL);   // stop tasks and reset timers
        lv_obj_add_flag(ui_passwordPanel, LV_OBJ_FLAG_HIDDEN); // hide password panel
        lv_obj_add_flag(ui_passerrorPanel6, LV_OBJ_FLAG_HIDDEN); // hide password panel
    }
}
 
void runtime_data_read(void) {
 
    printf("Runtime data read check\n");
 
    Storage_read();
    if(runtime_data_storage.runtimer_flag){
        ta_set_text_async(ui_cdMin, runtime_data_storage.store_cd_min_count_value);
        ta_set_text_async(ui_cdSec, runtime_data_storage.store_cd_sec_count_value);
        ta_set_text_async(ui_rtMin, runtime_data_storage.store_rt_min_count_value);
        ta_set_text_async(ui_rtSec, runtime_data_storage.store_rt_sec_count_value);
        start_function(NULL);
    }
}
 
// Print function for operator log details
void print_operator_logs_completed(int count_value) {
    for(int i=0;i<OPERATORS_MAX_LEN;i++)
    {
        if(operators[i].log_count>0)
        {
            print_operator_logs(i,count_value);
        }
    }
}


void print_operator_logs(int operator_index, int count_value) {
    if (operator_index < 0 || operator_index >= OPERATORS_MAX_LEN) {
        printf("Invalid operator index: %d\n", operator_index);
        return;
    }
    printf("------------------------------------\n");
    printf("        SVM ENTERPRISES         \n");
    printf("  1515, SAKTHI NIVAS, VILLIVAKKAM \n");
    printf("   CHENNAI-600049 PH:9442638379  \n");
 
    operator_entry *op = &operators[operator_index];
    printf("---- Operator Log Details ----\n");
    printf("Operator: %s \n", op->op.operator_name);
    printf("Index: %d\n", operator_index);
    printf("Total Sessions: %d\n", op->log_count);
 
    int start = 0;
    int end = op->log_count;
 
    if (count_value > 0 && count_value < op->log_count) {
        start = op->log_count - count_value;
    }
 
    for (int i = start; i < end && i < MAX_COUNTS; ++i) {
        uint16_t raw_time = op->logs[i].time;
        uint8_t hour = raw_time / 100;
        uint8_t minute = raw_time % 100;
        char ampm[] = "AM";
        if (hour >= 12) {
            ampm[0] = 'P';
            if (hour > 12) hour -= 12;
        } else if (hour == 0) {
            hour = 12;
        }
 
        uint8_t day = op->logs[i].day;
        uint8_t month = op->logs[i].month;
        uint16_t year = op->logs[i].year;
 
        printf("Session #%d:\n", op->logs[i].count);
        printf("  Date: %02d/%02d/%04d   Time: %02d:%02d%s\n", day, month, year, hour, minute, ampm);
        printf("  Elapsed Time: %02d:%02d\n", op->logs[i].elapsed_seconds / 60, op->logs[i].elapsed_seconds % 60);
        printf("  Status: %s\n", op->logs[i].completed ? "Completed" : "Incomplete");
        printf("------------------------------------\n");
    }
}
 
void print_operator_logs_date_range(int operator_index, int start_day, int start_month, int start_year, int end_day, int end_month, int end_year) {

    if (operator_index < 0 || operator_index >= OPERATORS_MAX_LEN) {
        printf("Invalid operator index: %d\n", operator_index);
        return;
    }

        operator_entry *op = &operators[operator_index];

        for (int j = 0; j < op->log_count && j < MAX_COUNTS; ++j) {
            uint8_t day   = op->logs[j].day;
            uint8_t month = op->logs[j].month;
            uint16_t year = op->logs[j].year;
 
            int start_value = start_year * 10000 + start_month * 100 + start_day;
            int end_value   = end_year   * 10000 + end_month   * 100 + end_day;
            int log_value   = year * 10000 + month * 100 + day;
 
            if (log_value >= start_value && log_value <= end_value) {
                printf("------------------------------------\n");
                printf("        SVM ENTERPRISES         \n");
                printf("  1515, SAKTHI NIVAS, VILLIVAKKAM \n");
                printf("   CHENNAI-600049 PH:9442638379  \n");
 
                printf("---- Operator Log Details ----\n");
                printf("Operator: %s \n", op->op.operator_name);
                printf("Index: %d\n", operator_index);
                printf("Total Sessions: %d\n", op->log_count);
 
                uint16_t raw_time = op->logs[j].time;  // ✅ fixed
                uint8_t hour = raw_time / 100;
                uint8_t minute = raw_time % 100;
                char ampm[] = "AM";
                if (hour >= 12) {
                    ampm[0] = 'P';
                    if (hour > 12) hour -= 12;
                } else if (hour == 0) {
                    hour = 12;
                }
 
                printf("Session #%d:\n", op->logs[j].count);
                printf("  Date: %02d/%02d/%04d   Time: %02d:%02d%s\n",
                    day, month, year, hour, minute, ampm);
                printf("  Elapsed Time: %02d:%02d\n",
                    op->logs[j].elapsed_seconds / 60,
                    op->logs[j].elapsed_seconds % 60);
                printf("  Status: %s\n", op->logs[j].completed ? "Completed" : "Incomplete");
                printf("------------------------------------\n");
            }
            else
            {
                 printf("No logs found in the specified date range for operator index ");
                 notification_refresh("No logs found...");

            }
        }
}

void print_operator_logs_date_range_completed(int start_day, int start_month, int start_year, int end_day, int end_month, int end_year) {
    for(int i = 0; i < OPERATORS_MAX_LEN; i++) {    
        if (i < 0 || i >= OPERATORS_MAX_LEN) {
            printf("Invalid operator index: %d\n", i);
            return;
        }

        operator_entry *op = &operators[i];

        for (int j = 0; j < op->log_count && j < MAX_COUNTS; ++j) {
            uint8_t day   = op->logs[j].day;
            uint8_t month = op->logs[j].month;
            uint16_t year = op->logs[j].year;
 
            int start_value = start_year * 10000 + start_month * 100 + start_day;
            int end_value   = end_year   * 10000 + end_month   * 100 + end_day;
            int log_value   = year * 10000 + month * 100 + day;
 
            if (log_value >= start_value && log_value <= end_value) {
                printf("------------------------------------\n");
                printf("        SVM ENTERPRISES         \n");
                printf("  1515, SAKTHI NIVAS, VILLIVAKKAM \n");
                printf("   CHENNAI-600049 PH:9442638379  \n");
 
                printf("---- Operator Log Details ----\n");
                printf("Operator: %s \n", op->op.operator_name);
                printf("Index: %d\n", i);
                printf("Total Sessions: %d\n", op->log_count);
 
                uint16_t raw_time = op->logs[j].time;  // ✅ fixed
                uint8_t hour = raw_time / 100;
                uint8_t minute = raw_time % 100;
                char ampm[] = "AM";
                if (hour >= 12) {
                    ampm[0] = 'P';
                    if (hour > 12) hour -= 12;
                } else if (hour == 0) {
                    hour = 12;
                }
 
                printf("Session #%d:\n", op->logs[j].count);
                printf("  Date: %02d/%02d/%04d   Time: %02d:%02d%s\n",
                    day, month, year, hour, minute, ampm);
                printf("  Elapsed Time: %02d:%02d\n",
                    op->logs[j].elapsed_seconds / 60,
                    op->logs[j].elapsed_seconds % 60);
                printf("  Status: %s\n", op->logs[j].completed ? "Completed" : "Incomplete");
                printf("------------------------------------\n");
            }
        else
            {
                 printf("No logs found in the specified date range for operator index");
                 notification_refresh("No logs found...");
            }
        }
    }
}

// Worklog close button event callback
void worklogclose_button_event_cb(lv_event_t * e) {
    (void)e;
    lv_obj_add_flag(ui_singleUserPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ui_Dropdown2, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ui_cddelayPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ui_reprintPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ui_rtTimePanel, LV_OBJ_FLAG_HIDDEN);
}



// ============================ MAIN =================================
void UI_MAIN(void) {
 
 
    /////////////////////////////////////////////// NAVEEN BEGIN //////////////////////////////////////////////////////
 
    //initialize check
    runtime_data_read();
   // wifi_main();
    // Focus handlers to switch one keyboard to any TA
    lv_obj_add_event_cb(ui_cdMin, ta_focus_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_cdMin, ta_focus_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ui_cdSec, ta_focus_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_cdSec, ta_focus_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ui_rtMin, ta_focus_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_rtMin, ta_focus_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ui_rtSec, ta_focus_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_rtSec, ta_focus_cb, LV_EVENT_FOCUSED, NULL);
 
    // rollers: only the events we use
    lv_obj_add_event_cb(ui_cdminRoller, roll_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_cdsecRoller, roll_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_rtminRoller, roll_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_rtsecRoller, roll_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
 
    // Initialize dropdown and set default mode
    set_dropdown_mode();
    // dropdown reset if running
    lv_obj_add_event_cb(uic_Dropdown2, dropdown_reset_if_running_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(uic_Dropdown2, dropdown_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
 
    // Start button: kickoff timers
    lv_obj_add_event_cb(ui_startButton, start_function, LV_EVENT_CLICKED, NULL);
 
    // Stop button
    lv_obj_add_event_cb(ui_stopButton, stop_function, LV_EVENT_CLICKED, NULL);
 
 
 
    // Add user password event callback ONCE (not in dropdown_event_cb)
    lv_obj_add_event_cb(ui_passTextArea, password_event_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(ui_passKeyboard, kb_ready_cb, LV_EVENT_READY, NULL);
 
    /////////////////////////////////////////////// NAVEEN END ////////////////////////////////////////////////////
 
////////////////////////////////////// SABARI NA BEGIN ////////////////////////////////////////////////////////
 
 
    // Admin login
    lv_obj_add_event_cb(ui_adminUser, ta_focus_cb_1, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_adminUser, ta_focus_cb_1, LV_EVENT_FOCUSED, NULL);
 
    lv_obj_add_event_cb(ui_adminPass, ta_focus_cb_1, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_adminPass, ta_focus_cb_1, LV_EVENT_FOCUSED, NULL);
 
    lv_obj_add_event_cb(ui_adminKeyboard, kb_event_cb_1, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_adminKeyboard, kb_event_cb_1, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(ui_adminKeyboard, kb_event_cb_1, LV_EVENT_CANCEL, NULL);
 
 
    // Admin Button
    lv_obj_add_event_cb(ui_admin, admin_button_event_cb, LV_EVENT_CLICKED, NULL);
 
 
    // User dropdown + keyboard for "Add New User" flow
    user_dropdown_refresh(); // initial fill (users + Add New User)
    workLogRoller_refresh();
    lv_dropdown_set_selected(ui_userlogDrdn, s_userlog_add_new_index); // default to Add New User
    lv_obj_add_event_cb(ui_userlogDrdn, new_user_add_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_userlogKeyboard, new_user_add_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(ui_userlogKeyboard, new_user_add_cb, LV_EVENT_CANCEL, NULL);
   // lv_obj_add_event_cb(ui_yesButton, new_user_add_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_yesButton, yes_button_event_cb, LV_EVENT_CLICKED, NULL);
    // HOME button
    lv_obj_add_event_cb(ui_homeButton, home_button_event_cb, LV_EVENT_CLICKED, NULL);

    // SERVICE PANEL
   // lv_obj_add_event_cb(ui_servicecloseButton, serviceclose_button_event_cb, LV_EVENT_CLICKED, NULL);
    // lv_obj_add_event_cb(ui_serviceKeyboard, new_user_add_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(ui_serviceKeyboard, kb_service_cb_1, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui_serviceKeyboard, kb_service_cb_1, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(ui_serviceKeyboard, kb_service_cb_1, LV_EVENT_CANCEL, NULL);

////////////////////////////////////// SABARI NA END //////////////////////////////////////////////////////////
 
    // heap memory
    size_t heap_size = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    printf("Heap size: %d bytes\n", (int)heap_size);

////////////////////////////////////////////RTC CALLBACK//////////////////////////////////////////////////////
       // lv_obj_add_event_cb(ui_Dropdown1, pcf85063_set_time_example, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(ui_Dropdown1, pcf85063_set_time_example, LV_EVENT_VALUE_CHANGED, NULL);
        // rollers: only the events we use
        lv_obj_add_event_cb(ui_hourRoller, pcf85063_set_time_example, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(ui_minRoller,  pcf85063_set_time_example, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(ui_ampmRoller, pcf85063_set_time_example, LV_EVENT_VALUE_CHANGED, NULL);


        lv_obj_add_event_cb(ui_doneButton, callender_done_button_event_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(ui_Button14, callender_done_button_event_cb, LV_EVENT_CLICKED, NULL);

        // lv_obj_add_event_cb(ui_Calendar2, pcf85063_set_time_example, LV_EVENT_VALUE_CHANGED, NULL);
        // lv_obj_add_event_cb(ui_Calendar2, pcf85063_set_time_example, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(ui_Calendar2, callender_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(ui_Calendar2, callender_event_cb, LV_EVENT_CLICKED, NULL);
        
    //    lv_calendar_get_pressed_date(ui_Calendar2, &date);
    //    printf("Selected date: %02d-%02d-%04d\n", date.day, date.month, date.year);
/////////////////////////////////// FACTRY RESET CALLBACK //////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_Button12, factory_reset_event_cb, LV_EVENT_CLICKED, NULL);

/////////////////////////////////// SERVICE RESET CALLBACK //////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_Button11, service_reset_event_cb, LV_EVENT_CLICKED, NULL);

/////////////////////////////////// DEVICE LOG CALLBACK //////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_devicelogDrdn, device_log_event_cb, LV_EVENT_CLICKED, NULL);

/////////////////////////////////// WORK LOG CALLBACK //////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_worklogDrdn, work_log_event_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(ui_worklogDrdn, work_log_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

        lv_obj_add_event_cb(ui_dateRange1, work_log_event_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(ui_dateRange2, work_log_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_add_event_cb(ui_sessionRoller, work_log_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(ui_entireWorklog, work_log_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_add_event_cb(ui_workLogDropDwn, individual_work_log_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
       // lv_obj_add_event_cb(ui_workLogDropDwn, individual_work_log_event_cb, LV_EVENT_CLICKED, NULL);

/////////////////////////////////// NOTIFICATION CALLBACK //////////////////////////////////////////////////////
        lv_timer_create(update_time_label, 1000, NULL);

/////////////////////////////////// PRINT CALLBACK //////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_print, print_button_event_cb, LV_EVENT_CLICKED, NULL);

//////////////////////////////////////HOME WORK LOG BUTTON//////////////////////////////////////////////////////
        lv_obj_add_event_cb(ui_worklogButton, homeworklog_button_event_cb, LV_EVENT_CLICKED, NULL);   
        callender_init();

////////////////////////////////////// CLOSE BUTTON OF WORK LOG //////////////////////////////////////
        lv_obj_add_event_cb(ui_closeButton, worklogclose_button_event_cb, LV_EVENT_CLICKED, NULL);

}
















