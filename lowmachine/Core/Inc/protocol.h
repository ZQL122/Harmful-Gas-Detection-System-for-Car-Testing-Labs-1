#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "main.h"
#include <stdint.h>
#include <string.h>

// ============ C30D WHEELTEC 通信协议 ============

// 帧定义
#define FRAME_HEADER        0x7B    // 帧头
#define FRAME_TAIL          0x7D    // 帧尾
#define SEND_DATA_SIZE      24      // 发送帧长度
#define RECEIVE_DATA_SIZE   11      // 接收帧长度

// 接收帧中的 Type 字段
#define TYPE_NORMAL         0x00    // 普通运动控制 (自动关闭循迹)
#define TYPE_RECHARGE_MODE  0x01    // 自动回充模式1
#define TYPE_RECHARGE_MODE2 0x02    // 自动回充模式2
#define TYPE_SET_DOCK_SPEED 0x03    // 红外对接速度设置
#define TYPE_TRACKING_ON    0x04    // 循迹开启
#define TYPE_TRACKING_OFF   0x05    // 循迹关闭
#define TYPE_IP_FRAME       0xFF    // IP地址帧

// 自动回充帧定义
#define AutoCharge_HEADER   0x7C
#define AutoCharge_TAIL     0x7F
#define AutoCharge_DATA_SIZE 8

// 校验和范围：包含帧头 byte[0]
// 接收帧: byte[0] ~ byte[8]，共9字节
// 发送帧: byte[0] ~ byte[21]，共22字节

// ============ 数据结构 ============

// 三轴数据 (IMU加速度计/陀螺仪)
typedef struct {
    short X_data;
    short Y_data;
    short Z_data;
} Mpu6050_Data;

// 发送数据结构体 (STM32 → 上位机, 24字节)
typedef struct {
    unsigned char buffer[SEND_DATA_SIZE];
    struct {
        unsigned char Frame_Header; // 1B: 0x7B
        short X_speed;             // 2B: X轴速度, 单位 mm/s
        short Y_speed;             // 2B: Y轴速度
        short Z_speed;             // 2B: Z轴角速度
        short Power_Voltage;       // 2B: 电池电压*1000
        Mpu6050_Data Accelerometer;// 6B: 加速度计
        Mpu6050_Data Gyroscope;    // 6B: 陀螺仪
        unsigned char Frame_Tail;  // 1B: 0x7D
    } Sensor_Str;
} SEND_DATA;

// 接收数据结构体 (上位机 → STM32, 11字节)
typedef struct {
    unsigned char buffer[RECEIVE_DATA_SIZE];
} RECEIVE_DATA;

// 全局变量
extern SEND_DATA Send_Data;
extern RECEIVE_DATA Receive_Data;

// ============ 调试统计 ============
extern uint32_t debug_rx_bytes_total;        // 总接收字节数
extern uint32_t debug_rx_frames_total;       // 总接收帧数量
extern uint32_t debug_rx_checksum_errors;    // 校验失败数量
extern uint32_t debug_rx_tail_errors;        // 帧尾错误数量
extern uint8_t  debug_last_rx_frame[11];     // 最后接收的一帧数据

extern uint32_t debug_systick_count;         // SysTick 调用计数
extern uint32_t debug_control_50hz_count;    // control_50hz_flag 触发计数
extern uint32_t debug_odom_20hz_count;        // odom_20hz_flag 触发计数

// ============ 函数声明 ============
void Protocol_Init(void);
void data_transition(void);         // 数据组装
void USART3_SEND(void);              // USART3 发送
unsigned char Check_Sum(unsigned char Count_Number, unsigned char Mode);
float XYZ_Target_Speed_transition(unsigned char High, unsigned char Low);
void Protocol_ParseByte(unsigned char byte);  // UART中断回调中使用
void Protocol_ProcessFrame(void);            // 主循环中调用, 处理收到的帧
void Protocol_IncCmdLost(void);             // 指令超时计数器+1 (每50Hz调用)
uint8_t Protocol_IsCmdTimeout(void);         // 返回1表示超时(>500ms无指令)

#endif