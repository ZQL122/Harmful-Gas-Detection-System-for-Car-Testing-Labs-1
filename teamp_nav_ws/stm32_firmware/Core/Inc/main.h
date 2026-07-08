/**
 * @file    main.h
 * @brief   Application header
 */
#ifndef __MAIN_H
#define __MAIN_H

#include <stdint.h>

/* ==================== Key Parameters ==================== */
#define ODOM_PUBLISH_HZ             50      /* Odometry publish rate (50Hz) */
#define ENCODER_READ_HZ             50      /* Encoder read rate */
#define CONTROL_LOOP_HZ             50      /* Motor PID control rate */
#define HEARTBEAT_TIMEOUT_MS        3000    /* RDK heartbeat timeout (3s) */
#define BATTERY_PUBLISH_HZ          1       /* Battery publish rate (1Hz) */

/* Robot physical parameters - match RDK serial bridge config */
#define ROBOT_WHEEL_BASE_MM         240.0f
#define ROBOT_WHEEL_RADIUS_MM       32.5f
#define ROBOT_ENCODER_PPR           1140
#define ROBOT_GEAR_RATIO            30
#define ROBOT_TICKS_PER_MM          ((float)(ROBOT_ENCODER_PPR * ROBOT_GEAR_RATIO) \
                                     / (2.0f * 3.14159f * ROBOT_WHEEL_RADIUS_MM))

/* Hardware pin mapping (adjust to your PCB) */
/* 
 * Left motor:   TIM2_CH1 (PA0), DIR1=PC0, DIR2=PC1
 * Right motor:  TIM2_CH2 (PA1), DIR3=PC2, DIR4=PC3
 * Left enc:     TIM3_CH1 (PB4), TIM3_CH2 (PB5)
 * Right enc:    TIM4_CH1 (PB6), TIM4_CH2 (PB7)
 * ADC:          PC4 (battery voltage divider)
 */

/* Function prototypes */
void SystemClock_Config(void);
void MX_GPIO_Init(void);
void MX_USB_DEVICE_Init(void);
void MX_TIM2_Init(void);
void MX_TIM3_Init(void);
void MX_TIM4_Init(void);
void MX_ADC1_Init(void);

#endif /* __MAIN_H */
