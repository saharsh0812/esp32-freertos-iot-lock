#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

// FreeRTOS Headers
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

// ESP-IDF Drivers & Utilities
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mbedtls/sha256.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_random.h"

// --- Twilio Credentials ---
#define TWILIO_ACCOUNT_SID  "YOUR_TWILIO_AUTH_TOKEN_HERE" 
#define TWILIO_AUTH_TOKEN  "YOUR_TWILIO_AUTH_TOKEN_HERE"     // Paste Auth Token
#define TWILIO_FROM_NUMBER "%2B18885550199"                  // Your Twilio Number
#define TWILIO_TO_NUMBER  "%2B91XXXXXXXXXX"                 // Your Mobile Number

// Hardware Configuration
#define GREEN_LED 2
#define RED_LED   15
#define BUZZER    4   

#define I2C_MASTER_SCL_IO    22
#define I2C_MASTER_SDA_IO    21
#define I2C_MASTER_NUM       I2C_NUM_0
#define I2C_MASTER_FREQ_HZ   100000
#define LCD_ADDR             0x27

// Keypad Configuration
const gpio_num_t ROW_PINS[4] = {GPIO_NUM_12, GPIO_NUM_14, GPIO_NUM_27, GPIO_NUM_26};
const gpio_num_t COL_PINS[4] = {GPIO_NUM_25, GPIO_NUM_33, GPIO_NUM_32, GPIO_NUM_23};

const char KEYPAD_MAP[4][4] = {
    {'1', '2', '3', 'A'},
    {'4', '5', '6', 'B'},
    {'7', '8', '9', 'C'},
    {'*', '0', '#', 'D'}
};

QueueHandle_t keypad_queue = NULL;

// Global Security Variables
char current_pin_hash[65] = ""; 
char current_otp[5] = "";
uint8_t failed_attempts = 0;
const uint8_t MAX_FAILED_ATTEMPTS = 3;

// --- SHA-256 Hashing Engine ---
void hash_pin(const char* pin, char* output_hash_str) {
    unsigned char sha_output[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0); 
    mbedtls_sha256_update(&ctx, (const unsigned char*)pin, strlen(pin));
    mbedtls_sha256_finish(&ctx, sha_output);
    mbedtls_sha256_free(&ctx);

    for (int i = 0; i < 32; i++) {
        sprintf(output_hash_str + (i * 2), "%02x", sha_output[i]);
    }
    output_hash_str[64] = '\0';
}

// --- NVS Flash Operations ---
void save_pin_to_nvs(const char* raw_pin) {
    char hashed[65];
    hash_pin(raw_pin, hashed);

    nvs_handle_t nvs_h;
    if (nvs_open("storage", NVS_READWRITE, &nvs_h) == ESP_OK) {
        nvs_set_str(nvs_h, "pin_hash", hashed);
        nvs_commit(nvs_h);
        nvs_close(nvs_h);
        strcpy(current_pin_hash, hashed);
        printf("[NVS SUCCESS] PIN permanently saved to Flash Memory!\n");
    }
}

void load_pin_from_nvs(void) {
    nvs_handle_t nvs_h;
    size_t required_size = sizeof(current_pin_hash);
    if (nvs_open("storage", NVS_READWRITE, &nvs_h) == ESP_OK) {
        if (nvs_get_str(nvs_h, "pin_hash", current_pin_hash, &required_size) != ESP_OK || strlen(current_pin_hash) != 64) {
            printf("[NVS] Initializing default PIN '1234'...\n");
            save_pin_to_nvs("1234");
        } else {
            printf("[NVS SUCCESS] Loaded existing PIN Hash from Flash: %s\n", current_pin_hash);
        }
        nvs_close(nvs_h);
    }
}

// --- Low-Level LCD Driver ---
void i2c_master_init(void) {
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
    };
    i2c_param_config(I2C_MASTER_NUM, &conf);
    i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0);
}

void lcd_send_cmd(char cmd) {
    char data_u = (cmd & 0xf0), data_l = ((cmd << 4) & 0xf0);
    uint8_t data_t[4] = {data_u | 0x0C, data_u | 0x08, data_l | 0x0C, data_l | 0x08};
    i2c_master_write_to_device(I2C_MASTER_NUM, LCD_ADDR, data_t, 4, 100 / portTICK_PERIOD_MS);
}

void lcd_send_data(char data) {
    char data_u = (data & 0xf0), data_l = ((data << 4) & 0xf0);
    uint8_t data_t[4] = {data_u | 0x0D, data_u | 0x09, data_l | 0x0D, data_l | 0x09};
    i2c_master_write_to_device(I2C_MASTER_NUM, LCD_ADDR, data_t, 4, 100 / portTICK_PERIOD_MS);
}

void lcd_init(void) {
    vTaskDelay(pdMS_TO_TICKS(50));
    lcd_send_cmd(0x30); vTaskDelay(pdMS_TO_TICKS(5));
    lcd_send_cmd(0x30); vTaskDelay(pdMS_TO_TICKS(1));
    lcd_send_cmd(0x32); vTaskDelay(pdMS_TO_TICKS(10));
    lcd_send_cmd(0x28); lcd_send_cmd(0x0C); lcd_send_cmd(0x01);
    vTaskDelay(pdMS_TO_TICKS(5));
}

void lcd_clear(void) { lcd_send_cmd(0x01); vTaskDelay(pdMS_TO_TICKS(2)); }
void lcd_set_cursor(int row, int col) { lcd_send_cmd((row == 0) ? 0x80 + col : 0xC0 + col); }
void lcd_put_string(const char *str) { while (*str) lcd_send_data(*str++); }

void play_tone(uint32_t frequency_hz, uint32_t duration_ms) {
    if (frequency_hz == 0) { vTaskDelay(pdMS_TO_TICKS(duration_ms)); return; }
    uint32_t delay_us = 1000000 / (2 * frequency_hz);
    uint32_t total_cycles = (duration_ms * 1000) / (delay_us * 2);
    for (uint32_t i = 0; i < total_cycles; i++) {
        gpio_set_level(BUZZER, 1); esp_rom_delay_us(delay_us);
        gpio_set_level(BUZZER, 0); esp_rom_delay_us(delay_us);
    }
}

void setup_gpio(void) {
    gpio_config_t out_conf = {
        .pin_bit_mask = (1ULL << GREEN_LED) | (1ULL << RED_LED) | (1ULL << BUZZER),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out_conf);

    for (int i = 0; i < 4; i++) {
        gpio_set_direction(ROW_PINS[i], GPIO_MODE_OUTPUT);
        gpio_set_level(ROW_PINS[i], 1);
        gpio_set_direction(COL_PINS[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(COL_PINS[i], GPIO_PULLUP_ONLY);
    }
}

void wifi_init_wokwi(void) {
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = "Wokwi-GUEST",
            .password = "",
        },
    };

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();
    esp_wifi_connect();
    
    printf("[WIFI] Connecting to Wokwi-GUEST virtual network...\n");
    vTaskDelay(pdMS_TO_TICKS(3000));
}

void send_twilio_sms(const char* otp_code) {
    char url[256];
    char post_data[256];

    snprintf(url, sizeof(url), 
             "https://api.twilio.com/2010-04-01/Accounts/%s/Messages.json", 
             TWILIO_ACCOUNT_SID);

    snprintf(post_data, sizeof(post_data),
             "From=%s&To=%s&Body=SECURITY+ALERT:+Your+Keypad+Lock+OTP+is:+%s",
             TWILIO_FROM_NUMBER, TWILIO_TO_NUMBER, otp_code);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .username = TWILIO_ACCOUNT_SID,
        .password = TWILIO_AUTH_TOKEN,
        .auth_type = HTTP_AUTH_TYPE_BASIC,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
    esp_http_client_set_post_field(client, post_data, strlen(post_data));

    printf("[TWILIO] Contacting Twilio API to dispatch SMS...\n");

    esp_err_t err = esp_http_client_perform(client);

    if (err == ESP_OK) {
        int status_code = esp_http_client_get_status_code(client);
        if (status_code == 201 || status_code == 200) {
            printf("[TWILIO SUCCESS] SMS dispatched to phone! HTTP Status: %d\n", status_code);
        } else {
            printf("[TWILIO ERROR] Request failed with HTTP Status: %d\n", status_code);
        }
    } else {
        printf("[TWILIO ERROR] Network request failed: %s\n", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
}

void generate_and_send_otp(void) {
    uint32_t random_num = esp_random() % 9000 + 1000;
    sprintf(current_otp, "%lu", random_num);

    printf("\n============================================\n");
    printf("  [SECURITY ALERT] OTP GENERATED: %s\n", current_otp);
    printf("============================================\n\n");

    send_twilio_sms(current_otp);
}

// --- Keypad Scan Task ---
void Task_KeypadScan(void *pvParameters) {
    char last_key = '\0';
    while (1) {
        char key = '\0';
        for (int r = 0; r < 4; r++) {
            gpio_set_level(ROW_PINS[r], 0);
            for (int c = 0; c < 4; c++) {
                if (gpio_get_level(COL_PINS[c]) == 0) {
                    key = KEYPAD_MAP[r][c];
                    break;
                }
            }
            gpio_set_level(ROW_PINS[r], 1);
            if (key != '\0') break;
        }

        if (key != '\0' && last_key == '\0') {
            xQueueSend(keypad_queue, &key, portMAX_DELAY);
            last_key = key;
        } else if (key == '\0') {
            last_key = '\0';
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// --- Security Engine Task ---
void Task_SecurityEngine(void *pvParameters) {
    char rx_key;
    char buffer[5] = "";
    uint8_t buf_idx = 0;

    bool is_locked_out = false;
    bool is_awaiting_otp = false;
    bool is_changing_pin = false;
    uint8_t hash_press_count = 0;

    lcd_clear();
    lcd_set_cursor(0, 0); 
    lcd_put_string("ENTER PIN:");

    while (1) {
        // =========================================================
        // MODE 1: SECURITY ALARM LOCKOUT (3 Wrong PIN Attempts)
        // Sounds alarm continuously until '##' is pressed on keypad
        // =========================================================
        if (is_locked_out) {
            lcd_clear();
            lcd_set_cursor(0, 0); lcd_put_string("SYSTEM LOCKED!");
            lcd_set_cursor(1, 0); lcd_put_string("PRESS ## CLEAR");

            while (is_locked_out) {
                // Flash Red LED and play continuous alarm tone
                gpio_set_level(RED_LED, 1);
                play_tone(900, 100);
                gpio_set_level(RED_LED, 0);

                for (int i = 0; i < 5; i++) {
                    if (xQueueReceive(keypad_queue, &rx_key, pdMS_TO_TICKS(50)) == pdTRUE) {
                        if (rx_key == '#') {
                            hash_press_count++;
                            printf("[ALARM] '#' pressed (%d/2)\n", hash_press_count);

                            if (hash_press_count >= 2) {
                                // Alarm Disarmed!
                                is_locked_out = false;
                                failed_attempts = 0;
                                hash_press_count = 0;
                                buf_idx = 0; buffer[0] = '\0';

                                lcd_clear();
                                lcd_set_cursor(0, 0); lcd_put_string("ALARM CLEARED!");
                                play_tone(523, 100); vTaskDelay(pdMS_TO_TICKS(50)); play_tone(784, 150);
                                vTaskDelay(pdMS_TO_TICKS(1500));
                                break;
                            }
                        } else {
                            hash_press_count = 0;
                        }
                    }
                }
            }

            buf_idx = 0; buffer[0] = '\0';
            lcd_clear();
            lcd_set_cursor(0, 0); lcd_put_string("ENTER PIN:");
        }

        // =========================================================
        // MODE 2: OTP VERIFICATION MODE (Triggered after '##*')
        // =========================================================
        else if (is_awaiting_otp) {
            if (xQueueReceive(keypad_queue, &rx_key, portMAX_DELAY) == pdTRUE) {
                play_tone(3000, 20);

                if (buf_idx < 4) {
                    buffer[buf_idx++] = rx_key;
                    buffer[buf_idx] = '\0';

                    lcd_set_cursor(1, 0);
                    for (int k = 0; k < buf_idx; k++) lcd_put_string("*");
                }

                if (buf_idx == 4) {
                    if (strcmp(buffer, current_otp) == 0) {
                        is_awaiting_otp = false;
                        is_changing_pin = true; // Proceed to set new PIN

                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("OTP VERIFIED!");
                        play_tone(523, 100); vTaskDelay(pdMS_TO_TICKS(50)); play_tone(784, 150);
                        vTaskDelay(pdMS_TO_TICKS(1500));

                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("SET NEW PIN:");
                    } else {
                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("INVALID OTP!");
                        play_tone(150, 400);
                        vTaskDelay(pdMS_TO_TICKS(1500));

                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("ENTER OTP:");
                    }
                    buf_idx = 0; buffer[0] = '\0';
                }
            }
        }

        // =========================================================
        // MODE 3: NORMAL PIN ENTRY & PIN CHANGE SELECTION
        // =========================================================
        else if (xQueueReceive(keypad_queue, &rx_key, portMAX_DELAY) == pdTRUE) {
            play_tone(3000, 20);

            // Press '*' to clear current key buffer
            if (rx_key == '*' && buf_idx == 0) {
                buf_idx = 0; buffer[0] = '\0';
                lcd_clear();
                lcd_set_cursor(0, 0); 
                lcd_put_string(is_changing_pin ? "SET NEW PIN:" : "ENTER PIN:");
                continue;
            }

            if (buf_idx < 4) {
                buffer[buf_idx++] = rx_key;
                buffer[buf_idx] = '\0';

                lcd_set_cursor(1, 0);
                for (int i = 0; i < buf_idx; i++) lcd_put_string("*");
            }

            // --- TRIGGER PIN CHANGE: '##*' Pressed ---
            if (strcmp(buffer, "##*") == 0) {
                buf_idx = 0; buffer[0] = '\0';
                is_awaiting_otp = true; // Lock system until OTP verified

                lcd_clear();
                lcd_set_cursor(0, 0); lcd_put_string("SENDING OTP...");
                
                generate_and_send_otp(); // Dispatch Twilio SMS

                lcd_clear();
                lcd_set_cursor(0, 0); lcd_put_string("ENTER OTP:");
                continue;
            }

            if (buf_idx == 4) {
                // --- SUB-MODE A: NEW PIN SETUP (After OTP Verified) ---
                if (is_changing_pin) {
                    save_pin_to_nvs(buffer); // Write new hash to NVS Flash
                    is_changing_pin = false;

                    lcd_clear();
                    lcd_set_cursor(0, 0); lcd_put_string("PIN CHANGED!");
                    lcd_set_cursor(1, 0); lcd_put_string("SAVED TO FLASH");
                    play_tone(523, 100); vTaskDelay(pdMS_TO_TICKS(50)); play_tone(784, 150);
                    vTaskDelay(pdMS_TO_TICKS(1500));
                } 
                // --- SUB-MODE B: STANDARD PIN ENTRY ---
                else {
                    char entered_hash[65];
                    hash_pin(buffer, entered_hash);

                    if (strcmp(entered_hash, current_pin_hash) == 0) {
                        gpio_set_level(GREEN_LED, 1);
                        failed_attempts = 0;

                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("ACCESS GRANTED!");
                        play_tone(523, 100); vTaskDelay(pdMS_TO_TICKS(50)); play_tone(784, 150);
                        vTaskDelay(pdMS_TO_TICKS(2000));
                        gpio_set_level(GREEN_LED, 0);
                    } else {
                        failed_attempts++;
                        gpio_set_level(RED_LED, 1);

                        lcd_clear();
                        lcd_set_cursor(0, 0); lcd_put_string("ACCESS DENIED!");
                        char attempt_str[16];
                        sprintf(attempt_str, "ATTEMPTS: %d/%d", failed_attempts, MAX_FAILED_ATTEMPTS);
                        lcd_set_cursor(1, 0); lcd_put_string(attempt_str);

                        play_tone(150, 300);
                        vTaskDelay(pdMS_TO_TICKS(1500));
                        gpio_set_level(RED_LED, 0);

                        if (failed_attempts >= MAX_FAILED_ATTEMPTS) {
                            is_locked_out = true; // Activate Alarm Lockout Mode
                        }
                    }
                }

                buf_idx = 0; buffer[0] = '\0';
                lcd_clear();
                lcd_set_cursor(0, 0); lcd_put_string("ENTER PIN:");
            }
        }
    }
}

void app_main(void) {
    // 1. Initialize Non-Volatile Storage (NVS)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // 2. Initialize Hardware & Load Stored PIN Hash from Flash
    setup_gpio();
    i2c_master_init();
    lcd_init();
    load_pin_from_nvs();

    // 3. Connect Wi-Fi (for Twilio SMS API calls)
    wifi_init_wokwi();

    // 4. Create FreeRTOS Queue & Tasks
    keypad_queue = xQueueCreate(10, sizeof(char));

    xTaskCreate(Task_KeypadScan, "Keypad_Scan_Task", 2048, NULL, 2, NULL);
    xTaskCreate(Task_SecurityEngine, "Security_Engine_Task", 8192, NULL, 5, NULL);
}