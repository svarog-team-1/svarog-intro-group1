#include <Arduino.h>
#include <Wire.h>

// ==========================================
// SINGLE SOURCE OF TRUTH - PIN DEFINITIONS
// ==========================================
// MPU6050 (I2C1 - Hardware Pair: PB8 SCL / PB9 SDA)
#define MPU_SCL_PIN   PB8
#define MPU_SDA_PIN   PB9

// Driver 1 - SimpleFOC (TIM2 PWM + Enable)
#define DRV1_IN1_PIN  PA0
#define DRV1_IN2_PIN  PA1
#define DRV1_IN3_PIN  PA2
#define DRV1_EN_PIN   PB1

// Magnetic Encoder 1 (I2C3 - Hardware Pair: PA8 SCL / PB4 SDA)
#define ENC1_SCL_PIN  PA8
#define ENC1_SDA_PIN  PB4

// ESP32-C3 Super Mini UART (USART1)
#define ESP_RX_PIN    PA10 // Connected to ESP32 TX (GPIO 21)
#define ESP_TX_PIN    PA9  // Connected to ESP32 RX (GPIO 20)

// ==========================================
// PERIPHERALS & GLOBALS
// ==========================================
// STM32 TwoWire takes (SDA, SCL)
TwoWire WireMPU(MPU_SDA_PIN, MPU_SCL_PIN);

const uint8_t MPU6050_ADDR    = 0x68;
const uint8_t PWR_MGMT_1_REG  = 0x6B;
const uint8_t GYRO_CONFIG_REG = 0x1B;
const uint8_t GYRO_XOUT_H_REG = 0x43;

float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
unsigned long last_time = 0;
unsigned long last_tx_time = 0;
const unsigned long TX_INTERVAL_MS = 50; // 20 Hz telemetry

void setup() {
    // Keep Driver 1 safely disabled
    pinMode(DRV1_EN_PIN, OUTPUT);
    digitalWrite(DRV1_EN_PIN, LOW);

    // Configure built-in Serial1 on PA10 (RX) and PA9 (TX) to avoid linker conflicts
    Serial1.setRx(ESP_RX_PIN);
    Serial1.setTx(ESP_TX_PIN);
    Serial1.begin(9600);

    // Seed random generator for dummy UART values
    randomSeed(12345);

    // Initialize I2C1 on PB9 (SDA) & PB8 (SCL)
    WireMPU.begin();
    WireMPU.setClock(400000);

    // Wake up MPU6050
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(PWR_MGMT_1_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    // Set Gyro full-scale range to ±250 °/s
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_CONFIG_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    last_time = millis();
    last_tx_time = millis();
}

void loop() {
    // Still read the MPU6050 in the background so I2C timing stays realistic
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_XOUT_H_REG);
    if (WireMPU.endTransmission(false) == 0) {
        WireMPU.requestFrom(MPU6050_ADDR, (uint8_t)6, (uint8_t)true);
        if (WireMPU.available() == 6) {
            int16_t gx_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gy_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gz_raw = (WireMPU.read() << 8) | WireMPU.read();

            unsigned long now = millis();
            float dt = (now - last_time) / 1000.0f;
            last_time = now;

            roll  += (gx_raw / 131.0f) * dt;
            pitch += (gy_raw / 131.0f) * dt;
            yaw   += (gz_raw / 131.0f) * dt;
        }
    }

    // Send RANDOM values instead of live MPU values over UART to ESP32
    unsigned long now = millis();
    if (now - last_tx_time >= TX_INTERVAL_MS) {
        last_tx_time = now;

        float fake_pitch = random(-18000, 18001) / 100.0f;
        float fake_yaw   = random(-18000, 18001) / 100.0f;
        float fake_roll  = random(-18000, 18001) / 100.0f;

        char tx_buffer[64];
        snprintf(tx_buffer, sizeof(tx_buffer), "%.2f,%.2f,%.2f\n", fake_pitch, fake_yaw, fake_roll);
        Serial1.print(tx_buffer);
    }
}
