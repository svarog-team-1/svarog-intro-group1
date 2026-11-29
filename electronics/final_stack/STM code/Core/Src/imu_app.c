#include "mpu6050.h"
#include "usart.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern I2C_HandleTypeDef hi2c1;
extern UART_HandleTypeDef huart2;

static MPU6050_t mpu1;
static MPU6050_t mpu2;

/* UART command reception from the ESP. Commands must end with \r or \n. */
static uint8_t rx_byte;
static char command_buffer[64];
static volatile uint8_t command_index = 0;
static volatile uint8_t command_ready = 0;

static volatile uint8_t stream_enabled = 1;
static volatile uint32_t stream_period_ms = 10;
static volatile uint8_t zero_requested = 0;

/* Keep only one _write() implementation in the whole project. */
int _write(int file, char *ptr, int len)
{
    (void)file;
    HAL_UART_Transmit(&huart2, (uint8_t *)ptr, (uint16_t)len, HAL_MAX_DELAY);
    return len;
}

/* Receives one byte at a time through USART2 interrupt mode. */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart != &huart2) {
        return;
    }

    if (command_ready == 0U) {
        if (rx_byte == '\r' || rx_byte == '\n') {
            if (command_index > 0U) {
                command_buffer[command_index] = '\0';
                command_ready = 1U;
            }
        } else if (command_index < (sizeof(command_buffer) - 1U)) {
            command_buffer[command_index++] = (char)rx_byte;
        } else {
            /* Discard an overlong command and wait for a new one. */
            command_index = 0U;
        }
    }

    /* Re-arm reception for the next byte. */
    HAL_UART_Receive_IT(&huart2, &rx_byte, 1U);
}

static void process_command(uint8_t mpu1_ok, uint8_t mpu2_ok)
{
    char command[sizeof(command_buffer)];

    /* Copy the command safely while the receive callback is disabled. */
    __disable_irq();
    strncpy(command, command_buffer, sizeof(command));
    command[sizeof(command) - 1U] = '\0';
    command_index = 0U;
    command_ready = 0U;
    __enable_irq();

    if (strcmp(command, "PING") == 0) {
        printf("PONG\r\n");
    } else if (strcmp(command, "START") == 0) {
        stream_enabled = 1U;
        printf("STREAM ON\r\n");
    } else if (strcmp(command, "STOP") == 0) {
        stream_enabled = 0U;
        printf("STREAM OFF\r\n");
    } else if (strcmp(command, "STATUS") == 0) {
        printf("STATUS MPU1=%u MPU2=%u STREAM=%u PERIOD=%lu\r\n",
               (unsigned int)mpu1_ok,
               (unsigned int)mpu2_ok,
               (unsigned int)stream_enabled,
               (unsigned long)stream_period_ms);
    } else if (strcmp(command, "ZERO") == 0) {
        zero_requested = 1U;
        printf("ZERO REQUESTED\r\n");
    } else if (strncmp(command, "RATE ", 5) == 0) {
        long period = strtol(&command[5], NULL, 10);

        if (period >= 10L && period <= 1000L) {
            stream_period_ms = (uint32_t)period;
            printf("RATE %lu ms\r\n",
                   (unsigned long)stream_period_ms);
        } else {
            printf("ERROR RATE must be 10..1000 ms\r\n");
        }
    } else if (command[0] != '\0') {
        printf("ERROR UNKNOWN COMMAND: %s\r\n", command);
    }
}

void IMU_Application(void)
{
    uint32_t last_print_ms = 0U;
    uint8_t mpu1_ok = 0U;
    uint8_t mpu2_ok = 0U;

    /* Start receiving commands from the ESP. */
    if (HAL_UART_Receive_IT(&huart2, &rx_byte, 1U) != HAL_OK) {
        printf("UART receive setup failed\r\n");
    }

    if (MPU6050_Init(&mpu1, &hi2c1, 0U) == HAL_OK) {
        mpu1_ok = 1U;
        printf("MPU1 connected at address 0x68\r\n");
    } else {
        printf("MPU1 initialization failed\r\n");
    }

    if (MPU6050_Init(&mpu2, &hi2c1, 1U) == HAL_OK) {
        mpu2_ok = 1U;
        printf("MPU2 connected at address 0x69\r\n");
    } else {
        printf("MPU2 initialization failed\r\n");
    }

    printf("Keep both sensors still: calibrating...\r\n");
    HAL_Delay(1000U);

    if (mpu1_ok && MPU6050_Calibrate(&mpu1, 500U) != HAL_OK) {
        printf("MPU1 calibration failed\r\n");
    }

    if (mpu2_ok && MPU6050_Calibrate(&mpu2, 500U) != HAL_OK) {
        printf("MPU2 calibration failed\r\n");
    }

    printf("S1_AngleX_deg,S1_AngleY_deg,S1_AngleZ_deg,"
           "S2_AngleX_deg,S2_AngleY_deg,S2_AngleZ_deg\r\n");

    while (1) {
        if (mpu1_ok && MPU6050_Update(&mpu1) != HAL_OK) {
            printf("MPU1 read error\r\n");
        }

        if (mpu2_ok && MPU6050_Update(&mpu2) != HAL_OK) {
            printf("MPU2 read error\r\n");
        }

        if (command_ready != 0U) {
            process_command(mpu1_ok, mpu2_ok);
        }

        if (zero_requested != 0U) {
            zero_requested = 0U;
            printf("Keep both sensors still: recalibrating...\r\n");

            if (mpu1_ok) {
                MPU6050_Calibrate(&mpu1, 500U);
            }

            if (mpu2_ok) {
                MPU6050_Calibrate(&mpu2, 500U);
            }

            printf("REZERO COMPLETE\r\n");
        }

        if (stream_enabled &&
            (HAL_GetTick() - last_print_ms >= stream_period_ms)) {
            last_print_ms = HAL_GetTick();

            printf("%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\r\n",
                   mpu1_ok ? MPU6050_GetAngleX(&mpu1) : 0.0f,
                   mpu1_ok ? MPU6050_GetAngleY(&mpu1) : 0.0f,
                   mpu1_ok ? MPU6050_GetAngleZ(&mpu1) : 0.0f,
                   mpu2_ok ? MPU6050_GetAngleX(&mpu2) : 0.0f,
                   mpu2_ok ? MPU6050_GetAngleY(&mpu2) : 0.0f,
                   mpu2_ok ? MPU6050_GetAngleZ(&mpu2) : 0.0f);
        }
    }
}
