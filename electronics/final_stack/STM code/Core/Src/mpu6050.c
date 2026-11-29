#include "mpu6050.h"
#include <math.h>
#include <string.h>

#define MPU6050_ADDR_LOW       (0x68U << 1)
#define MPU6050_ADDR_HIGH      (0x69U << 1)
#define MPU6050_REG_SMPLRT_DIV 0x19U
#define MPU6050_REG_CONFIG     0x1AU
#define MPU6050_REG_GYRO_CFG   0x1BU
#define MPU6050_REG_ACCEL_CFG  0x1CU
#define MPU6050_REG_ACCEL_XOUT 0x3BU
#define MPU6050_REG_PWR_MGMT1  0x6BU
#define MPU6050_REG_WHO_AM_I   0x75U
#define MPU6050_WHO_AM_I_VALUE 0x68U

#define ACCEL_LSB_PER_G  16384.0f   // +/-2 g
#define GYRO_LSB_PER_DPS 131.0f     // +/-250 deg/s
#define RAD_TO_DEG       57.2957795f

static HAL_StatusTypeDef write_reg(MPU6050_t *imu, uint8_t reg, uint8_t value)
{
    return HAL_I2C_Mem_Write(imu->hi2c, imu->address, reg,
                             I2C_MEMADD_SIZE_8BIT, &value, 1, 100);
}

static HAL_StatusTypeDef read_regs(MPU6050_t *imu, uint8_t reg,
                                   uint8_t *data, uint16_t length)
{
    return HAL_I2C_Mem_Read(imu->hi2c, imu->address, reg,
                            I2C_MEMADD_SIZE_8BIT, data, length, 100);
}

static int16_t be16(const uint8_t *p)
{
    return (int16_t)(((uint16_t)p[0] << 8) | p[1]);
}

HAL_StatusTypeDef MPU6050_Init(MPU6050_t *imu, I2C_HandleTypeDef *hi2c,
                               uint8_t ad0_high)
{
    uint8_t who_am_i;
    memset(imu, 0, sizeof(*imu));
    imu->hi2c = hi2c;
    imu->address = ad0_high ? MPU6050_ADDR_HIGH : MPU6050_ADDR_LOW;

    if (HAL_I2C_IsDeviceReady(hi2c, imu->address, 3, 100) != HAL_OK)
        return HAL_ERROR;

    if (read_regs(imu, MPU6050_REG_WHO_AM_I, &who_am_i, 1) != HAL_OK)
        return HAL_ERROR;

    if ((who_am_i & 0x7EU) != MPU6050_WHO_AM_I_VALUE)
        return HAL_ERROR;

    // Wake the device, select the internal 8 MHz clock, and configure ranges.
    if (write_reg(imu, MPU6050_REG_PWR_MGMT1, 0x00) != HAL_OK) return HAL_ERROR;
    HAL_Delay(100);
    if (write_reg(imu, MPU6050_REG_CONFIG, 0x03) != HAL_OK) return HAL_ERROR;
    if (write_reg(imu, MPU6050_REG_SMPLRT_DIV, 0x04) != HAL_OK) return HAL_ERROR;
    if (write_reg(imu, MPU6050_REG_GYRO_CFG, 0x00) != HAL_OK) return HAL_ERROR;
    if (write_reg(imu, MPU6050_REG_ACCEL_CFG, 0x00) != HAL_OK) return HAL_ERROR;

    imu->last_update_ms = HAL_GetTick();
    imu->initialized = 1;
    return HAL_OK;
}

HAL_StatusTypeDef MPU6050_Calibrate(MPU6050_t *imu, uint16_t samples)
{
    uint8_t data[14];
    int64_t ax_sum = 0, ay_sum = 0, az_sum = 0;
    int64_t gx_sum = 0, gy_sum = 0, gz_sum = 0;

    if (!imu->initialized || samples == 0) return HAL_ERROR;

    for (uint16_t i = 0; i < samples; i++) {
        if (read_regs(imu, MPU6050_REG_ACCEL_XOUT, data, 14) != HAL_OK)
            return HAL_ERROR;
        ax_sum += be16(&data[0]);
        ay_sum += be16(&data[2]);
        az_sum += be16(&data[4]);
        gx_sum += be16(&data[8]);
        gy_sum += be16(&data[10]);
        gz_sum += be16(&data[12]);
        HAL_Delay(2);
    }

    imu->accel_bias_g[0] = (float)ax_sum / samples / ACCEL_LSB_PER_G;
    imu->accel_bias_g[1] = (float)ay_sum / samples / ACCEL_LSB_PER_G;
    // Subtract the expected +1 g from the stationary vertical axis.
    imu->accel_bias_g[2] = (float)az_sum / samples / ACCEL_LSB_PER_G - 1.0f;
    imu->gyro_bias_dps[0] = (float)gx_sum / samples / GYRO_LSB_PER_DPS;
    imu->gyro_bias_dps[1] = (float)gy_sum / samples / GYRO_LSB_PER_DPS;
    imu->gyro_bias_dps[2] = (float)gz_sum / samples / GYRO_LSB_PER_DPS;

    // Establish roll and pitch from gravity; yaw has no absolute reference.
    float ax = -imu->accel_bias_g[0];
    float ay = -imu->accel_bias_g[1];
    float az = 1.0f - imu->accel_bias_g[2];
    imu->angle_deg[0] = atan2f(ay, az) * RAD_TO_DEG;
    imu->angle_deg[1] = atan2f(-ax, sqrtf(ay * ay + az * az)) * RAD_TO_DEG;
    imu->angle_deg[2] = 0.0f;
    imu->last_update_ms = HAL_GetTick();
    return HAL_OK;
}

HAL_StatusTypeDef MPU6050_Update(MPU6050_t *imu)
{
    uint8_t data[14];
    if (!imu->initialized) return HAL_ERROR;
    if (read_regs(imu, MPU6050_REG_ACCEL_XOUT, data, 14) != HAL_OK)
        return HAL_ERROR;

    uint32_t now = HAL_GetTick();
    float dt = (now - imu->last_update_ms) / 1000.0f;
    imu->last_update_ms = now;
    if (dt <= 0.0f || dt > 0.2f) dt = 0.01f;

    float ax = be16(&data[0]) / ACCEL_LSB_PER_G - imu->accel_bias_g[0];
    float ay = be16(&data[2]) / ACCEL_LSB_PER_G - imu->accel_bias_g[1];
    float az = be16(&data[4]) / ACCEL_LSB_PER_G - imu->accel_bias_g[2];
    float gx = be16(&data[8]) / GYRO_LSB_PER_DPS - imu->gyro_bias_dps[0];
    float gy = be16(&data[10]) / GYRO_LSB_PER_DPS - imu->gyro_bias_dps[1];
    float gz = be16(&data[12]) / GYRO_LSB_PER_DPS - imu->gyro_bias_dps[2];

    float accel_x_angle = atan2f(ay, az) * RAD_TO_DEG;
    float accel_y_angle = atan2f(-ax, sqrtf(ay * ay + az * az)) * RAD_TO_DEG;

    // Complementary filter: gyro gives fast motion; accelerometer corrects tilt drift.
    const float alpha = 0.98f;
    imu->angle_deg[0] = alpha * (imu->angle_deg[0] + gx * dt)
                      + (1.0f - alpha) * accel_x_angle;
    imu->angle_deg[1] = alpha * (imu->angle_deg[1] + gy * dt)
                      + (1.0f - alpha) * accel_y_angle;
    // Yaw is gyro-only and will drift because MPU6050 has no magnetometer.
    imu->angle_deg[2] += gz * dt;
    return HAL_OK;
}

float MPU6050_GetAngleX(const MPU6050_t *imu) { return imu->angle_deg[0]; }
float MPU6050_GetAngleY(const MPU6050_t *imu) { return imu->angle_deg[1]; }
float MPU6050_GetAngleZ(const MPU6050_t *imu) { return imu->angle_deg[2]; }
