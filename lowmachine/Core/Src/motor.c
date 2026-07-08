#include "motor.h"

// 全局变量定义
Motor_TypeDef motor_left;
Motor_TypeDef motor_right;
Odometry_TypeDef odom;

// 引用CubeMX生成的外部定时器句柄
extern TIM_HandleTypeDef htim1;   // 右电机PWM (PE13/PE14, C30D Motor_B)
extern TIM_HandleTypeDef htim9;   // 左电机PWM (PE5/PE6, C30D Motor_C)
extern TIM_HandleTypeDef htim3;   // 右编码器 (PB4/PB5, C30D Motor B)
extern TIM_HandleTypeDef htim5;   // 左编码器 (PA0/PA1, C30D Motor C)

static void Motor_InitOne(Motor_TypeDef *motor)
{
    motor->raw_counter = (uint16_t)__HAL_TIM_GET_COUNTER(motor->htim_encoder);
    motor->raw_prev = (uint16_t)__HAL_TIM_GET_COUNTER(motor->htim_encoder);
    motor->encoder_count = 0;
    motor->encoder_delta = 0;
    motor->target_speed = 0;
    motor->current_pwm = 0;
    motor->last_pwm = 0;
    motor->filtered_speed = 0;
    motor->pid_enable = 1;     // 默认PID开启
    motor->pid.Kp = 0.5f;
    motor->pid.Ki = 0.1f;
    motor->pid.Kd = 0.02f;
    motor->pid.integral = 0;
    motor->pid.last_error = 0;
    motor->pid.last_measure = 0;
    motor->pid.output = 0;
    motor->pid.max_output = 99;
    motor->pid.min_output = -99;
}

void Motor_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    GPIO_InitStruct.Pin = MOTOR_POWER_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_PULLUP;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(MOTOR_POWER_PORT, &GPIO_InitStruct);
    HAL_GPIO_WritePin(MOTOR_POWER_PORT, MOTOR_POWER_PIN, GPIO_PIN_SET);

    // 左电机 (C30D Motor_C: TIM9_CH1=PE5, TIM9_CH2=PE6, 编码器TIM5=PA0/PA1)
    motor_left.htim_pwm = &htim9;
    motor_left.channel_a = TIM_CHANNEL_1;
    motor_left.channel_b = TIM_CHANNEL_2;
    motor_left.htim_encoder = &htim5;
    motor_left.encoder_dir = ENCODER_DIR_LEFT;

    // 右电机 (C30D Motor_B: TIM1_CH3=PE13, TIM1_CH4=PE14, 编码器TIM3=PB4/PB5)
    motor_right.htim_pwm = &htim1;
    motor_right.channel_a = TIM_CHANNEL_3;
    motor_right.channel_b = TIM_CHANNEL_4;
    motor_right.htim_encoder = &htim3;
    motor_right.encoder_dir = ENCODER_DIR_RIGHT;

    // 启动编码器
    HAL_TIM_Encoder_Start(motor_left.htim_encoder, TIM_CHANNEL_ALL);
    HAL_TIM_Encoder_Start(motor_right.htim_encoder, TIM_CHANNEL_ALL);

    // 启动PWM
    HAL_TIM_PWM_Start(motor_left.htim_pwm, motor_left.channel_a);
    HAL_TIM_PWM_Start(motor_left.htim_pwm, motor_left.channel_b);
    HAL_TIM_PWM_Start(motor_right.htim_pwm, motor_right.channel_a);
    HAL_TIM_PWM_Start(motor_right.htim_pwm, motor_right.channel_b);

    // 先初始化结构体确保所有变量有确定值, 再设置PWM为0
    Motor_InitOne(&motor_left);
    Motor_InitOne(&motor_right);

    // 确保初始 PWM 为 0 (防止启动时电机意外转动)
    // 连续设置两次确保生效
    Motor_SetPWM(&motor_left, 0);
    Motor_SetPWM(&motor_right, 0);
    HAL_Delay(5);
    Motor_SetPWM(&motor_left, 0);
    Motor_SetPWM(&motor_right, 0);

    // 初始化里程计
    Odometry_Reset();
}

// 设置PWM（带变化率限制，防突变；正转：A通道PWM，B通道0；反转：A通道0，B通道PWM）
void Motor_SetPWM(Motor_TypeDef *motor, int16_t pwm)
{
    // 变化率限制: 每周期最多变 PWM_SLEW_RATE
    int16_t delta = pwm - motor->last_pwm;
    if (delta > PWM_SLEW_RATE)  pwm = motor->last_pwm + PWM_SLEW_RATE;
    if (delta < -PWM_SLEW_RATE) pwm = motor->last_pwm - PWM_SLEW_RATE;

    motor->last_pwm = pwm;
    motor->current_pwm = pwm;

    if (pwm > 0) {
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_a, pwm);
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_b, 0);
    } else if (pwm < 0) {
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_a, 0);
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_b, -pwm);
    } else {
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_a, 0);
        __HAL_TIM_SET_COMPARE(motor->htim_pwm, motor->channel_b, 0);
    }
}

// 设置目标速度
void Motor_SetSpeed(Motor_TypeDef *motor, int16_t speed_mm_s)
{
    motor->pid_enable = 1;
    motor->target_speed = speed_mm_s;
    // 目标速度归零时清积分, 防止释放后冲
    if (speed_mm_s == 0) {
        motor->pid.integral = 0;
        motor->pid.last_error = 0;
        motor->pid.last_measure = motor->filtered_speed;
    }
}

// 停止单个电机
void Motor_Stop(Motor_TypeDef *motor)
{
    motor->target_speed = 0;
    motor->filtered_speed = 0;
    Motor_SetPWM(motor, 0);
    motor->pid_enable = 0;
    motor->pid.integral = 0;
    motor->pid.last_error = 0;
    motor->pid.last_measure = 0;
}

// 急停
void Motor_EmergencyStop(void)
{
    Motor_Stop(&motor_left);
    Motor_Stop(&motor_right);
}

// ===== 核心修复: 编码器读取 16-bit 回卷安全 + 方向校准 =====
void Motor_UpdateEncoder(Motor_TypeDef *motor)
{
    uint16_t raw_now = (uint16_t)__HAL_TIM_GET_COUNTER(motor->htim_encoder);

    motor->raw_counter = raw_now;    // <诊断: 记录原始 CNT 值

    // uint16 减法 → 转 int16 自动处理回卷:
    //   例: 0 - 1 = 65535 → (int16_t)65535 = -1 ✓
    //   例: 65535 - 1 = 65534 → (int16_t)65534 = -2 ✓
    int32_t delta = (int32_t)((int16_t)(raw_now - motor->raw_prev));

    motor->raw_prev = raw_now;
    motor->encoder_delta = delta * motor->encoder_dir;
    motor->encoder_count += motor->encoder_delta;
}

// ===== PID速度控制 (滤波+死区+D-on-measurement+反积分饱和) =====
void Motor_PIDControl(Motor_TypeDef *motor)
{
    if (!motor->pid_enable) return;

    // 1. 原始速度 = encoder_delta × mm/脉冲 × 频率(50Hz)
    float raw_speed = motor->encoder_delta * MM_PER_PULSE * 50.0f;

    // 2. 一阶低通滤波: filtered = α·raw + (1-α)·old
    motor->filtered_speed = SPEED_FILTER_ALPHA * raw_speed
                          + (1.0f - SPEED_FILTER_ALPHA) * motor->filtered_speed;

    // 3. 死区: 只对编码器低速抖动做滤波, 不对命令 target 做死区
    //    否则 ±17.5 mm/s 的小速度命令会被错误置零
    //    (之前 effective_target == 0 的提前返回已经能处理"真正要停止"的情况)
    int16_t effective_target = motor->target_speed;
    // 不再在这里做死区处理

    // ⭐ 关键修复: 目标速度为0时, 不做PID控制, 直接输出0 PWM
    //    防止"推车时 PID 认为有误差 → 反向补偿 → 越推越跑"
    if (effective_target == 0) {
        // 清零所有 PID 状态
        motor->pid.integral = 0;
        motor->pid.last_error = 0;
        motor->pid.last_measure = 0;
        motor->pid.output = 0;
        Motor_SetPWM(motor, 0);
        return;
    }

    float error = effective_target - motor->filtered_speed;

    // 4. P 项
    float p_out = motor->pid.Kp * error;

    // 5. I 项 (带反积分饱和: 输出饱和时不继续积分)
    motor->pid.integral += error;
    float i_limit = 150.0f;
    if (motor->pid.integral > i_limit)  motor->pid.integral = i_limit;
    if (motor->pid.integral < -i_limit) motor->pid.integral = -i_limit;
    float i_out = motor->pid.Ki * motor->pid.integral;

    // 6. D 项 — D-on-measurement (微分加在测量值上, 避免setpoint突变冲击)
    float d_out = -motor->pid.Kd * (motor->filtered_speed - motor->pid.last_measure);

    motor->pid.last_error = error;
    motor->pid.last_measure = motor->filtered_speed;

    // 7. 合成 + 输出限幅
    motor->pid.output = p_out + i_out + d_out;
    if (motor->pid.output > motor->pid.max_output)
        motor->pid.output = motor->pid.max_output;
    if (motor->pid.output < motor->pid.min_output)
        motor->pid.output = motor->pid.min_output;

    // 8. 启动辅助: 仅在目标非零且实际速度接近0时, 施加最小PWM帮助克服静摩擦
    //    轮子转起来后(filtered_speed > 阈值) 让PID自然工作, 不强制最小PWM
    if (effective_target != 0) {
        float abs_speed = motor->filtered_speed;
        if (abs_speed < 0) abs_speed = -abs_speed;
        // 启动阶段: 实际速度很低且PID输出方向与目标方向一致时, 补到最小PWM
        if (abs_speed < 20.0f) {
            if (motor->pid.output > 0 && motor->pid.output < 30) {
                motor->pid.output = 30;
            }
            if (motor->pid.output < 0 && motor->pid.output > -30) {
                motor->pid.output = -30;
            }
        }
    }

    // 8. 反积分饱和: 输出饱和时钳制积分项, 防止 windup
    if (motor->pid.output == motor->pid.max_output && motor->pid.Ki > 0.001f) {
        motor->pid.integral = (motor->pid.max_output - p_out - d_out) / motor->pid.Ki;
        if (motor->pid.integral > i_limit)  motor->pid.integral = i_limit;
        if (motor->pid.integral < -i_limit) motor->pid.integral = -i_limit;
    }
    if (motor->pid.output == motor->pid.min_output && motor->pid.Ki > 0.001f) {
        motor->pid.integral = (motor->pid.min_output - p_out - d_out) / motor->pid.Ki;
        if (motor->pid.integral > i_limit)  motor->pid.integral = i_limit;
        if (motor->pid.integral < -i_limit) motor->pid.integral = -i_limit;
    }

    // 9. 设置PWM (内部已带变化率限制)
    Motor_SetPWM(motor, (int16_t)motor->pid.output);
}

// 设置PID参数
void Motor_SetPID(Motor_TypeDef *motor, float kp, float ki, float kd)
{
    motor->pid.Kp = kp;
    motor->pid.Ki = ki;
    motor->pid.Kd = kd;
    motor->pid_enable = 1;
    motor->pid.integral = 0;
    motor->pid.last_error = 0;
    motor->pid.last_measure = motor->filtered_speed;
}

void Motor_RawPWM(int16_t left_pwm, int16_t right_pwm)
{
    // 绕过变化率限制: 直接同步 last_pwm 为目标值
    motor_left.last_pwm = left_pwm;
    motor_right.last_pwm = right_pwm;
    Motor_SetPWM(&motor_left, left_pwm);
    Motor_SetPWM(&motor_right, right_pwm);
    motor_left.target_speed = 0;
    motor_right.target_speed = 0;
    motor_left.filtered_speed = 0;
    motor_right.filtered_speed = 0;
    motor_left.pid_enable = 0;
    motor_right.pid_enable = 0;
    motor_left.pid.integral = 0;
    motor_left.pid.last_error = 0;
    motor_left.pid.last_measure = 0;
    motor_right.pid.integral = 0;
    motor_right.pid.last_error = 0;
    motor_right.pid.last_measure = 0;
}

// ===== 里程计更新 (累计编码器 + 速度低通滤波) =====
void Odometry_Update(void)
{
    int32_t delta_left  = motor_left.encoder_count  - odom.last_left_count;
    int32_t delta_right = motor_right.encoder_count - odom.last_right_count;

    odom.last_left_count  = motor_left.encoder_count;
    odom.last_right_count = motor_right.encoder_count;

    // 转换为距离 mm
    float d_left  = delta_left  * MM_PER_PULSE;
    float d_right = delta_right * MM_PER_PULSE;
    float d_center = (d_left + d_right) / 2.0f;
    float d_theta  = (d_right - d_left) / WHEEL_BASE;

    // 更新位置
    odom.x += d_center * cosf(odom.theta + d_theta / 2.0f);
    odom.y += d_center * sinf(odom.theta + d_theta / 2.0f);
    odom.theta += d_theta;

    // 角度归一化
    while (odom.theta >  M_PI) odom.theta -= 2.0f * M_PI;
    while (odom.theta < -M_PI) odom.theta += 2.0f * M_PI;

    // 瞬时速度 (20Hz)
    float raw_vx     = d_center * 20.0f;
    float raw_vtheta = d_theta  * 20.0f;

    // 低通滤波 odom 速度 (用更大的α让odom更平滑)
    odom.filtered_vx     = 0.15f * raw_vx     + 0.85f * odom.filtered_vx;
    odom.filtered_vtheta = 0.15f * raw_vtheta + 0.85f * odom.filtered_vtheta;

    odom.vx     = odom.filtered_vx;
    odom.vtheta = odom.filtered_vtheta;
}

// 里程计归零
void Odometry_Reset(void)
{
    odom.x = 0;
    odom.y = 0;
    odom.theta = 0;
    odom.vx = 0;
    odom.vtheta = 0;
    odom.filtered_vx = 0;
    odom.filtered_vtheta = 0;
    odom.last_left_count  = motor_left.encoder_count;
    odom.last_right_count = motor_right.encoder_count;
}

// ===== 速度异常检测, 超阈值自动急停 =====
uint8_t Motor_SpeedFaultCheck(void)
{
    float abs_vx = odom.vx;
    if (abs_vx < 0) abs_vx = -abs_vx;
    float abs_vt = odom.vtheta;
    if (abs_vt < 0) abs_vt = -abs_vt;

    if (abs_vx > SPEED_FAULT_LIMIT || abs_vt > SPEED_FAULT_LIMIT) {
        Motor_EmergencyStop();
        return 1;  // 故障
    }
    return 0;  // 正常
}