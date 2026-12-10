#include <Arduino.h>
#include <Wire.h>

// ==========================================
// SINGLE SOURCE OF TRUTH - PIN DEFINITIONS
// ==========================================
// MPU6050 (I2C1)
#define MPU_SCL_PIN   PB6
#define MPU_SDA_PIN   PB7

// Driver 1 - SimpleFOC (TIM2 PWM + Enable)
#define DRV1_IN1_PIN  PA0
#define DRV1_IN2_PIN  PA1
#define DRV1_IN3_PIN  PA2
#define DRV1_EN_PIN   PB1

// Magnetic Encoder 1 (I2C3)
#define ENC1_SCL_PIN  PA8
#define ENC1_SDA_PIN  PB4

// ESP32-C3 Super Mini UART (USART1)
#define ESP_RX_PIN    PA10 // Connected to ESP32 TX (GPIO 21)
#define ESP_TX_PIN    PA9  // Connected to ESP32 RX (GPIO 20)

// ==========================================
// PERIPHERALS & GLOBALS
// ==========================================
// Note: STM32 TwoWire takes (SDA, SCL)
TwoWire WireMPU(MPU_SDA_PIN, MPU_SCL_PIN);

// Note: STM32 HardwareSerial takes (RX, TX)
HardwareSerial SerialESP(ESP_RX_PIN, ESP_TX_PIN);

const uint8_t MPU6050_ADDR    = 0x68;
const uint8_t PWR_MGMT_1_REG  = 0x6B;
const uint8_t GYRO_CONFIG_REG = 0x1B;
const uint8_t GYRO_XOUT_H_REG = 0x43;

float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
float gx_offset = 0.0f, gy_offset = 0.0f, gz_offset = 0.0f;

unsigned long last_time = 0;
unsigned long last_tx_time = 0;
const unsigned long TX_INTERVAL_MS = 20; // 50 Hz telemetry (safe for 9600 baud)

void calibrateGyro() {
    const int samples = 250;
    long gx_sum = 0, gy_sum = 0, gz_sum = 0;

    for (int i = 0; i < samples; i++) {
        WireMPU.beginTransmission(MPU6050_ADDR);
        WireMPU.write(GYRO_XOUT_H_REG);
        if (WireMPU.endTransmission(false) == 0) {
            WireMPU.requestFrom(MPU6050_ADDR, (uint8_t)6, (uint8_t)true);
            if (WireMPU.available() == 6) {
                gx_sum += (int16_t)((WireMPU.read() << 8) | WireMPU.read());
                gy_sum += (int16_t)((WireMPU.read() << 8) | WireMPU.read());
                gz_sum += (int16_t)((WireMPU.read() << 8) | WireMPU.read());
            }
        }
        delay(2);
    }

    gx_offset = (gx_sum / (float)samples) / 131.0f;
    gy_offset = (gy_sum / (float)samples) / 131.0f;
    gz_offset = (gz_sum / (float)samples) / 131.0f;
}

void setup() {
    // Keep Driver 1 safely disabled until SimpleFOC is initialized
    pinMode(DRV1_EN_PIN, OUTPUT);
    digitalWrite(DRV1_EN_PIN, LOW);

    // Initialize UART to ESP32-C3 (matches your current 9600 baud ESP32 sketch)
    SerialESP.begin(9600);

    // Initialize I2C1 on PB7 (SDA) & PB6 (SCL)
    WireMPU.begin();
    WireMPU.setClock(400000); // 400 kHz Fast Mode I2C

    // Wake up MPU6050
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(PWR_MGMT_1_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    // Set Gyro full-scale range to ±250 °/s (131.0 LSB/°/s)
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_CONFIG_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    delay(100);
    calibrateGyro(); // Keep IMU still for ~0.5s on boot

    last_time = millis();
    last_tx_time = millis();
}

void loop() {
    // Read 6 bytes starting at GYRO_XOUT_H (0x43)
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_XOUT_H_REG);
    if (WireMPU.endTransmission(false) == 0) {
        WireMPU.requestFrom(MPU6050_ADDR, (uint8_t)6, (uint8_t)true);

        if (WireMPU.available() == 6) {
            int16_t gx_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gy_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gz_raw = (WireMPU.read() << 8) | WireMPU.read();

            // Convert to deg/s and subtract startup bias
            float gx = (gx_raw / 131.0f) - gx_offset;
            float gy = (gy_raw / 131.0f) - gy_offset;
            float gz = (gz_raw / 131.0f) - gz_offset;

            // Integrate angular velocity over elapsed time (dt)
            unsigned long now = millis();
            float dt = (now - last_time) / 1000.0f;
            last_time = now;

            roll  += gx * dt;
            pitch += gy * dt;
            yaw   += gz * dt;

            // Send CSV telemetry to ESP32-C3 at 50 Hz without blocking loop()
            if (now - last_tx_time >= TX_INTERVAL_MS) {
                last_tx_time = now;
                char tx_buffer[64];
                snprintf(tx_buffer, sizeof(tx_buffer), "%.2f,%.2f,%.2f\n", pitch, yaw, roll);
                SerialESP.print(tx_buffer);
            }
        }
    }
}
