#include "protocol.h"
#include "motor.h"
#include "imu.h"
#include "air.h"
#include "tracking.h"

// ============ USART3 句柄 ============
extern UART_HandleTypeDef huart3;

// ============ 全局变量 ============
SEND_DATA Send_Data;
RECEIVE_DATA Receive_Data;

// ============ 调试统计 ============
uint32_t debug_rx_bytes_total = 0;
uint32_t debug_rx_frames_total = 0;
uint32_t debug_rx_checksum_errors = 0;
uint32_t debug_rx_tail_errors = 0;
uint8_t  debug_last_rx_frame[11] = {0};

uint32_t debug_systick_count = 0;
uint32_t debug_control_50hz_count = 0;
uint32_t debug_odom_20hz_count = 0;

// ============ 接收状态机 ============
static unsigned char rx_count = 0;
static unsigned char rx_frame_ready = 0;

// 命令丢失计数 (用于指令超时检测, 50Hz计数, 100=2秒超时)
#define CMD_TIMEOUT_MAX  100
static uint16_t cmd_lost_count = 0;

// 目标速度 (三轴, m/s)
float Move_X = 0, Move_Y = 0, Move_Z = 0;

// ============ 初始化 ============
void Protocol_Init(void)
{
    rx_count = 0;
    rx_frame_ready = 0;
    cmd_lost_count = 0;
    Move_X = 0;
    Move_Y = 0;
    Move_Z = 0;
    memset(&Send_Data, 0, sizeof(SEND_DATA));
    memset(&Receive_Data, 0, sizeof(RECEIVE_DATA));
    // 初始化调试统计
    debug_rx_bytes_total = 0;
    debug_rx_frames_total = 0;
    debug_rx_checksum_errors = 0;
    debug_rx_tail_errors = 0;
    memset(debug_last_rx_frame, 0, 11);
    debug_systick_count = 0;
    debug_control_50hz_count = 0;
    debug_odom_20hz_count = 0;
}

// ============ XOR 校验 ============
// Mode: 0=对接收数据校验, 1=对发送数据校验
unsigned char Check_Sum(unsigned char Count_Number, unsigned char Mode)
{
    unsigned char check_sum = 0, k;

    if (Mode == 1) {
        // 对发送数据校验
        for (k = 0; k < Count_Number; k++) {
            check_sum = check_sum ^ Send_Data.buffer[k];
        }
    } else {
        // 对接收数据校验
        for (k = 0; k < Count_Number; k++) {
            check_sum = check_sum ^ Receive_Data.buffer[k];
        }
    }
    return check_sum;
}

// ============ 高低8位合成速度 (mm/s → m/s) ============
float XYZ_Target_Speed_transition(unsigned char High, unsigned char Low)
{
    short transition;
    transition = ((High << 8) + Low);
    return transition / 1000.0f + (transition % 1000) * 0.001f;
}

// ============ UART 中断字节解析 (状态机) ============
// 在 HAL_UART_RxCpltCallback 中调用
void Protocol_ParseByte(unsigned char byte)
{
    static unsigned char frame_buf[RECEIVE_DATA_SIZE];
    static unsigned char count = 0;

    debug_rx_bytes_total++;  // 统计接收到的所有字节

    // 填充数组, 确保第一个数据为 FRAME_HEADER
    if (byte == FRAME_HEADER || count > 0) {
        frame_buf[count] = byte;
        count++;
    } else {
        count = 0;
    }

    // 收满 11 字节, 验证帧
    if (count == RECEIVE_DATA_SIZE) {
        count = 0;

        // 保存最后接收的帧用于调试
        memcpy(debug_last_rx_frame, frame_buf, RECEIVE_DATA_SIZE);

        // 验证帧尾
        if (frame_buf[10] != FRAME_TAIL) {
            debug_rx_tail_errors++;
            return;
        }

        // 复制到全局接收缓冲区
        memcpy(Receive_Data.buffer, frame_buf, RECEIVE_DATA_SIZE);

        // XOR 校验: 对 byte[0]~byte[8] 计算, 与 byte[9] 比较
        unsigned char check = 0;
        for (int i = 0; i < 9; i++) {
            check ^= Receive_Data.buffer[i];
        }
        if (check != Receive_Data.buffer[9]) {
            debug_rx_checksum_errors++;
            return;
        }

        // 校验通过, 标记帧就绪
        debug_rx_frames_total++;
        rx_frame_ready = 1;
    }
}

// ============ 处理收到的控制帧 ============
void Protocol_ProcessFrame(void)
{
    if (!rx_frame_ready) return;
    rx_frame_ready = 0;

    unsigned char type = Receive_Data.buffer[1];

    if (type == TYPE_NORMAL) {
        // ===== 普通运动控制 =====
        // 手册: 发 0x00 自动关闭循迹
        if (tracking.enabled) {
            Tracking_Disable();
        }

        cmd_lost_count = 0;  // 清除超时计数

        // byte 2-3 = X_speed (mm/s, 有符号, 上位机已取负)
        // byte 4-5 = Y_speed (mm/s, 保留=0)
        // byte 6-7 = Z_speed (deg/s × 1000, 有符号)
        Move_X = XYZ_Target_Speed_transition(
            Receive_Data.buffer[2], Receive_Data.buffer[3]);
        Move_Y = XYZ_Target_Speed_transition(
            Receive_Data.buffer[4], Receive_Data.buffer[5]);

        short z_raw = (short)((Receive_Data.buffer[6] << 8) | Receive_Data.buffer[7]);
        float z_deg_s = z_raw / 1000.0f;
        Move_Z = z_deg_s * 3.14159265f / 180.0f;

        // 差速分解: v_left = Vx - Vz*(W/2), v_right = Vx + Vz*(W/2)
        float half_base_m = (WHEEL_BASE / 1000.0f) / 2.0f;
        float left_speed_ms  = Move_X - Move_Z * half_base_m;
        float right_speed_ms = Move_X + Move_Z * half_base_m;

        int16_t left_mm_s  = (int16_t)(left_speed_ms  * 1000.0f);
        int16_t right_mm_s = (int16_t)(right_speed_ms * 1000.0f);

        Motor_SetSpeed(&motor_left,  left_mm_s);
        Motor_SetSpeed(&motor_right, right_mm_s);

        // 转向时强制PWM驱动 (跳过PID)
        if (left_mm_s * right_mm_s < 0) {
            if (left_mm_s < 0 && right_mm_s > 0) {
                Motor_SetPWM(&motor_left,  -90);
                Motor_SetPWM(&motor_right,  90);
            } else if (left_mm_s > 0 && right_mm_s < 0) {
                Motor_SetPWM(&motor_left,   90);
                Motor_SetPWM(&motor_right, -90);
            }
            motor_left.pid_enable = 0;
            motor_right.pid_enable = 0;
        } else {
            motor_left.pid_enable = 1;
            motor_right.pid_enable = 1;
        }
    }
    else if (type == TYPE_TRACKING_ON) {
        // ===== 循迹开启 =====
        // data[2:3] = speed_H speed_L (uint16 BE, mm/s)
        uint16_t speed_mm_s = ((uint16_t)Receive_Data.buffer[2] << 8) | Receive_Data.buffer[3];
        Tracking_Enable((int16_t)speed_mm_s);
    }
    else if (type == TYPE_TRACKING_OFF) {
        // ===== 循迹关闭 =====
        Tracking_Disable();
    }
    // 其他类型 (回充/IP) 暂不支持, 忽略
}

// ============ 数据组装: 构建 24 字节发送帧 ============
void data_transition(void)
{
    Send_Data.Sensor_Str.Frame_Header = FRAME_HEADER;
    Send_Data.Sensor_Str.Frame_Tail   = FRAME_TAIL;

    // ===== 差速小车运动学: 编码器速度 → 三轴速度 =====
    float left_ms  = motor_left.filtered_speed / 1000.0f;
    float right_ms = motor_right.filtered_speed / 1000.0f;

    // X_speed = (left+right)/2 * 1000 → mm/s
    Send_Data.Sensor_Str.X_speed = (short)(((left_ms + right_ms) / 2.0f) * 1000.0f);
    Send_Data.Sensor_Str.Y_speed = 0;
    // Z_speed = (right-left)/Wheel_spacing → rad/s
    // 标准协议单位是 deg/s × 1000, 所以 × 180/π × 1000
    float z_rad_s = (right_ms - left_ms) / (WHEEL_BASE / 1000.0f);
    Send_Data.Sensor_Str.Z_speed = (short)(z_rad_s * 180.0f / 3.14159265f * 1000.0f);

    // ===== 编码器计数 (byte 8-11) =====
    // byte 8-9: 左轮编码器累计 (高8位在前)
    Send_Data.buffer[8]  = (unsigned char)(motor_left.encoder_count >> 8);
    Send_Data.buffer[9]  = (unsigned char)(motor_left.encoder_count & 0xFF);
    // byte 10-11: 右轮编码器累计 (高8位在前)
    Send_Data.buffer[10] = (unsigned char)(motor_right.encoder_count >> 8);
    Send_Data.buffer[11] = (unsigned char)(motor_right.encoder_count & 0xFF);

    // ===== IMU 数据 (byte 12-17) =====
    // ax: byte 12-13
    Send_Data.buffer[12] = (unsigned char)(imu_data.ax >> 8);
    Send_Data.buffer[13] = (unsigned char)(imu_data.ax & 0xFF);
    // ay: byte 14-15
    Send_Data.buffer[14] = (unsigned char)(imu_data.ay >> 8);
    Send_Data.buffer[15] = (unsigned char)(imu_data.ay & 0xFF);
    // gz: byte 16-17
    Send_Data.buffer[16] = (unsigned char)(imu_data.gz >> 8);
    Send_Data.buffer[17] = (unsigned char)(imu_data.gz & 0xFF);

    // ===== 填充 buffer (24字节) =====
    Send_Data.buffer[0]  = Send_Data.Sensor_Str.Frame_Header;  // 帧头

    // byte1: bit4=循迹开关(1=开), bits3-0=DH4-DH1传感器(1=检测到黑线)
    // 实测: 灯亮=检测到黑线=GPIO低电平
    Send_Data.buffer[1] = 0;
    if (tracking.enabled) Send_Data.buffer[1] |= 0x10;
    if (HAL_GPIO_ReadPin(TRACK_DH1_PORT, TRACK_DH1_PIN) == GPIO_PIN_RESET) Send_Data.buffer[1] |= 0x01;
    if (HAL_GPIO_ReadPin(TRACK_DH2_PORT, TRACK_DH2_PIN) == GPIO_PIN_RESET) Send_Data.buffer[1] |= 0x02;
    if (HAL_GPIO_ReadPin(TRACK_DH3_PORT, TRACK_DH3_PIN) == GPIO_PIN_RESET) Send_Data.buffer[1] |= 0x04;
    if (HAL_GPIO_ReadPin(TRACK_DH4_PORT, TRACK_DH4_PIN) == GPIO_PIN_RESET) Send_Data.buffer[1] |= 0x08;

    // X 速度  高8 + 低8
    Send_Data.buffer[2]  = (unsigned char)(Send_Data.Sensor_Str.X_speed >> 8);
    Send_Data.buffer[3]  = (unsigned char)(Send_Data.Sensor_Str.X_speed);

    // Y 速度
    Send_Data.buffer[4]  = (unsigned char)(Send_Data.Sensor_Str.Y_speed >> 8);
    Send_Data.buffer[5]  = (unsigned char)(Send_Data.Sensor_Str.Y_speed);

    // Z 速度
    Send_Data.buffer[6]  = (unsigned char)(Send_Data.Sensor_Str.Z_speed >> 8);
    Send_Data.buffer[7]  = (unsigned char)(Send_Data.Sensor_Str.Z_speed);

    // byte 18: 循迹开关状态 (0x01=开启, 0x00=关闭)
    Send_Data.buffer[18] = tracking.enabled ? 0x01 : 0x00;
    
    // byte 19: 开关有效按下计数 (每次按下+1, 用于确认点动模式是否生效)
    extern uint8_t tracking_debug_switch_press_count;
    Send_Data.buffer[19] = tracking_debug_switch_press_count;
    
    // byte 20-21: 左右电机实际 PWM (有符号, 补码表示)
    Send_Data.buffer[20] = (unsigned char)(motor_left.current_pwm & 0xFF);
    Send_Data.buffer[21] = (unsigned char)(motor_right.current_pwm & 0xFF);

    // XOR 校验 (对 byte[0]~byte[21] 做异或)
    unsigned char check = 0;
    for (int i = 0; i < 22; i++) {
        check ^= Send_Data.buffer[i];
    }
    Send_Data.buffer[22] = check;

    // 帧尾
    Send_Data.buffer[23] = Send_Data.Sensor_Str.Frame_Tail;
}

// ============ USART3 发送 24 字节帧 ============
// 使用 HAL 标准阻塞发送: 最简单最稳定, 不依赖寄存器位操作
// 波特率 115200, 24 字节 ≈ 2.1 ms, 20 Hz 完全足够
void USART3_SEND(void)
{
    // 组装数据到 Send_Data.buffer[0..23]
    data_transition();

    // HAL 标准阻塞发送:
    //   &huart3     已在 MX_USART3_UART_Init 配置好 (PD8-TX, PD9-RX, 115200-8-N-1)
    //   buffer      24 字节数据
    //   100ms 超时  远大于实际发送时间 (≈2ms), 避免卡死
    HAL_UART_Transmit(&huart3, (uint8_t *)Send_Data.buffer, SEND_DATA_SIZE, 100);
}

// ============ 指令超时保护 ============
void Protocol_IncCmdLost(void)
{
    if (cmd_lost_count < CMD_TIMEOUT_MAX + 10) {
        cmd_lost_count++;
    }
}

uint8_t Protocol_IsCmdTimeout(void)
{
    return (cmd_lost_count >= CMD_TIMEOUT_MAX) ? 1 : 0;
}