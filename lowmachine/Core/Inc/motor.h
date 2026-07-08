#ifndef MOTOR_H
#define MOTOR_H

#include "main.h"
#include <math.h>

// 电机参数定义
#define WHEEL_DIAMETER          60.0f    // 轮子直径 mm (半径 3cm)
#define WHEEL_BASE              200.0f   // 轮距 mm
#define ENCODER_PPR             13       // 编码器线数
#define GEAR_RATIO              30.0f    // 减速比
#define PULSE_PER_REV           (ENCODER_PPR * 4 * GEAR_RATIO)  // 每圈脉冲数
#define MM_PER_PULSE            (WHEEL_DIAMETER * 3.14159f / PULSE_PER_REV)  // mm/脉冲

#define MOTOR_POWER_PORT  GPIOA
#define MOTOR_POWER_PIN   GPIO_PIN_7

// 编码器方向校准（1=正向, -1=反向, 需实测标定）
#define ENCODER_DIR_LEFT   -1
#define ENCODER_DIR_RIGHT  -1

// 速度异常保护阈值 mm/s
#define SPEED_FAULT_LIMIT   2000.0f

// 速度低通滤波系数 (0~1, 越小滤波越重, 0.3 ≈ 平滑但响应尚可)
#define SPEED_FILTER_ALPHA   0.3f

// PWM输出变化率限制 (每周期最大变化量)
#define PWM_SLEW_RATE        20

// PID结构体
typedef struct {
    float Kp;
    float Ki;
    float Kd;
    float integral;
    float last_error;
    float last_measure;    // 上次测量值 (用于 D-on-measurement)
    float output;
    float max_output;
    float min_output;
} PID_TypeDef;

// 里程计结构体
typedef struct {
    float x;        // mm
    float y;        // mm
    float theta;    // 弧度
    float vx;       // mm/s
    float vtheta;   // rad/s (×1000 ≈ 毫弧度/s)
    float filtered_vx;     // 低通滤波后的线速度
    float filtered_vtheta; // 低通滤波后的角速度
    int32_t last_left_count;   // 上一周期的累计编码器值
    int32_t last_right_count;
} Odometry_TypeDef;

// 电机控制结构体
typedef struct {
    TIM_HandleTypeDef *htim_pwm;
    uint32_t channel_a;
    uint32_t channel_b;
    TIM_HandleTypeDef *htim_encoder;
    int8_t  encoder_dir;        // 编码器方向: 1或-1
    uint8_t pid_enable;         // PID使能: 1=开启, 0=裸PWM模式
    int32_t encoder_count;      // 累计脉冲数 (已方向校正 + 回卷处理)
    int32_t encoder_delta;      // 本周期增量 (带符号, 已方向校正)
    uint16_t raw_counter;        // <诊断: 本周期读到的 TIM 原始 CNT 值
    uint16_t raw_prev;          // 上一周期的原始CNT值 (用于回卷检测)
    int16_t target_speed;       // mm/s
    int16_t current_pwm;        // 最终输出的PWM值
    int16_t last_pwm;           // 上一周期PWM (用于变化率限制)
    float   filtered_speed;     // 低通滤波后的速度 mm/s
    PID_TypeDef pid;
} Motor_TypeDef;

// 全局变量声明
extern Motor_TypeDef motor_left;
extern Motor_TypeDef motor_right;
extern Odometry_TypeDef odom;

// 函数声明
void Motor_Init(void);
void Motor_SetPWM(Motor_TypeDef *motor, int16_t pwm);
void Motor_SetSpeed(Motor_TypeDef *motor, int16_t speed_mm_s);
void Motor_Stop(Motor_TypeDef *motor);
void Motor_EmergencyStop(void);
void Motor_UpdateEncoder(Motor_TypeDef *motor);
void Motor_PIDControl(Motor_TypeDef *motor);
void Motor_SetPID(Motor_TypeDef *motor, float kp, float ki, float kd);
void Motor_RawPWM(int16_t left_pwm, int16_t right_pwm);
void Odometry_Update(void);
void Odometry_Reset(void);
uint8_t Motor_SpeedFaultCheck(void);

#endif
