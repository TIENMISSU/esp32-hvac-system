    #include <stdio.h>
    #include <stdint.h>
    #include <stddef.h>
    #include "string.h" 
    #include "freertos/FreeRTOS.h"
    #include "freertos/task.h"
    #include "esp_system.h"
    #include "nvs_flash.h"
    #include "esp_event.h"
    #include "esp_wifi.h"
    #include "esp_log.h"
    #include "mqtt_client.h"
    #include "cJSON.h"
    #include "esp_crt_bundle.h"

    // --- THƯ VIỆN I2C VÀ OLED ---
    #include "driver/i2c_master.h"
    #include "esp_lcd_panel_io.h"
    #include "esp_lcd_panel_ops.h"
    #include "esp_lcd_panel_vendor.h"
    #include "esp_lvgl_port.h"
    #include "lvgl.h"

    #include "driver/gpio.h"
    #include "freertos/event_groups.h"
    // ==========================================
    // CẤU HÌNH WIFI & MQTT
    // ==========================================
    #define WIFI_SSID      "Tien" // ĐỔI TÊN WIFI 2.4G CỦA BẠN
    #define WIFI_PASS      "12345678"
    #define BROKER_URL     "mqtts://5b63d74006504b07a1f25a84ac516ac6.s1.eu.hivemq.cloud:8883"
    #define MQTT_USER      "tien_slave"  
    #define MQTT_PASS      "Tienslave12345@" 

    #define I2C_SDA_PIN    16
    #define I2C_SCL_PIN    17
    #define OLED_ADDR      0x3C

    #define FAN_BAR_COUNT 5
    static const char *TAG = "HVAC";
    // Biến toàn cục UI LVGL
    lv_obj_t *label_ap_title, *label_ap_data, *label_ap_mode;
    lv_obj_t *label_ac_title, *label_ac_data, *label_ac_mode;

    // Mảng chứa các vạch sóng 3G (Tối đa 4 vạch mỗi bên)
    lv_obj_t *ap_fan_bars[FAN_BAR_COUNT];
    lv_obj_t *ac_fan_bars[FAN_BAR_COUNT];

    // Hàm phụ trợ để vẽ 1 cụm "Cột sóng 3G"
    void create_3g_bars(lv_obj_t *parent, lv_obj_t *bars_array[], int start_x, int start_y) {
        for (int i = 0; i < FAN_BAR_COUNT; i++) {
            bars_array[i] = lv_obj_create(parent);

            int height = 4 + (i * 3);

            lv_obj_set_size(bars_array[i], 4, height);
            lv_obj_align(
                bars_array[i],
                LV_ALIGN_TOP_LEFT,
                start_x + (i * 6), 
                start_y + (16 - height)
            );

            lv_obj_set_style_radius(bars_array[i], 0, 0);
            lv_obj_set_style_border_color(bars_array[i], lv_color_white(), 0);
            lv_obj_set_style_border_width(bars_array[i], 1, 0);
            lv_obj_set_style_bg_color(bars_array[i], lv_color_black(), 0);
            lv_obj_set_style_pad_all(bars_array[i], 0, 0);
            lv_obj_clear_flag(bars_array[i], LV_OBJ_FLAG_SCROLLABLE);
        }
    }



        static void i2c_scan_debug(i2c_master_bus_handle_t bus)
        {
            ESP_LOGI(TAG, "Scanning I2C bus...");

            bool found = false;

            for (uint8_t addr = 0x03; addr < 0x78; addr++) {
                esp_err_t ret = i2c_master_probe(bus, addr, 100);

                if (ret == ESP_OK) {
                    ESP_LOGI(TAG, "I2C device found at 0x%02X", addr);
                    found = true;
                }
            }

            if (!found) {
                ESP_LOGE(TAG, "No I2C device found. Check SDA/SCL/VCC/GND.");
            }
        }

        static void oled_clear_raw(esp_lcd_panel_handle_t panel_handle)
            {
                static uint8_t clear_buf[128 * 64 / 8];

                memset(clear_buf, 0x00, sizeof(clear_buf));

                esp_err_t ret = esp_lcd_panel_draw_bitmap(
                    panel_handle,
                    0, 0,
                    128, 64,
                    clear_buf
                );

                if (ret == ESP_OK) {
                    ESP_LOGI(TAG, "OLED raw clear OK");
                } else {
                    ESP_LOGE(TAG, "OLED raw clear failed: %s", esp_err_to_name(ret));
                }
            }
    // ==========================================
    // MODULE 1: GIAO DIỆN OLED (TEXT + SÓNG 3G + SYMBOL MODE)
    // ==========================================
    static void oled_init(void) {
        // 2. Dọn dẹp trạng thái ngầm ở chân mới
        gpio_reset_pin(I2C_SDA_PIN);
        gpio_reset_pin(I2C_SCL_PIN);
        gpio_set_direction(I2C_SDA_PIN, GPIO_MODE_INPUT_OUTPUT);
        gpio_set_direction(I2C_SCL_PIN, GPIO_MODE_INPUT_OUTPUT);
        gpio_set_level(I2C_SDA_PIN, 1);
        gpio_set_level(I2C_SCL_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(50));

        // 3. KHỞI TẠO I2C VỚI CHÂN MỚI
        i2c_master_bus_config_t i2c_mst_config = {
            .i2c_port = -1,                 
            .sda_io_num = I2C_SDA_PIN,      // Truyền chân 25
            .scl_io_num = I2C_SCL_PIN,      // Truyền chân 26
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,             
            .flags.enable_internal_pullup = true, 
        };

        i2c_master_bus_handle_t i2c_bus = NULL;
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_mst_config, &i2c_bus));
        i2c_scan_debug(i2c_bus);

        esp_err_t probe_ret = i2c_master_probe(i2c_bus, OLED_ADDR, 1000);
        if (probe_ret != ESP_OK) {
            ESP_LOGE(TAG, "OLED not found at 0x%02X. Check address or wiring.", OLED_ADDR);
            return;
        }

        // Khởi tạo Panel IO
        esp_lcd_panel_io_handle_t io_handle = NULL;
        esp_lcd_panel_io_i2c_config_t io_config = { 
            .dev_addr = OLED_ADDR, 
            .scl_speed_hz = 100000, // VẪN GIỮ 100kHz ĐỂ ĐẢM BẢO ỔN ĐỊNH
            .control_phase_bytes = 1, 
            .dc_bit_offset = 6, 
            .lcd_cmd_bits = 8, 
            .lcd_param_bits = 8 
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &io_config, &io_handle));

        // Khởi tạo Panel SSD1306
        esp_lcd_panel_handle_t panel_handle = NULL;
        esp_lcd_panel_ssd1306_config_t ssd1306_config = {
            .height = 64,
        };

        esp_lcd_panel_dev_config_t panel_config = { 
            .bits_per_pixel = 1, 
            .reset_gpio_num = -1,
            .vendor_config = &ssd1306_config,
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(io_handle, &panel_config, &panel_handle));
        
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
        vTaskDelay(pdMS_TO_TICKS(100));

        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
        vTaskDelay(pdMS_TO_TICKS(200));

        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));
        vTaskDelay(pdMS_TO_TICKS(100));

        // Khởi tạo LVGL
        const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
        ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

        const lvgl_port_display_cfg_t disp_cfg = { 
            .io_handle = io_handle, 
            .panel_handle = panel_handle, 

            // Màn monochrome cần full buffer theo pixel
            .buffer_size = 128 * 64,

            .double_buffer = false, 
            .hres = 128, 
            .vres = 64, 
            .monochrome = true 
        };

        lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
        if (disp == NULL) {
            ESP_LOGE(TAG, "Failed to add LVGL display");
            return;
        }

          if (lvgl_port_lock(1000)) {
        lv_obj_set_style_bg_color(lv_scr_act(), lv_color_black(), 0);
        lv_obj_set_style_text_color(lv_scr_act(), lv_color_white(), 0);

        // --- BỘ KHUNG GIAO DIỆN TRONG oled_init() ---
        lv_obj_t *scr = lv_scr_act();
        lv_obj_clean(scr); // Xóa sạch nội dung cũ
        

        // --- Vạch dọc ngăn cách AC và AP ---
        lv_obj_t *divider = lv_obj_create(scr);
        lv_obj_set_size(divider, 1, 56);
        lv_obj_align(divider, LV_ALIGN_TOP_LEFT, 63, 4);
        lv_obj_set_style_bg_color(divider, lv_color_white(), 0);
        lv_obj_set_style_border_width(divider, 0, 0);
        lv_obj_set_style_radius(divider, 0, 0);
        lv_obj_clear_flag(divider, LV_OBJ_FLAG_SCROLLABLE);
        
        // --- Khu vực AC (Điều hòa) ---
        label_ac_title = lv_label_create(scr);
        lv_label_set_text(label_ac_title, "[AC] WAIT");
        lv_obj_align(label_ac_title, LV_ALIGN_TOP_LEFT, 5, 5);

        label_ac_data = lv_label_create(scr);
        lv_label_set_text(label_ac_data, "Set: -- C");
        lv_obj_align(label_ac_data, LV_ALIGN_TOP_LEFT, 5, 20);

        label_ac_mode = lv_label_create(scr);
        lv_label_set_text(label_ac_mode, "--");
        lv_obj_align(label_ac_mode, LV_ALIGN_TOP_LEFT, 5, 35);

        // Tạo vạch sóng quạt AC
        create_3g_bars(scr, ac_fan_bars, 5, 44);

        // --- Khu vực AP (Máy lọc khí) ---
        label_ap_title = lv_label_create(scr);
        lv_label_set_text(label_ap_title, "[AP] WAIT");
        lv_obj_align(label_ap_title, LV_ALIGN_TOP_LEFT, 70, 5); // Dịch sang nửa phải màn hình

        label_ap_data = lv_label_create(scr);
        lv_label_set_text(label_ap_data, "PM: --");
        lv_obj_align(label_ap_data, LV_ALIGN_TOP_LEFT, 70, 20);

        label_ap_mode = lv_label_create(scr);
        lv_label_set_text(label_ap_mode, "--");
        lv_obj_align(label_ap_mode, LV_ALIGN_TOP_LEFT, 70, 35);

        // Tạo vạch sóng quạt AP
        create_3g_bars(scr, ap_fan_bars, 70, 44);
        
        lvgl_port_unlock();
    } else {
        ESP_LOGW(TAG, "LVGL bận, bỏ lỡ 1 nhịp cập nhật giao diện");
    }
    }

    // Hàm phụ trợ để tô màu cột sóng theo mức quạt
    void update_fan_bars(lv_obj_t *bars_array[], int fan_level) {
        if (fan_level < 0) fan_level = 0;
        if (fan_level > FAN_BAR_COUNT) fan_level = FAN_BAR_COUNT;

        for (int i = 0; i < FAN_BAR_COUNT; i++) {
            if (i < fan_level) {
                lv_obj_set_style_bg_color(bars_array[i], lv_color_white(), 0);
            } else {
                lv_obj_set_style_bg_color(bars_array[i], lv_color_black(), 0);
            }
        }
    }

    // ==========================================
    // MODULE 2: XỬ LÝ LỆNH JSON & HIỂN THỊ ĐỘNG
    // ==========================================
    static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
        esp_mqtt_event_handle_t event = event_data;
        if (event_id == MQTT_EVENT_CONNECTED) {
            esp_mqtt_client_subscribe(event->client, "home/hvac/control", 0);
        } else if (event_id == MQTT_EVENT_DATA) {
            if (strncmp(event->topic, "home/hvac/control", event->topic_len) == 0) {
                cJSON *root = cJSON_ParseWithLength(event->data, event->data_len);
                if (root != NULL) {
                    // Đọc thông số AC
                    cJSON *ac = cJSON_GetObjectItem(root, "ac"); 
                    cJSON *ac_t = cJSON_GetObjectItem(root, "ac_t"); 
                    cJSON *ac_f = cJSON_GetObjectItem(root, "ac_f");
                    cJSON *ac_m = cJSON_GetObjectItem(root, "ac_m"); // Đọc thêm Mode AC
                    
                    // Đọc thông số AP
                    cJSON *ap = cJSON_GetObjectItem(root, "ap"); 
                    cJSON *ap_pm = cJSON_GetObjectItem(root, "ap_pm"); 
                    cJSON *ap_f = cJSON_GetObjectItem(root, "ap_f");
                    cJSON *ap_m = cJSON_GetObjectItem(root, "ap_m"); // Đọc thêm Mode AP

                    if (ac && ap) {
                    if (lvgl_port_lock(1000)) {
                        // --- CẬP NHẬT AC ---
                        lv_label_set_text_fmt(label_ac_title, "AC %s", ac->valueint ? "ON" : "OFF");
                        if (ac_t) lv_label_set_text_fmt(label_ac_data, "T:%dC", ac_t->valueint);
                        if (ac_f) update_fan_bars(ac_fan_bars, ac_f->valueint); 
                        
                        // Đổi Symbol động cho AC
                        if (ac_m) {
                            switch(ac_m->valueint) {
                                case 0: lv_label_set_text(label_ac_mode, "Cool"); break;
                                case 1: lv_label_set_text(label_ac_mode, "Dry"); break;
                                case 2: lv_label_set_text(label_ac_mode, "Fan"); break;
                                default: lv_label_set_text(label_ac_mode, "--"); break;
                            }
                        }

                        // --- CẬP NHẬT AP ---
                        lv_label_set_text_fmt(label_ap_title, "AP %s", ap->valueint ? "ON" : "OFF");
                        if (ap_pm) lv_label_set_text_fmt(label_ap_data, "PM: %d", ap_pm->valueint);
                        if (ap_f) update_fan_bars(ap_fan_bars, ap_f->valueint); 
                        
                        // Đổi Symbol động cho AP
                        if (ap_m) {
                            switch(ap_m->valueint) {
                                case 0: lv_label_set_text(label_ap_mode, "Auto"); break;
                                case 1: lv_label_set_text(label_ap_mode, "Turbo"); break;
                                case 2: lv_label_set_text(label_ap_mode, "Sleep"); break;
                                default: lv_label_set_text(label_ap_mode, "--"); break;
                            }
                        }
                        
                        lvgl_port_unlock();
                    } else {
                        ESP_LOGW(TAG, "LVGL busy, skip update");
                    }
                    }
                    cJSON_Delete(root);
                }
            }
        }
    }

    // ==========================================
    // KẾT NỐI WIFI & ĐỢI IP
    // ==========================================
    static EventGroupHandle_t wifi_event_group;
    #define WIFI_CONNECTED_BIT BIT0

    static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
        if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
        } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
            ESP_LOGW("WIFI", "Mat ket noi Wi-Fi! Dang thu lai...");
            esp_wifi_connect();
        } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
            ESP_LOGI("WIFI", "Da lay duoc IP: " IPSTR, IP2STR(&event->ip_info.ip));
            xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
        }
    }

    void wifi_init_sta(void)
    {
        esp_err_t ret = nvs_flash_init();

        if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
            ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
        {
            ESP_ERROR_CHECK(nvs_flash_erase());
            ret = nvs_flash_init();
        }

        ESP_ERROR_CHECK(ret);

        ESP_ERROR_CHECK(esp_netif_init());
        ESP_ERROR_CHECK(esp_event_loop_create_default());

        esp_netif_create_default_wifi_sta();

        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&cfg));

        wifi_event_group = xEventGroupCreate();

        ESP_ERROR_CHECK(
            esp_event_handler_register(
                WIFI_EVENT,
                ESP_EVENT_ANY_ID,
                &wifi_event_handler,
                NULL));

        ESP_ERROR_CHECK(
            esp_event_handler_register(
                IP_EVENT,
                IP_EVENT_STA_GOT_IP,
                &wifi_event_handler,
                NULL));

        wifi_config_t wifi_config = {};

        strcpy((char*)wifi_config.sta.ssid,
            WIFI_SSID);

        strcpy((char*)wifi_config.sta.password,
            WIFI_PASS);

        ESP_ERROR_CHECK(
            esp_wifi_set_mode(WIFI_MODE_STA));

        ESP_ERROR_CHECK(
            esp_wifi_set_config(
                WIFI_IF_STA,
                &wifi_config));

        ESP_ERROR_CHECK(
            esp_wifi_set_ps(WIFI_PS_NONE));

        ESP_ERROR_CHECK(
            esp_wifi_start());

        ESP_LOGI(TAG, "WiFi started");
    }

    void app_main(void) {
        // 1. Khởi tạo OLED (Nó sẽ báo lỗi nếu hỏng phần cứng, nhưng không làm treo mạch)
        oled_init(); 
        
        // 2. Khởi động Wi-Fi
        wifi_init_sta();
        
        // 3. Ép hệ thống CHỜ đến khi Wi-Fi lấy được IP thành công
        ESP_LOGI("MAIN", "Dang cho Internet...");
        xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
        ESP_LOGI("MAIN", "Da co Internet! Bat dau khoi chay MQTT...");

        // 4. Chỉ chạy MQTT khi chắc chắn đã có mạng
        esp_mqtt_client_config_t mqtt_cfg = { 
            .broker.address.uri = BROKER_URL, 
            .credentials.username = MQTT_USER, 
            .credentials.authentication.password = MQTT_PASS, 
            .broker.verification.crt_bundle_attach = esp_crt_bundle_attach 
        };
        esp_mqtt_client_handle_t client = esp_mqtt_client_init(&mqtt_cfg);
        esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        esp_mqtt_client_start(client);
    }


    