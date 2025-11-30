#include "mpu9250.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mpu9250";

// MPU-9250/MPU6886 I2C address (AD0 pin low)
#define MPU_ADDR                0x68

// WHO_AM_I values for different chips
#define WHO_AM_I_MPU9250        0x71
#define WHO_AM_I_MPU6886        0x19

// MPU-9250 Register addresses
#define REG_PWR_MGMT_1          0x6B
#define REG_PWR_MGMT_2          0x6C
#define REG_ACCEL_CONFIG        0x1C
#define REG_ACCEL_CONFIG2       0x1D
#define REG_INT_PIN_CFG         0x37
#define REG_INT_ENABLE          0x38
#define REG_INT_STATUS          0x3A
#define REG_ACCEL_XOUT_H        0x3B
#define REG_MOT_DETECT_CTRL     0x69
#define REG_WOM_THR             0x1F
#define REG_LP_ACCEL_ODR        0x1E
#define REG_ACCEL_INTEL_CTRL    0x69
#define REG_WHO_AM_I            0x75

// Configuration values
#define PWR_MGMT_1_RESET        0x80
#define PWR_MGMT_1_CLKSEL_AUTO  0x01
#define PWR_MGMT_1_CYCLE        0x20
#define PWR_MGMT_2_DISABLE_GYRO 0x07  // Disable all gyro axes
#define INT_PIN_CFG_LATCH       0x20  // Latch interrupt until cleared
#define INT_PIN_CFG_OPEN_DRAIN  0x40  // Open drain output
#define INT_PIN_CFG_ACTIVE_LOW  0x80  // Active low
#define INT_ENABLE_WOM          0x40  // Wake-on-Motion interrupt enable
#define ACCEL_INTEL_EN          0x80  // Enable accel intelligence
#define ACCEL_INTEL_MODE        0x40  // Compare current sample with previous

// I2C configuration
#define I2C_MASTER_FREQ_HZ      400000
#define I2C_TIMEOUT_MS          1000

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_mpu_dev = NULL;
static bool s_initialized = false;
static uint8_t s_chip_id = 0;  // Detected chip (WHO_AM_I value)

// Bit-bang I2C delay (very slow for reliability - ~5kHz)
// Needed because SCL is fighting against MPU's INT pin push-pull output
#define BB_DELAY_US 100

// Bit-bang I2C helper functions
// These use push-pull output for SCL to override MPU's INT pin
static void bb_scl_high(void) {
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
    esp_rom_delay_us(BB_DELAY_US);
}

static void bb_scl_low(void) {
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 0);
    esp_rom_delay_us(BB_DELAY_US);
}

static void bb_sda_high(void) {
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);
}

static void bb_sda_low(void) {
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 0);
}

static int bb_sda_read(void) {
    return gpio_get_level(CONFIG_I2C_SDA_GPIO);
}

static void bb_start(void) {
    // Ensure bus is idle first (both lines high)
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
    esp_rom_delay_us(BB_DELAY_US * 2);  // Give time to settle

    // START condition: SDA goes low while SCL is high
    bb_sda_low();
    esp_rom_delay_us(BB_DELAY_US);
    bb_scl_low();
    esp_rom_delay_us(BB_DELAY_US);
}

static void bb_stop(void) {
    bb_sda_low();
    bb_scl_high();
    bb_sda_high();
    esp_rom_delay_us(BB_DELAY_US);
}

// Returns true if ACK received
static bool bb_write_byte(uint8_t data) {
    for (int i = 7; i >= 0; i--) {
        if (data & (1 << i)) {
            bb_sda_high();
        } else {
            bb_sda_low();
        }
        esp_rom_delay_us(BB_DELAY_US);  // Setup time before clock
        bb_scl_high();
        bb_scl_low();
    }
    // Read ACK - release SDA and let slave pull it low
    bb_sda_high();
    esp_rom_delay_us(BB_DELAY_US);
    bb_scl_high();
    esp_rom_delay_us(BB_DELAY_US);  // Give slave time to respond
    int ack = bb_sda_read();
    bb_scl_low();
    return (ack == 0);  // ACK is active low
}

// Read a byte with bit-bang (MSB first)
static uint8_t bb_read_byte(bool send_ack) {
    uint8_t data = 0;
    bb_sda_high();  // Release SDA for slave to drive

    for (int i = 7; i >= 0; i--) {
        bb_scl_high();
        if (bb_sda_read()) {
            data |= (1 << i);
        }
        bb_scl_low();
    }

    // Send ACK (low) or NACK (high)
    if (send_ack) {
        bb_sda_low();
    } else {
        bb_sda_high();
    }
    bb_scl_high();
    bb_scl_low();
    bb_sda_high();  // Release SDA

    return data;
}

// Bit-bang read from MPU register at specific address
static bool bb_read_reg_addr(uint8_t addr, uint8_t reg, uint8_t *data) {
    // Check SDA before start
    int sda_before = gpio_get_level(CONFIG_I2C_SDA_GPIO);
    int scl_before = gpio_get_level(CONFIG_I2C_SCL_GPIO);

    bb_start();

    // Check SDA after start
    int sda_after_start = gpio_get_level(CONFIG_I2C_SDA_GPIO);

    // Write address with write bit to set register pointer
    uint8_t addr_byte = (addr << 1) | 0;
    if (!bb_write_byte(addr_byte)) {
        ESP_LOGI(TAG, "BB: NACK at addr 0x%02X (SDA before=%d, after_start=%d, scl=%d)",
                 addr, sda_before, sda_after_start, scl_before);
        bb_stop();
        return false;
    }

    // Write register address
    if (!bb_write_byte(reg)) {
        bb_stop();
        return false;
    }

    // Repeated start
    bb_start();

    // Write address with read bit
    if (!bb_write_byte((addr << 1) | 1)) {
        bb_stop();
        return false;
    }

    // Read data byte
    *data = bb_read_byte(false);  // NACK for last byte
    bb_stop();
    return true;
}

// Bit-bang write to MPU register at specific address
static bool bb_write_reg_addr(uint8_t addr, uint8_t reg, uint8_t data) {
    bb_start();

    // Write address with write bit (7-bit address + 0 for write)
    uint8_t addr_byte = (addr << 1) | 0;
    bool ack = bb_write_byte(addr_byte);
    if (!ack) {
        bb_stop();
        return false;
    }

    // Write register
    ack = bb_write_byte(reg);
    if (!ack) {
        bb_stop();
        return false;
    }

    // Write data
    ack = bb_write_byte(data);
    if (!ack) {
        bb_stop();
        return false;
    }

    bb_stop();
    return true;
}

// Bit-bang write to MPU register
// Uses push-pull SCL to override MPU's INT pin holding SCL low
// Tries both possible I2C addresses
static bool bb_write_reg(uint8_t reg, uint8_t data) {
    // Configure GPIOs for bit-bang
    gpio_config_t sda_conf = {
        .pin_bit_mask = (1ULL << CONFIG_I2C_SDA_GPIO),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&sda_conf);

    gpio_config_t scl_conf = {
        .pin_bit_mask = (1ULL << CONFIG_I2C_SCL_GPIO),
        .mode = GPIO_MODE_INPUT_OUTPUT,  // Push-pull!
    };
    gpio_config(&scl_conf);
    gpio_set_drive_capability(CONFIG_I2C_SCL_GPIO, GPIO_DRIVE_CAP_3);

    // Force both lines high with much longer settle time
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
    esp_rom_delay_us(1000);  // 1ms settle

    // Check actual levels after forcing high
    int sda_check = gpio_get_level(CONFIG_I2C_SDA_GPIO);
    int scl_check = gpio_get_level(CONFIG_I2C_SCL_GPIO);
    ESP_LOGI(TAG, "BB: After force high - SDA=%d, SCL=%d", sda_check, scl_check);

    // Clock 16 times slowly to wake up/reset any stuck I2C slave
    for (int i = 0; i < 16; i++) {
        gpio_set_level(CONFIG_I2C_SCL_GPIO, 0);
        esp_rom_delay_us(200);
        gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
        esp_rom_delay_us(200);
    }

    // Check SDA/SCL state before starting
    int sda = gpio_get_level(CONFIG_I2C_SDA_GPIO);
    int scl = gpio_get_level(CONFIG_I2C_SCL_GPIO);
    ESP_LOGI(TAG, "BB: After wake clocks - SDA=%d, SCL=%d", sda, scl);

    // Generate STOP condition to reset bus state
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 0);
    esp_rom_delay_us(20);
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
    esp_rom_delay_us(20);
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);
    esp_rom_delay_us(50);

    // First, try to read WHO_AM_I to see if the MPU responds at all
    uint8_t who_am_i = 0;
    ESP_LOGI(TAG, "BB: Scanning for MPU...");

    if (bb_read_reg_addr(0x68, REG_WHO_AM_I, &who_am_i)) {
        ESP_LOGI(TAG, "BB: Found MPU at 0x68, WHO_AM_I=0x%02X", who_am_i);
        // Now write the register
        if (bb_write_reg_addr(0x68, reg, data)) {
            ESP_LOGI(TAG, "BB: Write success at 0x68");
            return true;
        }
    }

    esp_rom_delay_us(100);

    if (bb_read_reg_addr(0x69, REG_WHO_AM_I, &who_am_i)) {
        ESP_LOGI(TAG, "BB: Found MPU at 0x69, WHO_AM_I=0x%02X", who_am_i);
        // Now write the register
        if (bb_write_reg_addr(0x69, reg, data)) {
            ESP_LOGI(TAG, "BB: Write success at 0x69");
            return true;
        }
    }

    ESP_LOGW(TAG, "BB: MPU not responding to I2C");
    return false;
}

static esp_err_t mpu9250_write_reg(uint8_t reg, uint8_t data)
{
    uint8_t buf[2] = {reg, data};
    return i2c_master_transmit(s_mpu_dev, buf, 2, I2C_TIMEOUT_MS);
}

static esp_err_t mpu9250_read_reg(uint8_t reg, uint8_t *data)
{
    return i2c_master_transmit_receive(s_mpu_dev, &reg, 1, data, 1, I2C_TIMEOUT_MS);
}

static esp_err_t mpu9250_read_regs(uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(s_mpu_dev, &reg, 1, data, len, I2C_TIMEOUT_MS);
}

// Configure MPU's INT pin to open-drain mode using bit-bang I2C
// This is necessary because MPU's INT pin (connected to SCL) defaults to push-pull,
// actively driving LOW when no interrupt, blocking normal I2C
static void i2c_bus_recovery(void)
{
    ESP_LOGI(TAG, "Attempting I2C bus recovery...");

    // First, check if SCL is being held low by external device
    gpio_config_t check_conf = {
        .pin_bit_mask = (1ULL << CONFIG_I2C_SCL_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    gpio_config(&check_conf);
    esp_rom_delay_us(100);  // Let pull-up take effect
    int scl_initial = gpio_get_level(CONFIG_I2C_SCL_GPIO);
    ESP_LOGI(TAG, "SCL initial state with pull-up: %d", scl_initial);

    if (scl_initial == 0) {
        // SCL is being held low - likely MPU's INT pin in push-pull mode
        // Use bit-bang I2C with push-pull SCL to reconfigure MPU's INT pin to open-drain
        ESP_LOGI(TAG, "Configuring MPU INT pin to open-drain via bit-bang I2C...");

        // Write to INT_PIN_CFG (0x37) with open-drain bit set (0x40)
        // This changes the MPU's INT pin from push-pull to open-drain
        bool ok = bb_write_reg(REG_INT_PIN_CFG, INT_PIN_CFG_OPEN_DRAIN);

        if (ok) {
            ESP_LOGI(TAG, "Bit-bang write to INT_PIN_CFG succeeded!");

            // Give the MPU time to release the line
            esp_rom_delay_us(100);

            // Check if SCL is now free
            gpio_config(&check_conf);
            esp_rom_delay_us(100);
            int scl_after = gpio_get_level(CONFIG_I2C_SCL_GPIO);
            ESP_LOGI(TAG, "SCL after INT_PIN_CFG write: %d", scl_after);
        } else {
            ESP_LOGW(TAG, "Bit-bang I2C failed - MPU may not be responding");
        }
    }

    // Standard bus recovery: 9 clock pulses with push-pull SCL
    gpio_config_t sda_conf = {
        .pin_bit_mask = (1ULL << CONFIG_I2C_SDA_GPIO),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&sda_conf);
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);

    gpio_config_t scl_conf = {
        .pin_bit_mask = (1ULL << CONFIG_I2C_SCL_GPIO),
        .mode = GPIO_MODE_INPUT_OUTPUT,  // Push-pull
    };
    gpio_config(&scl_conf);
    gpio_set_drive_capability(CONFIG_I2C_SCL_GPIO, GPIO_DRIVE_CAP_3);

    // 9 clock pulses
    for (int i = 0; i < 9; i++) {
        gpio_set_level(CONFIG_I2C_SCL_GPIO, 0);
        esp_rom_delay_us(10);
        gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
        esp_rom_delay_us(10);
    }

    // STOP condition
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 0);
    esp_rom_delay_us(10);
    gpio_set_level(CONFIG_I2C_SCL_GPIO, 1);
    esp_rom_delay_us(10);
    gpio_set_level(CONFIG_I2C_SDA_GPIO, 1);
    esp_rom_delay_us(10);

    // Check final bus state
    int sda = gpio_get_level(CONFIG_I2C_SDA_GPIO);
    int scl = gpio_get_level(CONFIG_I2C_SCL_GPIO);
    ESP_LOGI(TAG, "After recovery: SDA=%d, SCL=%d", sda, scl);

    // Reset GPIO config before I2C driver takes over
    gpio_reset_pin(CONFIG_I2C_SDA_GPIO);
    gpio_reset_pin(CONFIG_I2C_SCL_GPIO);
}

static esp_err_t i2c_init(void)
{
    if (s_i2c_bus != NULL) {
        return ESP_OK;  // Already initialized
    }

    // Try bus recovery first in case it's stuck
    i2c_bus_recovery();

    // Configure I2C bus
    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = CONFIG_I2C_SDA_GPIO,
        .scl_io_num = CONFIG_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create I2C bus: %s", esp_err_to_name(err));
        return err;
    }

    // Add MPU device (MPU-9250 or MPU6886)
    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = MPU_ADDR,
        .scl_speed_hz = I2C_MASTER_FREQ_HZ,
    };

    err = i2c_master_bus_add_device(s_i2c_bus, &dev_config, &s_mpu_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add MPU9250 device: %s", esp_err_to_name(err));
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
        return err;
    }

    return ESP_OK;
}

esp_err_t mpu9250_disable_wom(void)
{
    // Force a clean I2C reinit - deinit first if already initialized
    // GPIOs may be in a bad state after deep sleep
    if (s_i2c_bus != NULL) {
        if (s_mpu_dev != NULL) {
            i2c_master_bus_rm_device(s_mpu_dev);
            s_mpu_dev = NULL;
        }
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }

    // Release any RTC GPIO configuration first (persists after deep sleep)
    // Must disable hold before deinit, and ignore errors (GPIO may not be RTC)
    rtc_gpio_hold_dis(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_hold_dis(CONFIG_I2C_SCL_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SCL_GPIO);

    // Reset GPIO pins to default state before I2C init
    gpio_reset_pin(CONFIG_I2C_SDA_GPIO);
    gpio_reset_pin(CONFIG_I2C_SCL_GPIO);

    // Initialize I2C
    esp_err_t err = i2c_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init I2C for WoM disable: %s", esp_err_to_name(err));
        return err;
    }

    // Disable Wake-on-Motion interrupt
    err = mpu9250_write_reg(REG_INT_ENABLE, 0x00);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disable WoM interrupt: %s", esp_err_to_name(err));
        return err;
    }

    // Clear any pending interrupt by reading status
    uint8_t status;
    mpu9250_read_reg(REG_INT_STATUS, &status);

    // Wake up the MPU9250 (exit cycle mode)
    err = mpu9250_write_reg(REG_PWR_MGMT_1, PWR_MGMT_1_CLKSEL_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to wake MPU9250: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "WoM disabled, SCL released for I2C");
    return ESP_OK;
}

esp_err_t mpu9250_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    // Ensure I2C is initialized
    esp_err_t err = i2c_init();
    if (err != ESP_OK) {
        return err;
    }

    // Verify device identity
    uint8_t who_am_i;
    err = mpu9250_read_reg(REG_WHO_AM_I, &who_am_i);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read WHO_AM_I: %s", esp_err_to_name(err));
        return err;
    }

    // Store chip ID and log detection
    s_chip_id = who_am_i;
    if (who_am_i == WHO_AM_I_MPU9250) {
        ESP_LOGI(TAG, "MPU-9250 detected (WHO_AM_I: 0x%02X)", who_am_i);
    } else if (who_am_i == WHO_AM_I_MPU6886) {
        ESP_LOGI(TAG, "MPU6886 detected (WHO_AM_I: 0x%02X)", who_am_i);
    } else {
        ESP_LOGW(TAG, "Unknown IMU (WHO_AM_I: 0x%02X), trying anyway", who_am_i);
    }

    // Reset device
    err = mpu9250_write_reg(REG_PWR_MGMT_1, PWR_MGMT_1_RESET);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    // Wake up with auto clock select
    err = mpu9250_write_reg(REG_PWR_MGMT_1, PWR_MGMT_1_CLKSEL_AUTO);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    // Disable gyroscope to save power (only need accelerometer)
    err = mpu9250_write_reg(REG_PWR_MGMT_2, PWR_MGMT_2_DISABLE_GYRO);
    if (err != ESP_OK) {
        return err;
    }

    // Configure accelerometer: +/- 2g range
    err = mpu9250_write_reg(REG_ACCEL_CONFIG, 0x00);
    if (err != ESP_OK) {
        return err;
    }

    // Set accelerometer low-pass filter
    err = mpu9250_write_reg(REG_ACCEL_CONFIG2, 0x01);  // 184Hz bandwidth
    if (err != ESP_OK) {
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "MPU-9250 initialized");
    return ESP_OK;
}

esp_err_t mpu9250_enable_wom(uint16_t threshold_mg)
{
    esp_err_t err;

    // Force a clean I2C reinit - deinit first if already initialized
    // This is necessary because other components (camera, wifi) may have
    // affected GPIO state, causing I2C operations to fail
    if (s_i2c_bus != NULL) {
        if (s_mpu_dev != NULL) {
            i2c_master_bus_rm_device(s_mpu_dev);
            s_mpu_dev = NULL;
        }
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }

    // Release any RTC GPIO configuration first (persists after deep sleep)
    // Must disable hold before deinit, and ignore errors (GPIO may not be RTC)
    ESP_LOGI(TAG, "Releasing RTC GPIO configuration for I2C pins...");
    rtc_gpio_hold_dis(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_hold_dis(CONFIG_I2C_SCL_GPIO);

    // Deinit RTC GPIO - this should switch back to digital GPIO mode
    rtc_gpio_deinit(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SCL_GPIO);

    // Give hardware time to settle after RTC release
    vTaskDelay(pdMS_TO_TICKS(10));

    // Reset GPIO pins to default state before I2C init
    gpio_reset_pin(CONFIG_I2C_SDA_GPIO);
    gpio_reset_pin(CONFIG_I2C_SCL_GPIO);

    // Configure as inputs with pullups (I2C idle state) before driver takes over
    gpio_set_direction(CONFIG_I2C_SDA_GPIO, GPIO_MODE_INPUT);
    gpio_set_direction(CONFIG_I2C_SCL_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(CONFIG_I2C_SDA_GPIO, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(CONFIG_I2C_SCL_GPIO, GPIO_PULLUP_ONLY);

    // Another small delay for GPIO to settle
    vTaskDelay(pdMS_TO_TICKS(10));

    ESP_LOGI(TAG, "GPIO release complete, initializing I2C...");

    err = i2c_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init I2C for WoM enable: %s", esp_err_to_name(err));
        return err;
    }

    // Verify I2C is actually working by reading WHO_AM_I
    // This catches cases where i2c_init() succeeds but GPIOs are still locked
    uint8_t who_am_i;
    err = mpu9250_read_reg(REG_WHO_AM_I, &who_am_i);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C verification failed - cannot read WHO_AM_I: %s", esp_err_to_name(err));
        return err;
    }

    // Store chip ID if not already known
    if (s_chip_id == 0) {
        s_chip_id = who_am_i;
        if (who_am_i == WHO_AM_I_MPU6886) {
            ESP_LOGI(TAG, "MPU6886 detected for WoM");
        } else if (who_am_i == WHO_AM_I_MPU9250) {
            ESP_LOGI(TAG, "MPU-9250 detected for WoM");
        } else {
            ESP_LOGI(TAG, "IMU detected (WHO_AM_I: 0x%02X)", who_am_i);
        }
    }

    // Convert threshold from mg to register value
    // WOM threshold register: LSB = 4mg for +/-2g range
    uint16_t wom_thr_16 = threshold_mg / 4;
    if (wom_thr_16 < 1) wom_thr_16 = 1;
    if (wom_thr_16 > 255) wom_thr_16 = 255;
    uint8_t wom_thr = (uint8_t)wom_thr_16;

    ESP_LOGI(TAG, "Enabling WoM with threshold: %d mg (reg: %d)", threshold_mg, wom_thr);

    // Configure interrupt pin: active low, open drain, latched
    // Active low + open drain means it will pull SCL low on motion
    uint8_t int_cfg = INT_PIN_CFG_ACTIVE_LOW | INT_PIN_CFG_OPEN_DRAIN | INT_PIN_CFG_LATCH;
    ESP_LOGI(TAG, "Writing INT_PIN_CFG = 0x%02X", int_cfg);
    err = mpu9250_write_reg(REG_INT_PIN_CFG, int_cfg);
    if (err != ESP_OK) {
        return err;
    }

    // Verify the write - clone chips may not support all bits
    uint8_t int_cfg_readback;
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG readback = 0x%02X", int_cfg_readback);
    if (int_cfg_readback != int_cfg) {
        ESP_LOGW(TAG, "INT_PIN_CFG mismatch! Wrote 0x%02X, got 0x%02X", int_cfg, int_cfg_readback);
        ESP_LOGW(TAG, "This chip (WHO_AM_I=0x%02X) may not support open-drain/active-low", s_chip_id);
        // Try writing just LATCH bit to see if that works
        mpu9250_write_reg(REG_INT_PIN_CFG, INT_PIN_CFG_LATCH);
        mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
        ESP_LOGI(TAG, "After writing just LATCH: INT_PIN_CFG = 0x%02X", int_cfg_readback);
    }

    // Set Wake-on-Motion threshold
    err = mpu9250_write_reg(REG_WOM_THR, wom_thr);
    if (err != ESP_OK) {
        return err;
    }
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after WOM_THR: 0x%02X", int_cfg_readback);

    // Enable accelerometer intelligence (motion detection)
    err = mpu9250_write_reg(REG_ACCEL_INTEL_CTRL, ACCEL_INTEL_EN | ACCEL_INTEL_MODE);
    if (err != ESP_OK) {
        return err;
    }
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after INTEL_CTRL: 0x%02X", int_cfg_readback);

    // Set low power accelerometer ODR (Output Data Rate)
    // 0x06 = 15.63 Hz (good balance of responsiveness and power)
    err = mpu9250_write_reg(REG_LP_ACCEL_ODR, 0x06);
    if (err != ESP_OK) {
        return err;
    }
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after LP_ODR: 0x%02X", int_cfg_readback);

    // Enable cycle mode for low power operation
    err = mpu9250_write_reg(REG_PWR_MGMT_1, PWR_MGMT_1_CLKSEL_AUTO | PWR_MGMT_1_CYCLE);
    if (err != ESP_OK) {
        return err;
    }
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after PWR_MGMT_1: 0x%02X", int_cfg_readback);

    // Clear any pending interrupt
    uint8_t status;
    mpu9250_read_reg(REG_INT_STATUS, &status);
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after INT_STATUS: 0x%02X", int_cfg_readback);

    // Enable Wake-on-Motion interrupt
    err = mpu9250_write_reg(REG_INT_ENABLE, INT_ENABLE_WOM);
    if (err != ESP_OK) {
        return err;
    }
    mpu9250_read_reg(REG_INT_PIN_CFG, &int_cfg_readback);
    ESP_LOGI(TAG, "INT_PIN_CFG after INT_ENABLE: 0x%02X", int_cfg_readback);

    // Diagnostic: Dump WoM register values (don't touch GPIO - it breaks I2C!)
    uint8_t reg_val;
    ESP_LOGI(TAG, "=== WoM Register Dump ===");
    mpu9250_read_reg(REG_INT_PIN_CFG, &reg_val);
    ESP_LOGI(TAG, "INT_PIN_CFG (0x37): 0x%02X (expect 0xE0: active-low, open-drain, latch)", reg_val);
    mpu9250_read_reg(REG_INT_ENABLE, &reg_val);
    ESP_LOGI(TAG, "INT_ENABLE (0x38): 0x%02X (expect 0x40: WoM enabled)", reg_val);
    mpu9250_read_reg(REG_WOM_THR, &reg_val);
    ESP_LOGI(TAG, "WOM_THR (0x1F): %d (threshold in 4mg units)", reg_val);
    mpu9250_read_reg(REG_ACCEL_INTEL_CTRL, &reg_val);
    ESP_LOGI(TAG, "ACCEL_INTEL_CTRL (0x69): 0x%02X (expect 0xC0: intel enabled)", reg_val);
    mpu9250_read_reg(REG_PWR_MGMT_1, &reg_val);
    ESP_LOGI(TAG, "PWR_MGMT_1 (0x6B): 0x%02X (expect 0x21: cycle + auto clock)", reg_val);
    mpu9250_read_reg(REG_INT_STATUS, &reg_val);
    ESP_LOGI(TAG, "INT_STATUS (0x3A): 0x%02X (current interrupt status)", reg_val);
    ESP_LOGI(TAG, "=========================");

    ESP_LOGI(TAG, "WoM enabled - MPU-9250 will pull SCL low on motion");
    return ESP_OK;
}

esp_err_t mpu9250_read_accel(int16_t *x, int16_t *y, int16_t *z)
{
    uint8_t data[6];
    esp_err_t err = mpu9250_read_regs(REG_ACCEL_XOUT_H, data, 6);
    if (err != ESP_OK) {
        return err;
    }

    // Data is big-endian, convert to host
    int16_t raw_x = (data[0] << 8) | data[1];
    int16_t raw_y = (data[2] << 8) | data[3];
    int16_t raw_z = (data[4] << 8) | data[5];

    // Convert to mg (for +/-2g range, sensitivity = 16384 LSB/g)
    // mg = raw * 1000 / 16384 = raw * 1000 >> 14 ≈ raw / 16
    *x = (raw_x * 1000) / 16384;
    *y = (raw_y * 1000) / 16384;
    *z = (raw_z * 1000) / 16384;

    return ESP_OK;
}

bool mpu9250_motion_detected(void)
{
    uint8_t status;
    if (mpu9250_read_reg(REG_INT_STATUS, &status) != ESP_OK) {
        return false;
    }
    return (status & 0x40) != 0;  // WOM interrupt flag
}

esp_err_t mpu9250_read_int_status(uint8_t *status)
{
    return mpu9250_read_reg(REG_INT_STATUS, status);
}

esp_err_t mpu9250_enable_wom_polling(uint16_t threshold_mg)
{
    esp_err_t err;

    // Force deinit any existing I2C bus first
    if (s_i2c_bus != NULL) {
        if (s_mpu_dev != NULL) {
            i2c_master_bus_rm_device(s_mpu_dev);
            s_mpu_dev = NULL;
        }
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }

    // Release any RTC/GPIO configuration from previous operations
    // This is critical after camera/wifi use or deep sleep
    rtc_gpio_hold_dis(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_hold_dis(CONFIG_I2C_SCL_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SCL_GPIO);
    gpio_reset_pin(CONFIG_I2C_SDA_GPIO);
    gpio_reset_pin(CONFIG_I2C_SCL_GPIO);

    // Initialize I2C
    err = i2c_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init I2C for WoM polling: %s", esp_err_to_name(err));
        return err;
    }

    // Verify I2C is working
    uint8_t who_am_i;
    err = mpu9250_read_reg(REG_WHO_AM_I, &who_am_i);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C verification failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "MPU detected for polling mode (WHO_AM_I: 0x%02X)", who_am_i);

    // Convert threshold from mg to register value (4mg per LSB)
    uint16_t wom_thr_16 = threshold_mg / 4;
    if (wom_thr_16 < 1) wom_thr_16 = 1;
    if (wom_thr_16 > 255) wom_thr_16 = 255;
    uint8_t wom_thr = (uint8_t)wom_thr_16;

    ESP_LOGI(TAG, "Enabling WoM polling mode, threshold: %d mg (reg: %d)",
             threshold_mg, wom_thr);

    // Configure interrupt pin: Just enable latch so flag stays set until read
    // DO NOT use open-drain or active-low - we only care about the INT_STATUS flag
    // Using 0x20 = LATCH_INT_EN only (bit 5)
    err = mpu9250_write_reg(REG_INT_PIN_CFG, INT_PIN_CFG_LATCH);
    if (err != ESP_OK) return err;

    // Set Wake-on-Motion threshold
    err = mpu9250_write_reg(REG_WOM_THR, wom_thr);
    if (err != ESP_OK) return err;

    // Enable accelerometer intelligence (motion detection)
    // ACCEL_INTEL_EN (bit 7) + ACCEL_INTEL_MODE (bit 6) = compare to previous
    err = mpu9250_write_reg(REG_ACCEL_INTEL_CTRL, ACCEL_INTEL_EN | ACCEL_INTEL_MODE);
    if (err != ESP_OK) return err;

    // Set low power accelerometer ODR
    // 0x06 = 15.63 Hz (64ms between samples) - good balance of responsiveness and power
    err = mpu9250_write_reg(REG_LP_ACCEL_ODR, 0x06);
    if (err != ESP_OK) return err;

    // Disable gyroscope to save power
    err = mpu9250_write_reg(REG_PWR_MGMT_2, PWR_MGMT_2_DISABLE_GYRO);
    if (err != ESP_OK) return err;

    // Enable cycle mode for low power operation
    err = mpu9250_write_reg(REG_PWR_MGMT_1, PWR_MGMT_1_CLKSEL_AUTO | PWR_MGMT_1_CYCLE);
    if (err != ESP_OK) return err;

    // Clear any pending interrupt by reading status
    uint8_t status;
    mpu9250_read_reg(REG_INT_STATUS, &status);

    // Enable Wake-on-Motion interrupt flag (sets bit in INT_STATUS on motion)
    err = mpu9250_write_reg(REG_INT_ENABLE, INT_ENABLE_WOM);
    if (err != ESP_OK) return err;

    ESP_LOGI(TAG, "WoM polling mode enabled - MPU will set WOM flag (0x40) on motion");
    return ESP_OK;
}

esp_err_t mpu9250_quick_motion_check(bool *motion_detected)
{
    esp_err_t err;
    *motion_detected = false;

    // Release any RTC GPIO configuration from previous deep sleep
    // This is critical - GPIOs may still be in RTC mode from previous EXT0 wake code
    rtc_gpio_hold_dis(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_hold_dis(CONFIG_I2C_SCL_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SDA_GPIO);
    rtc_gpio_deinit(CONFIG_I2C_SCL_GPIO);
    gpio_reset_pin(CONFIG_I2C_SDA_GPIO);
    gpio_reset_pin(CONFIG_I2C_SCL_GPIO);

    // Initialize I2C (minimal init, skip full MPU init)
    err = i2c_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Quick check: I2C init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Read interrupt status - this is all we need
    uint8_t status;
    err = mpu9250_read_reg(REG_INT_STATUS, &status);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Quick check: Failed to read INT_STATUS: %s", esp_err_to_name(err));
        mpu9250_deinit();
        return err;
    }

    // Check WOM interrupt bit (bit 6 = 0x40)
    *motion_detected = (status & 0x40) != 0;

    if (*motion_detected) {
        ESP_LOGI(TAG, "Motion detected! INT_STATUS=0x%02X", status);
    }

    // Deinitialize I2C to save power during sleep
    mpu9250_deinit();

    return ESP_OK;
}

void mpu9250_deinit(void)
{
    if (s_mpu_dev != NULL) {
        i2c_master_bus_rm_device(s_mpu_dev);
        s_mpu_dev = NULL;
    }
    if (s_i2c_bus != NULL) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }
    s_initialized = false;
    ESP_LOGI(TAG, "I2C deinitialized");
}
