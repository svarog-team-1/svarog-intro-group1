#include <Arduino.h>

// ==========================================
// SINGLE SOURCE OF TRUTH - PIN DEFINITIONS
// ==========================================
// Driver 1 - SimpleFOC (kept disabled during test)
#define DRV1_EN_PIN   PB1

// ESP32-C3 Super Mini UART (USART1)
#define ESP_RX_PIN    PA10 // Connected to ESP32 TX (GPIO 21)
#define ESP_TX_PIN    PA9  // Connected to ESP32 RX (GPIO 20)

// Note: STM32 HardwareSerial takes (RX, TX)
HardwareSerial SerialESP(ESP_RX_PIN, ESP_TX_PIN);

unsigned long last_tx_time = 0;
const unsigned long TX_INTERVAL_MS = 50; // 20 Hz (easy to read in Serial Monitor)

void setup() {
    // Keep motor driver safely disabled
    pinMode(DRV1_EN_PIN, OUTPUT);
    digitalWrite(DRV1_EN_PIN, LOW);

    // Initialize UART1 to ESP32-C3 (matches your 9600 baud ESP32 sketch)
    SerialESP.begin(9600);

    // Seed pseudo-random generator from floating analog pin
    randomSeed(analogRead(PA3));
}

void loop() {
    unsigned long now = millis();

    if (now - last_tx_time >= TX_INTERVAL_MS) {
        last_tx_time = now;

        // Generate random test angles between -180.00 and +180.00
        float pitch = random(-18000, 18001) / 100.0f;
        float yaw   = random(-18000, 18001) / 100.0f;
        float roll  = random(-18000, 18001) / 100.0f;

        char tx_buffer[64];
        snprintf(tx_buffer, sizeof(tx_buffer), "%.2f,%.2f,%.2f\n", pitch, yaw, roll);
        SerialESP.print(tx_buffer);
    }
}
