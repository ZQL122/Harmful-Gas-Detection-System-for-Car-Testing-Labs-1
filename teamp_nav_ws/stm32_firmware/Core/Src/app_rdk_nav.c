/**
 * @file    app_rdk_nav.c
 * @brief   Main RDK Navigation application logic
 *
 * This is the glue code that you add to your CubeMX-generated main.c.
 * It handles:
 *   1. Receiving RDK commands via USB CDC
 *   2. Controlling motors (speed PID)
 *   3. Reading encoders and computing odometry
 *   4. Sending odometry/encoder/battery data back to RDK
 *   5. Heartbeat monitoring (stop motors if RDK disconnects)
 */
#include "protocol.h"
#include "motor.h"
#include "odometry.h"
#include "main.h"
#include <string.h>
#include <stdio.h>

/* ==================== External Declarations ==================== */
/*
 * These are defined by CubeMX-generated usbd_cdc_if.c / usbd_cdc_if.h
 * You may need to adjust the function signatures.
 */
extern uint8_t CDC_Transmit_FS(uint8_t *Buf, uint16_t Len);
extern int8_t CDC_Receive_FS(uint8_t *Buf, uint32_t *Len);

/* ==================== App State ==================== */
static Odometry_t g_odometry;
static FrameBuffer_t g_rx_frame;
static uint32_t g_last_heartbeat_ms = 0;
static uint32_t g_last_odom_ms = 0;
static uint32_t g_last_encoder_ms = 0;
static uint32_t g_last_battery_ms = 0;
static uint32_t g_last_control_ms = 0;
static int32_t g_prev_left_enc = 0;
static int32_t g_prev_right_enc = 0;

/* ==================== Forward Declarations ==================== */
static void App_HandleCommand(uint8_t cmd, const uint8_t *data, uint8_t len);
static void App_SendOdometry(void);
static void App_SendEncoders(void);
static void App_SendBattery(void);
static void App_ControlLoop(void);
static uint16_t App_ReadBattery_mV(void);

/* ==================== Initialization ==================== */

void App_Init(void)
{
    Odometry_Init(&g_odometry);
    Protocol_ResetBuffer(&g_rx_frame);
    Motor_Init();
    
    g_last_heartbeat_ms = 0;
    g_last_odom_ms = 0;
    g_last_encoder_ms = 0;
    g_last_battery_ms = 0;
    g_last_control_ms = 0;
    g_prev_left_enc = 0;
    g_prev_right_enc = 0;
}

/* ==================== Main Loop Tick (call from main while(1)) ==================== */

void App_Tick(void)
{
    uint32_t now_ms = HAL_GetTick();
    
    /* --- 1. Control loop: PID update (50Hz) --- */
    if (now_ms - g_last_control_ms >= 1000 / CONTROL_LOOP_HZ) {
        g_last_control_ms = now_ms;
        App_ControlLoop();
    }
    
    /* --- 2. Publish odometry (50Hz) --- */
    if (now_ms - g_last_odom_ms >= 1000 / ODOM_PUBLISH_HZ) {
        g_last_odom_ms = now_ms;
        App_SendOdometry();
    }
    
    /* --- 3. Publish encoder raw data (10Hz) --- */
    if (now_ms - g_last_encoder_ms >= 100) {
        g_last_encoder_ms = now_ms;
        App_SendEncoders();
    }
    
    /* --- 4. Publish battery (1Hz) --- */
    if (now_ms - g_last_battery_ms >= 1000 / BATTERY_PUBLISH_HZ) {
        g_last_battery_ms = now_ms;
        App_SendBattery();
    }
    
    /* --- 5. Heartbeat timeout → emergency stop --- */
    if (g_last_heartbeat_ms > 0 && (now_ms - g_last_heartbeat_ms > HEARTBEAT_TIMEOUT_MS)) {
        Motor_StopAll();
        g_last_heartbeat_ms = now_ms;  /* avoid repeated stops */
    }
}

/* ==================== USB CDC Receive Callback ==================== */

/**
 * Call this from CDC_Receive_FS() callback in usbd_cdc_if.c.
 * 
 * In CubeMX generated usbd_cdc_if.c, find CDC_Receive_FS() and add:
 * 
 *   App_OnDataReceived(Buf, *Len);
 *   return (USBD_OK);
 */
void App_OnDataReceived(uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        if (Protocol_FeedByte(&g_rx_frame, data[i])) {
            /* Complete and valid frame received */
            uint8_t cmd = Protocol_GetCmd(&g_rx_frame);
            const uint8_t *payload = Protocol_GetData(&g_rx_frame);
            uint8_t payload_len = Protocol_GetDataLen(&g_rx_frame);
            
            App_HandleCommand(cmd, payload, payload_len);
        }
    }
}

/* ==================== Command Handler ==================== */

static void send_error(uint8_t err_code)
{
    uint8_t buf[8];
    uint8_t len = Protocol_PackFrame(RSP_ERROR, &err_code, 1, buf);
    CDC_Transmit_FS(buf, len);
}

static void App_HandleCommand(uint8_t cmd, const uint8_t *data, uint8_t len)
{
    switch (cmd) {
    case CMD_MOTOR_SPEED: {
        /* Set motor speeds */
        if (len < sizeof(MotorSpeedCmd_t)) {
            send_error(ERR_INVALID_CMD);
            return;
        }
        MotorSpeedCmd_t *speed = (MotorSpeedCmd_t *)data;
        Motor_SetSpeed(Motor_GetLeft(), speed->left_speed_mms);
        Motor_SetSpeed(Motor_GetRight(), speed->right_speed_mms);
        break;
    }
    
    case CMD_MOTOR_STOP:
        /* Emergency stop */
        Motor_StopAll();
        break;
    
    case CMD_SET_PID: {
        /* Set PID parameters */
        if (len < sizeof(PidParams_t)) {
            send_error(ERR_INVALID_CMD);
            return;
        }
        PidParams_t *pid = (PidParams_t *)data;
        Motor_t *left = Motor_GetLeft();
        Motor_t *right = Motor_GetRight();
        left->kp = pid->kp_left;  left->ki = pid->ki_left;  left->kd = pid->kd_left;
        right->kp = pid->kp_right; right->ki = pid->ki_right; right->kd = pid->kd_right;
        break;
    }
    
    case CMD_RESET_ODOM:
        /* Reset odometry */
        Odometry_Reset(&g_odometry);
        Motor_ResetEncoder(Motor_GetLeft());
        Motor_ResetEncoder(Motor_GetRight());
        break;
    
    case CMD_PING: {
        /* Heartbeat ping → respond with pong */
        g_last_heartbeat_ms = HAL_GetTick();
        uint8_t status = 0x00;
        uint8_t buf[8];
        uint8_t flen = Protocol_PackFrame(RSP_PONG, &status, 1, buf);
        CDC_Transmit_FS(buf, flen);
        break;
    }
    
    default:
        send_error(ERR_INVALID_CMD);
        break;
    }
}

/* ==================== Data Senders ==================== */

static void App_SendOdometry(void)
{
    uint8_t buf[32];
    OdometryRsp_t rsp;
    
    /* Convert float to protocol format */
    rsp.x_mm = (int16_t)g_odometry.x_mm;
    rsp.y_mm = (int16_t)g_odometry.y_mm;
    rsp.theta_q100 = (int16_t)(g_odometry.theta_rad * 18000.0f / 3.14159f);  /* rad → 0.01° */
    rsp.vx_mms = (int16_t)g_odometry.vx_mms;
    rsp.vtheta_q100s = (int16_t)(g_odometry.vtheta_rads * 18000.0f / 3.14159f);
    
    uint8_t flen = Protocol_PackFrame(RSP_ODOMETRY, (uint8_t *)&rsp, sizeof(rsp), buf);
    CDC_Transmit_FS(buf, flen);
}

static void App_SendEncoders(void)
{
    uint8_t buf[16];
    EncoderRsp_t rsp;
    rsp.left_encoder = Motor_GetEncoder(Motor_GetLeft());
    rsp.right_encoder = Motor_GetEncoder(Motor_GetRight());
    
    uint8_t flen = Protocol_PackFrame(RSP_ENCODER, (uint8_t *)&rsp, sizeof(rsp), buf);
    CDC_Transmit_FS(buf, flen);
}

static void App_SendBattery(void)
{
    uint8_t buf[16];
    BatteryRsp_t rsp;
    rsp.voltage_mv = App_ReadBattery_mV();
    
    uint8_t flen = Protocol_PackFrame(RSP_BATTERY, (uint8_t *)&rsp, sizeof(rsp), buf);
    CDC_Transmit_FS(buf, flen);
}

static uint16_t App_ReadBattery_mV(void)
{
    /*
     * Read battery voltage via ADC.
     * Placeholder - implement based on your voltage divider circuit.
     *
     * Uncomment + adapt once your CubeMX ADC channel is configured:
     *
     * extern ADC_HandleTypeDef hadc1;
     * HAL_ADC_Start(&hadc1);
     * if (HAL_ADC_PollForConversion(&hadc1, 10) == HAL_OK) {
     *     uint32_t adc_val = HAL_ADC_GetValue(&hadc1);
     *     // For a 11:1 divider on a 3.3V ADC ref: voltage_mv = adc_val * 3300 * 11 / 4096
     *     // (Replace 11 with your actual divider ratio.)
     *     return (uint16_t)((adc_val * 3300U * 11U) / 4096U);
     * }
     * HAL_ADC_Stop(&hadc1);
     */
    return 0;  /* TODO: wire to real ADC channel */
}

/* ==================== Control Loop ==================== */

static void App_ControlLoop(void)
{
    int32_t left_enc = Motor_GetEncoder(Motor_GetLeft());
    int32_t right_enc = Motor_GetEncoder(Motor_GetRight());
    
    /* Calculate delta ticks since last read */
    int32_t delta_left = left_enc - g_prev_left_enc;
    int32_t delta_right = right_enc - g_prev_right_enc;
    g_prev_left_enc = left_enc;
    g_prev_right_enc = right_enc;
    
    /* Convert ticks to mm traveled */
    float mm_left = (float)delta_left / ROBOT_TICKS_PER_MM;
    float mm_right = (float)delta_right / ROBOT_TICKS_PER_MM;
    
    /* Update odometry */
    float dt = 1.0f / CONTROL_LOOP_HZ;
    Odometry_Update(&g_odometry, mm_left, mm_right, ROBOT_WHEEL_BASE_MM, dt);
    
    /* Update motor PID */
    Motor_PidUpdate(Motor_GetLeft());
    Motor_PidUpdate(Motor_GetRight());
}
