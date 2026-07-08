/**
 * @file    protocol.h
 * @brief   RDK ↔ STM32 Serial Communication Protocol Definition
 * 
 * Frame:  AA C8 LEN CMD DATA[] CRC
 * CRC:    XOR of LEN, CMD, and all DATA bytes
 * Baud:   115200 8N1
 */
#ifndef __PROTOCOL_H
#define __PROTOCOL_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==================== Constants ==================== */
#define PROTOCOL_HEADER_0           0xAA
#define PROTOCOL_HEADER_1           0xC8

/* ==================== Commands (RDK → STM32) ==================== */
#define CMD_MOTOR_SPEED             0x10    /* Set motor speeds */
#define CMD_MOTOR_STOP              0x11    /* Emergency stop */
#define CMD_SET_PID                 0x12    /* Set PID parameters */
#define CMD_RESET_ODOM              0x13    /* Reset odometry to zero */
#define CMD_PING                    0x30    /* Heartbeat ping */

/* ==================== Responses (STM32 → RDK) ==================== */
#define RSP_ENCODER                 0x20    /* Encoder pulse counts */
#define RSP_ODOMETRY                0x21    /* Odometry data */
#define RSP_BATTERY                 0x22    /* Battery voltage */
#define RSP_IMU                     0x23    /* IMU raw data */
#define RSP_PONG                    0x31    /* Ping response */
#define RSP_ERROR                   0xFF    /* Error response */

/* ==================== Error Codes ==================== */
#define ERR_CHECKSUM                0x01
#define ERR_INVALID_CMD             0x02
#define ERR_MOTOR_FAULT             0x03
#define ERR_ENCODER_FAULT           0x04

/* ==================== Structs ==================== */

/** Motor speed command data (from CMD_MOTOR_SPEED) */
typedef struct __attribute__((packed)) {
    int16_t left_speed_mms;     /* Left wheel speed in mm/s */
    int16_t right_speed_mms;    /* Right wheel speed in mm/s */
} MotorSpeedCmd_t;

/** PID parameters (from CMD_SET_PID) */
typedef struct __attribute__((packed)) {
    float kp_left;
    float ki_left;
    float kd_left;
    float kp_right;
    float ki_right;
    float kd_right;
} PidParams_t;

/** Encoder response (RSP_ENCODER) */
typedef struct __attribute__((packed)) {
    int32_t left_encoder;       /* Left encoder pulse count */
    int32_t right_encoder;      /* Right encoder pulse count */
} EncoderRsp_t;

/** Odometry response (RSP_ODOMETRY) - sent periodically */
typedef struct __attribute__((packed)) {
    int16_t x_mm;               /* X position in mm */
    int16_t y_mm;               /* Y position in mm */
    int16_t theta_q100;         /* Orientation in 0.01 degrees */
    int16_t vx_mms;             /* Linear velocity in mm/s */
    int16_t vtheta_q100s;       /* Angular velocity in 0.01 deg/s */
} OdometryRsp_t;

/** Battery voltage response (RSP_BATTERY) */
typedef struct __attribute__((packed)) {
    uint16_t voltage_mv;        /* Battery voltage in mV */
} BatteryRsp_t;

/** IMU data response (RSP_IMU) */
typedef struct __attribute__((packed)) {
    int16_t ax;                 /* Accel X (m/s² × 100) */
    int16_t ay;                 /* Accel Y */
    int16_t az;                 /* Accel Z */
    int16_t gx;                 /* Gyro X (deg/s × 100) */
    int16_t gy;                 /* Gyro Y */
    int16_t gz;                 /* Gyro Z */
} ImuRsp_t;

/* ==================== Frame ==================== */

/** Maximum payload size (CMD + DATA + CRC) */
#define PROTOCOL_MAX_PAYLOAD     64

/** Raw frame buffer type */
typedef struct {
    uint8_t buffer[2 + 1 + PROTOCOL_MAX_PAYLOAD];  /* header(2) + LEN + payload */
    uint16_t len;                                   /* Total bytes received so far */
} FrameBuffer_t;

/* ==================== API ==================== */

/**
 * Pack a response frame into a byte buffer.
 * @param cmd     Response command byte
 * @param data    Pointer to data payload (can be NULL if data_len == 0)
 * @param data_len Length of data payload in bytes
 * @param out_buf Output buffer (must be at least data_len + 5 bytes)
 * @return Total frame length in bytes
 */
uint8_t Protocol_PackFrame(uint8_t cmd, const uint8_t *data, uint8_t data_len, uint8_t *out_buf);

/**
 * Feed a byte into the frame parser.
 * Call this for every received byte.
 * @param fb      Frame buffer state (persistent between calls)
 * @param byte    Received byte
 * @return true if a complete and valid frame has been parsed
 */
bool Protocol_FeedByte(FrameBuffer_t *fb, uint8_t byte);

/**
 * Get the parsed command from a completed frame.
 * Call only after Protocol_FeedByte returns true.
 */
uint8_t Protocol_GetCmd(const FrameBuffer_t *fb);

/**
 * Get a pointer to the data payload from a completed frame.
 */
const uint8_t* Protocol_GetData(const FrameBuffer_t *fb);

/**
 * Get the data length from a completed frame.
 */
uint8_t Protocol_GetDataLen(const FrameBuffer_t *fb);

/**
 * Reset the frame buffer state.
 */
void Protocol_ResetBuffer(FrameBuffer_t *fb);

#ifdef __cplusplus
}
#endif

#endif /* __PROTOCOL_H */
