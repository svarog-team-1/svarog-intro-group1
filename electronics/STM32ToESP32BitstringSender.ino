#include <Arduino.h>
#include <Wire.h>

// 1. Configure I2C3 on PB4 (SDA) and PB8 (SCL)
TwoWire WireMPU(PB8, PB6);

// 2. Configure USART1 on PA10 (RX) and PA9 (TX) for STM32 Core 3.0.0
Uart SerialESP(PA10, PA9);

const uint8_t MPU6050_ADDR    = 0x68;
const uint8_t PWR_MGMT_1_REG  = 0x6B;
const uint8_t GYRO_CONFIG_REG = 0x1B;
const uint8_t GYRO_XOUT_H_REG = 0x43;

float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
unsigned long last_time = 0;





unsigned long last_tx_time = 0;
const unsigned long TX_INTERVAL_MS = 50; // 20 Hz telemetry








void setup() {
    // Initialize UART to ESP32-C3 at 115200 baud
    SerialESP.begin(9600);

    // Seed random generator for dummy UART values
    randomSeed(12345);

    // Initialize I2C3 on PB4 & PB8
    WireMPU.begin();
    WireMPU.setClock(400000); // 400 kHz Fast Mode I2C

    // Wake up MPU6050
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(PWR_MGMT_1_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    // Set Gyro full-scale range to ±250 °/s (sensitivity = 131.0 LSB/°/s)
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_CONFIG_REG);
    WireMPU.write(0x00);
    WireMPU.endTransmission(true);

    last_time = millis();
    last_tx_time = millis();
}

void loop() {
    // Request 6 bytes starting at GYRO_XOUT_H (0x43)
    WireMPU.beginTransmission(MPU6050_ADDR);
    WireMPU.write(GYRO_XOUT_H_REG);
    if (WireMPU.endTransmission(false) == 0) {
        WireMPU.requestFrom(MPU6050_ADDR, (uint8_t)6, (uint8_t)true);

        if (WireMPU.available() == 6) {
            int16_t gx_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gy_raw = (WireMPU.read() << 8) | WireMPU.read();
            int16_t gz_raw = (WireMPU.read() << 8) | WireMPU.read();

            // Convert raw readings to degrees/second
            float gx = gx_raw / 131.0f;
            float gy = gy_raw / 131.0f;
            float gz = gz_raw / 131.0f;

            // Integrate angular velocity over elapsed time (dt)
            unsigned long now = millis();
            float dt = (now - last_time) / 1000.0f;
            last_time = now;

            roll  += gx * dt;
            pitch += gy * dt;
            yaw   += gz * dt;

            // Send formatted CSV line over PA9 (TX) to ESP32
            char tx_buffer[64];
            snprintf(tx_buffer, sizeof(tx_buffer), "%.2f,%.2f,%.2f\n", pitch, yaw, roll);
            SerialESP.print(tx_buffer);
        }
    }
    // Send RANDOM values instead of live MPU values over UART to ESP32
    unsigned long now = millis();
    if (now - last_tx_time >= TX_INTERVAL_MS) {
        last_tx_time = now;

        float fake_pitch = random(-18000, 18001) / 100.0f;
        float fake_yaw   = random(-18000, 18001) / 100.0f;
        float fake_roll  = random(-18000, 18001) / 100.0f;

        //char tx_buffer[64];
        //snprintf(tx_buffer, sizeof(tx_buffer), "%lu,%.2f,%.2f,%.2f\n", now, fake_pitch, fake_yaw, fake_roll);
        //SerialESP.print(tx_buffer);

        // 1. Scale floats to int16_t (preserves 2 decimal places: -180.00 -> -18000)
        int16_t pitch_i16 = (int16_t)(fake_pitch * 100.0f);
        int16_t yaw_i16   = (int16_t)(fake_yaw   * 100.0f);
        int16_t roll_i16  = (int16_t)(fake_roll  * 100.0f);
        uint8_t extra_u8  = 0; // Placeholder for your 8-bit unsigned field (e.g., flags or counter)

        // 2. Pack into a 10-byte buffer (Big-Endian / MSB first)
        uint8_t tx_packet[10];

        // 24-bit unsigned timestamp (bytes 0..2)
        tx_packet[0] = (now >> 16) & 0xFF;
        tx_packet[1] = (now >> 8)  & 0xFF;
        tx_packet[2] =  now        & 0xFF;

        // 3 x 16-bit signed telemetry words (bytes 3..8)
        tx_packet[3] = (pitch_i16 >> 8) & 0xFF;
        tx_packet[4] =  pitch_i16       & 0xFF;

        tx_packet[5] = (yaw_i16 >> 8)   & 0xFF;
        tx_packet[6] =  yaw_i16         & 0xFF;

        tx_packet[7] = (roll_i16 >> 8)  & 0xFF;
        tx_packet[8] =  roll_i16        & 0xFF;

        // 8-bit unsigned byte (byte 9)
        tx_packet[9] = extra_u8;

        // 3. Send exact 10-byte binary packet over UART to ESP32
        SerialESP.write(tx_packet, sizeof(tx_packet));
    }
}
