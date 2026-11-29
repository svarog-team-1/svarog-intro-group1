#ifndef MPU6050_H
#define MPU6050_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

typedef struct {
    I2C_HandleTypeDef *hi2c;
    uint16_t address;
    float accel_bias_g[3];
    float gyro_bias_dps[3];
    float angle_deg[3];       // X/roll, Y/pitch, Z/yaw
    uint32_t last_update_ms;
    uint8_t initialized;
} MPU6050_t;

HAL_StatusTypeDef MPU6050_Init(MPU6050_t *imu, I2C_HandleTypeDef *hi2c, uint8_t ad0_high);
HAL_StatusTypeDef MPU6050_Calibrate(MPU6050_t *imu, uint16_t samples);
HAL_StatusTypeDef MPU6050_Update(MPU6050_t *imu);

float MPU6050_GetAngleX(const MPU6050_t *imu);
float MPU6050_GetAngleY(const MPU6050_t *imu);
float MPU6050_GetAngleZ(const MPU6050_t *imu);

#endif
