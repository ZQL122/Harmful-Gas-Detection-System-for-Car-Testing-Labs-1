#ifndef AIR_H_
#define AIR_H_

#include "main.h"
#include <stdint.h>

// ===== IIC 引脚 (来自 main.h 的宏定义: PC2=SDA, PC3=SCL) =====
#define AIR_I2C_SDA_PIN    IIC_SDA_Pin
#define AIR_I2C_SDA_PORT   IIC_SDA_GPIO_Port
#define AIR_I2C_SCL_PIN    IIC_SCL_Pin
#define AIR_I2C_SCL_PORT   IIC_SCL_GPIO_Port

// ===== JED103-001 / 地址 0x54 (国产模组探测模式 =====
#define SGP40_ADDR         0x54

// ===== 数据结构 (探测阶段: 直接上报原始 I2C 读回字节 =====
typedef struct {
    uint16_t voc_raw;       // 原始信号拼接 (raw[0]<<8 | raw[1])
    uint16_t voc_index;     // 原始信号拼接 (raw[2]<<8 | raw[3])
    uint8_t  crc_ok;        // 是否读到非零非全FF
    uint8_t  connected;     // 同上
} Air_Data_TypeDef;

#define AIR_RAW_LEN  9        // 每次读 9 字节原始数据, 用于协议反推

extern Air_Data_TypeDef air_data;
extern uint8_t air_raw[AIR_RAW_LEN];  // 供 protocol.c 直接取原始字节上报
extern uint8_t air_scan_result;        // 上电扫描到的 ACK 地址 (0=未找到)
extern uint8_t air_ack_status;         // 协议尝试成功状态 (bit map)

void    Air_Init(void);
void    Air_ReadData(void);

// ===== 软件 IIC 底层 (Air_I2C_SendByte 返回 ACK: 1=成功, 0=无应答) =====
void    Air_I2C_Delay(void);
void    Air_I2C_SDA_Out(void);
void    Air_I2C_SDA_In(void);
void    Air_I2C_Start(void);
void    Air_I2C_Stop(void);
uint8_t Air_I2C_SendByte(uint8_t data);
uint8_t Air_I2C_ReadByte(uint8_t ack);

#endif /* AIR_H_ */
