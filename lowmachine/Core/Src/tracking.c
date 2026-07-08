#include "tracking.h"
#include <string.h>
#include <math.h>

Tracking_TypeDef tracking;

// ============ 内部变量 ============
static float base_speed_mm = 0;
static float turn_diff = 0;
static int last_state = 0;
static uint16_t lost_counter = 0;       // 脱线计时 (50Hz计数, 75=1.5秒)
#define LOST_TIMEOUT     75            // 脱线超时后停车 (1.5秒)
#define LOST_TURN_SPEED  50.0f         // 脱线时前进速度 mm/s

// 调试变量 (供 protocol.c 读取, 输出到上行帧)
int16_t tracking_debug_left_pwm = 0;
int16_t tracking_debug_right_pwm = 0;
int16_t tracking_debug_sensor_state = 0;
uint8_t tracking_debug_switch_press_count = 0;  // 开关有效按下计数

// ============ 传感器状态定义 (检测到黑线=0, 白地=1) ============
// 传感器从左到右: DH1 DH2 DH3 DH4
// sensor_state = DH1<<3 | DH2<<2 | DH3<<1 | DH4
typedef enum {
    STATE_CROSS         = 0x00,  // 0000 - 十字路口
    STATE_LEFT_90_A     = 0x01,  // 0001 - 左直角A
    STATE_LEFT_90_B     = 0x03,  // 0011 - 左直角B
    STATE_RIGHT_90_A    = 0x08,  // 1000 - 右直角A
    STATE_RIGHT_90_B    = 0x0C,  // 1100 - 右直角B
    STATE_LEFT_BIG      = 0x07,  // 0111 - 左大弯
    STATE_RIGHT_BIG     = 0x0E,  // 1110 - 右大弯
    STATE_LEFT_SMALL    = 0x0B,  // 1011 - 左微弯
    STATE_RIGHT_SMALL   = 0x0D,  // 1101 - 右微弯
    STATE_STRAIGHT      = 0x09,  // 1001 - 直行
    STATE_LOST          = 0x0F   // 1111 - 脱线
} SensorState_t;

// ============ 循迹参数 ============
#define TURN_90_ANGLE    100.0f  // 90度转弯速度差 (单侧, 总差=2×值)
#define TURN_MAX_ANGLE   70.0f   // 大转弯速度差
#define TURN_MID_ANGLE   45.0f   // 中转弯速度差(脱线时用)
#define TURN_MIN_ANGLE   20.0f   // 微转弯速度差
#define FORWARD_LIMIT    120.0f  // 前进限速阈值 (速度差>此值时前进速度降为0)

// ============ 读取传感器 ============
// 实测: 灯亮=检测到黑线=GPIO低电平, 灯灭=白地=GPIO高电平
// sensor[x]=1 表示检测到黑线
void Tracking_ReadSensors(void)
{
    tracking.sensor[0] = (HAL_GPIO_ReadPin(TRACK_DH1_PORT, TRACK_DH1_PIN) == GPIO_PIN_RESET) ? 1 : 0;
    tracking.sensor[1] = (HAL_GPIO_ReadPin(TRACK_DH2_PORT, TRACK_DH2_PIN) == GPIO_PIN_RESET) ? 1 : 0;
    tracking.sensor[2] = (HAL_GPIO_ReadPin(TRACK_DH3_PORT, TRACK_DH3_PIN) == GPIO_PIN_RESET) ? 1 : 0;
    tracking.sensor[3] = (HAL_GPIO_ReadPin(TRACK_DH4_PORT, TRACK_DH4_PIN) == GPIO_PIN_RESET) ? 1 : 0;
}

// ============ 循迹控制算法 (50Hz 调用) ============
void Tracking_Process(void)
{
    if (!tracking.enabled) return;

    uint8_t dh1 = (HAL_GPIO_ReadPin(TRACK_DH1_PORT, TRACK_DH1_PIN) == GPIO_PIN_RESET) ? 0 : 1;
    uint8_t dh2 = (HAL_GPIO_ReadPin(TRACK_DH2_PORT, TRACK_DH2_PIN) == GPIO_PIN_RESET) ? 0 : 1;
    uint8_t dh3 = (HAL_GPIO_ReadPin(TRACK_DH3_PORT, TRACK_DH3_PIN) == GPIO_PIN_RESET) ? 0 : 1;
    uint8_t dh4 = (HAL_GPIO_ReadPin(TRACK_DH4_PORT, TRACK_DH4_PIN) == GPIO_PIN_RESET) ? 0 : 1;

    tracking.sensor[0] = dh1 ? 0 : 1;
    tracking.sensor[1] = dh2 ? 0 : 1;
    tracking.sensor[2] = dh3 ? 0 : 1;
    tracking.sensor[3] = dh4 ? 0 : 1;

    int sensor_state = (dh1 << 3) | (dh2 << 2) | (dh3 << 1) | dh4;
    tracking_debug_sensor_state = sensor_state;

    // 脱线检测: 所有传感器都为白地
    if (sensor_state == STATE_LOST) {
        Motor_RawPWM(0, 0);
        return;
    }

    // 基础速度 (最低50mm/s)
    float base_speed_mm = (float)tracking.base_speed;
    if (base_speed_mm < 50) base_speed_mm = 50;

    // 直接根据传感器计算转向: 左传感器检测到黑线→左转, 右传感器检测到黑线→右转
    float turn_diff = 0;
    if (dh1 == 0) turn_diff += TURN_MAX_ANGLE;
    if (dh2 == 0) turn_diff += TURN_MIN_ANGLE;
    if (dh3 == 0) turn_diff -= TURN_MIN_ANGLE;
    if (dh4 == 0) turn_diff -= TURN_MAX_ANGLE;

    // 速度计算
    float left_motor_speed  = base_speed_mm - turn_diff;
    float right_motor_speed = base_speed_mm + turn_diff;

    // 限幅
    if (left_motor_speed < 0)  left_motor_speed = 0;
    if (right_motor_speed < 0) right_motor_speed = 0;

    tracking.left_speed  = (int16_t)left_motor_speed;
    tracking.right_speed = (int16_t)right_motor_speed;

    // 转换为 PWM (负值=前进)
    float speed_ratio = 1.0f;
    if (tracking.base_speed > 0) {
        speed_ratio = tracking.base_speed / 100.0f;
    }
    if (speed_ratio > 1.0f) speed_ratio = 1.0f;
    
    int16_t left_pwm  = -(int16_t)(left_motor_speed * speed_ratio);
    int16_t right_pwm = -(int16_t)(right_motor_speed * speed_ratio);
    
    if (left_pwm < -99)  left_pwm = -99;
    if (right_pwm < -99) right_pwm = -99;
    
    Motor_RawPWM(left_pwm, right_pwm);

    tracking_debug_left_pwm  = left_pwm;
    tracking_debug_right_pwm = right_pwm;
}

// ============ 初始化 ============
void Tracking_Init(void)
{
    memset(&tracking, 0, sizeof(tracking));
    tracking.base_speed = 0;
    base_speed_mm = 0;
    turn_diff = 0;
    last_state = STATE_STRAIGHT;
    lost_counter = 0;
}

// ============ 开启循迹 ============
void Tracking_Enable(int16_t speed_mm_s)
{
    if (speed_mm_s < 0) speed_mm_s = 0;
    if (speed_mm_s > TRACK_MAX_SPEED) speed_mm_s = TRACK_MAX_SPEED;

    tracking.enabled = 1;
    tracking.base_speed = speed_mm_s;
    last_state = STATE_STRAIGHT;
    turn_diff = 0;
    lost_counter = 0;
    
    // 设置循迹专用PID参数 (强增益, 快速响应)
    Motor_SetPID(&motor_left,  3.0f, 0.5f, 0.1f);
    Motor_SetPID(&motor_right, 3.0f, 0.5f, 0.1f);
}

// ============ 关闭循迹 ============
void Tracking_Disable(void)
{
    tracking.enabled = 0;
    tracking.left_speed = 0;
    tracking.right_speed = 0;
    turn_diff = 0;
    base_speed_mm = 0;
    
    // 恢复默认PID参数 (遥控用)
    Motor_SetPID(&motor_left,  0.5f, 0.1f, 0.02f);
    Motor_SetPID(&motor_right, 0.5f, 0.1f, 0.02f);
}

// ============ 检测物理开关 (50Hz 调用, 点动开关: 按下切换) ============
void Tracking_CheckSwitch(void)
{
    static uint8_t last_raw = 1;
    static uint32_t last_toggle_time = 0;
    static uint8_t first_press = 1;  // 上电后第一次按下立即响应
    
    // 开关闭合 = 低电平 = 0, 开关断开 = 高电平 = 1
    uint8_t raw = (HAL_GPIO_ReadPin(TRACK_SWITCH_PORT, TRACK_SWITCH_PIN) == GPIO_PIN_RESET) ? 0 : 1;
    
    // 检测下降沿（按下瞬间: 从断开1 → 闭合0）
    if (last_raw == 1 && raw == 0) {
        // 消抖：300ms内不重复触发, 但上电后第一次立即响应
        if (first_press || (HAL_GetTick() - last_toggle_time > 300)) {
            first_press = 0;
            tracking_debug_switch_press_count++;  // 调试计数
            if (tracking.enabled) {
                Tracking_Disable();
            } else {
                Tracking_Enable(TRACK_DEFAULT_SPEED);
            }
            last_toggle_time = HAL_GetTick();
        }
    }
    
    last_raw = raw;
}
