/*
 * tracking.h
 *
 * LFO4 循迹模块驱动
 * 4路传感器: DH1(PA6) DH2(PC5) DH3(PD15) DH4(PA7)
 */

#ifndef INC_TRACKING_H_
#define INC_TRACKING_H_

#include "main.h"
#include "motor.h"

// ============ 循迹传感器引脚 ============
// 传感器从左到右: DH1(最左) DH2(左) DH3(右) DH4(最右)
#define TRACK_DH1_PIN    GPIO_PIN_6
#define TRACK_DH1_PORT   GPIOA
#define TRACK_DH2_PIN    GPIO_PIN_5
#define TRACK_DH2_PORT   GPIOC
#define TRACK_DH3_PIN    GPIO_PIN_15
#define TRACK_DH3_PORT   GPIOD
#define TRACK_DH4_PIN    GPIO_PIN_11
#define TRACK_DH4_PORT   GPIOA

// ============ 循迹物理开关引脚 (PE0) ============
// 开关一端接 PE0, 另一端接 GND
// 闭合(低电平) = 开启循迹, 断开(高电平) = 关闭循迹
#define TRACK_SWITCH_PIN   GPIO_PIN_0
#define TRACK_SWITCH_PORT  GPIOE

// ============ 循迹参数 (参考官方) ============
#define TRACK_DEFAULT_SPEED   100     // 默认基础速度 mm/s
#define TRACK_MAX_SPEED       500    // 最大允许基础速度 mm/s

// ============ 循迹数据结构 ============
typedef struct {
    uint8_t sensor[4];     // 传感器状态: 1=检测到线, 0=未检测到
    uint8_t enabled;       // 循迹开关: 0=关, 1=开
    int16_t base_speed;    // 基础前进速度 mm/s
    int16_t left_speed;    // 输出左轮速度 mm/s
    int16_t right_speed;   // 输出右轮速度 mm/s
    int8_t  error;         // 当前偏差 (负=偏右需左转, 正=偏左需右转)
    int8_t  last_error;    // 上次偏差
} Tracking_TypeDef;

extern Tracking_TypeDef tracking;

// 调试变量 (供 protocol.c 读取)
extern int16_t tracking_debug_left_pwm;
extern int16_t tracking_debug_right_pwm;
extern int16_t tracking_debug_sensor_state;
extern uint8_t tracking_debug_switch_press_count;

// ============ 函数声明 ============
void Tracking_Init(void);
void Tracking_ReadSensors(void);
void Tracking_Process(void);               // 循迹控制算法 (50Hz调用)
void Tracking_Enable(int16_t speed_mm_s);   // 开启循迹
void Tracking_Disable(void);                // 关闭循迹
void Tracking_CheckSwitch(void);            // 检测物理开关 (50Hz调用)

#endif /* INC_TRACKING_H_ */
