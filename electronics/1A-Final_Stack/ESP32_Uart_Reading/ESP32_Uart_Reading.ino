#include "WiFi.h"
#include "HammingCode.h"
#include <WebSocketsServer.h>


static constexpr int SERIAL_BAUD = 115200; // USB Serial Monitor speed
static constexpr int UART_BAUD   = 9600;   // STM32 UART speed (9600 baud)

// ESP32-C3 UART1 pins: wire STM32 PA9 (TX) -> ESP32-C3 GPIO 20 (RX)
static constexpr int RX_GPIO = 20;
static constexpr int TX_GPIO = 21;

const char* ssid = "esp32";
const uint16_t PORT = 400;

WebSocketsServer webSocket = WebSocketsServer(PORT);

static constexpr int BUFSIZE = 10;
static TelemetryPacket batch[BUFSIZE];
static int batchCount = 0;

#ifdef DEBUG_SERIAL
static uint32_t totalRxPackets = 0;
static uint32_t lastDebugMs = 0;
#endif

// ESP32-C3 uses UART1 (UART0 is reserved/default console)
HardwareSerial ESPSerial(1);

void processUART() {
    // STM32 sends 10 bytes: [0..2]=msClock (BE), [3..8]=3x int16_t (BE), [9]=extra_u8
    while (ESPSerial.available() >= PACKET_BYTES && batchCount < BUFSIZE) {
        uint8_t rx_buf[PACKET_BYTES];
        size_t ok = ESPSerial.readBytes(rx_buf, PACKET_BYTES);
        if (ok != PACKET_BYTES) {
            break;
        }

        TelemetryPacket pkt;

        // Convert 24-bit msClock from Big-Endian (STM32) to Little-Endian (ESP32 & Python)
        pkt.msClock[0] = rx_buf[2]; // LSB
        pkt.msClock[1] = rx_buf[1];
        pkt.msClock[2] = rx_buf[0]; // MSB

        // Convert 3 x int16_t telemetry words from Big-Endian to Little-Endian
        pkt.telemetry[0] = (int16_t)(((uint16_t)rx_buf[3] << 8) | rx_buf[4]);
        pkt.telemetry[1] = (int16_t)(((uint16_t)rx_buf[5] << 8) | rx_buf[6]);
        pkt.telemetry[2] = (int16_t)(((uint16_t)rx_buf[7] << 8) | rx_buf[8]);

        // Replace byte 9 (extra_u8) with the 8-bit SECDED Hamming code
        pkt.hamming = computeHamming72((const uint8_t*)&pkt);

#ifdef DEBUG_SERIAL
        totalRxPackets++;
        // Print a sample every 200 ms (~5 Hz) so Serial Monitor stays readable
        if (millis() - lastDebugMs >= 200) {
            lastDebugMs = millis();

            uint32_t msClock = (uint32_t)pkt.msClock[0]
                             | ((uint32_t)pkt.msClock[1] << 8)
                             | ((uint32_t)pkt.msClock[2] << 16);

            // Self-test: verify our decoder accepts the packet we just encoded
            TelemetryPacket testPkt = pkt;
            bool valid = decodeAndCorrect(&testPkt);

            Serial.printf("[PKT #%lu] msClock=%lu | tel=[%d, %d, %d] | hamming=0x%02X | selfTest=%s | fifoLeft=%d\n",
                          (unsigned long)totalRxPackets,
                          (unsigned long)msClock,
                          pkt.telemetry[0], pkt.telemetry[1], pkt.telemetry[2],
                          pkt.hamming,
                          valid ? "OK" : "FAIL",
                          ESPSerial.available());
        }
#endif

        batch[batchCount++] = pkt;

        // Broadcast 10 encoded packets (100 bytes) over Wi-Fi WebSockets
        if (batchCount == BUFSIZE) {
            webSocket.broadcastBIN((uint8_t*)batch, sizeof(TelemetryPacket) * BUFSIZE);
            batchCount = 0;
        }
    }
}

void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
    switch (type) {
        case WStype_CONNECTED: {
            IPAddress ip = webSocket.remoteIP(num);
            Serial.printf("[%u] Connected from %d.%d.%d.%d url: %s\n", num, ip[0], ip[1], ip[2], ip[3], payload);
            webSocket.sendTXT(num, "Connected");
        } break;
        case WStype_TEXT:
            Serial.printf("[%u] get Text: %s\n", num, payload);
            break;
        case WStype_BIN:
            Serial.printf("[%u] get binary length: %u\n", num, length);
            break;
        default:
            break;
    }
}

void setup() {
    Serial.begin(SERIAL_BAUD);
    delay(1000); // Give ESP32-C3 native USB time to enumerate

    ESPSerial.setRxBufferSize(512);
    ESPSerial.begin(UART_BAUD, SERIAL_8N1, RX_GPIO, TX_GPIO);

    Serial.print("Setting AP (Access Point)...");
    WiFi.softAP(ssid);
    IPAddress IP = WiFi.softAPIP();
    Serial.print("AP IP address: ");
    Serial.println(IP);

    webSocket.begin();
    webSocket.onEvent(webSocketEvent);
}

void loop() {
    webSocket.loop();
    processUART();
}
