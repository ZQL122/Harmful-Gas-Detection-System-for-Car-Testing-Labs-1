/**
 * @file    motor.h
 * @brief   Motor controller interface (PWM + Encoder)
 */
#ifndef __MOTOR_H
#define __MOTOR_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==================== Robot Parameters ==================== */
/* Adjust these to match your physical robot */
#define WHEEL_BASE_MM           240.0f      /* Wheel track in mm */
#define WHEEL_RADIUS_MM         32.5f       /* Wheel radius in mm */
#define ENCODER_PPR             1140        /* Pulses per revolution (motor shaft) */
#define GEAR_RATIO              30          /* Gear reduction ratio */
#define PWM_FREQ_HZ             20000       /* PWM frequency: 20kHz */
#define CONTROL_FREQ_HZ         50          /* Control loop frequency: 50Hz */

/* Derived constants */
#define TICKS_PER_REV           (ENCODER_PPR * GEAR_RATIO)
#define MM_PER_TICK             ((2.0f * 3.14159f * WHEEL_RADIUS_MM) / (float)TICKS_PER_REV)

/* ==================== Motor Direction ==================== */
typedef enum {
    MOTOR_STOP = 0,
    MOTOR_FORWARD,
    MOTOR_BACKWARD
} MotorDir_t;

/* ==================== Motor Handle ==================== */
typedef struct {
    /* Configuration */
    uint8_t pwm_timer;         /* TIM handle index */
    uint8_t pwm_channel;       /* TIM PWM channel */
    uint8_t dir_pin_fwd;       /* GPIO pin for forward */
    uint8_t dir_pin_rev;       /* GPIO pin for reverse */
    uint8_t enc_timer;         /* TIM index for encoder */
    
    /* State */
    int32_t encoder_count;     /* Current encoder pulse count */
    int16_t target_speed_mms;  /* Target speed in mm/s */
    float current_speed_mms;   /* Actual estimated speed */
    
    /* PID (if software PID is used) */
    float kp, ki, kd;
    float integral;
    float prev_error;
} Motor_t;

/* ==================== API ==================== */

/**
 * Initialize motor control hardware.
 * Call once after HAL_Init and MX_TIM/MX_GPIO init.
 */
void Motor_Init(void);

/**
 * Set target speed for a motor.
 * @param motor  Pointer to motor handle
 * @param speed_mms Target speed in mm/s (positive = forward, negative = backward)
 */
void Motor_SetSpeed(Motor_t *motor, int16_t speed_mms);

/**
 * Emergency stop all motors.
 */
void Motor_StopAll(void);

/**
 * Get current encoder count for a motor.
 */
int32_t Motor_GetEncoder(const Motor_t *motor);

/**
 * Reset encoder count to zero.
 */
void Motor_ResetEncoder(Motor_t *motor);

/**
 * Apply PID control and update PWM.
 * Call this at CONTROL_FREQ_HZ.
 */
void Motor_PidUpdate(Motor_t *motor);

/**
 * Get motor instance for left wheel.
 */
Motor_t* Motor_GetLeft(void);

/**
 * Get motor instance for right wheel.
 */
Motor_t* Motor_GetRight(void);

#ifdef __cplusplus
}
#endif

#endif /* __MOTOR_H */
