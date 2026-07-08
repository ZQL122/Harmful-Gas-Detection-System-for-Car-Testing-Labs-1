#ifndef IMU_H
#define IMU_H

#include "main.h"
#include <stdint.h>

// IMU 数据结构体 (加速度计 + 陀螺仪)
typedef struct {
    int16_t ax;
    int16_t ay;
    int16_t az;
    int16_t gx;
    int16_t gy;
    int16_t gz;
} IMU_Data_TypeDef;

extern IMU_Data_TypeDef imu_data;
extern uint8_t imu_chip_id;
extern uint8_t imu_chip_type;
extern uint8_t imu_init_ok;

void IMU_Init(void);
uint8_t IMU_ReadByte(uint8_t reg);
void IMU_WriteByte(uint8_t reg, uint8_t data);
void IMU_ReadData(void);
uint8_t IMU_CheckID(void);

// 旧 I2C 接口 (保留兼容性, 实际为空实现)
void IMU_SoftI2C_Delay(void);
void IMU_SDA_Out(void);
void IMU_SDA_In(void);
void IMU_I2C_Start(void);
void IMU_I2C_Stop(void);
void IMU_I2C_SendByte(uint8_t data);
uint8_t IMU_I2C_ReadByte(uint8_t ack);

#endif
