/**
 * @file    main.c
 * @brief   底盘固件 - 编码器回传 + 电机控制 + Ping/Pong
 *
 * 修正记录：
 *   v1.1 - 2026-05-13
 *     - 修复 parse_frame 字节序 (大端 → 小端)
 *     - 主循环增加 HAL_Delay(10)，控制帧率 ~100Hz
 *     - TIM4 改为纯 PWM（不冲突编码器模式）
 */
#include "main.h"
#include <string.h>

TIM_HandleTypeDef htim1;
TIM_HandleTypeDef htim2;
TIM_HandleTypeDef htim3;  /* 编码器用 */
TIM_HandleTypeDef htim4;  /* PWM 左电机 */

UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;

int32_t enc_left = 0, enc_right = 0;
uint8_t rx_buf[1];
uint8_t frame_buf[32];
uint8_t frame_idx = 0;

void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_TIM1_Init(void);     /* PWM 右电机 */
static void MX_TIM2_Init(void);     /* 编码器左 */
static void MX_TIM3_Init(void);     /* 编码器右 */
static void MX_TIM4_Init(void);     /* PWM 左电机 */
static void MX_USART1_UART_Init(void);

void Read_Encoders(void);
void MotorLeft(int16_t speed);
void MotorRight(int16_t speed);
void parse_frame(uint8_t *buf);
void send_frame(uint8_t cmd, uint8_t *data, uint8_t len);

int main(void)
{
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_TIM1_Init();
    MX_TIM2_Init();
    MX_TIM3_Init();
    MX_TIM4_Init();
    MX_USART1_UART_Init();

    // 开启 PWM
    HAL_TIM_PWM_Start(&htim4, TIM_CHANNEL_3);   // 左电机
    HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_1);   // 右电机

    // 开启编码器模式计数
    HAL_TIM_Encoder_Start(&htim2, TIM_CHANNEL_ALL);   // 左编码器
    HAL_TIM_Encoder_Start(&htim3, TIM_CHANNEL_ALL);   // 右编码器

    // 开启串口接收中断（单字节）
    HAL_UART_Receive_IT(&huart1, rx_buf, 1);

    while (1)
    {
        // 读取编码器当前脉冲增量
        Read_Encoders();

        // 打包编码器数据帧 (int32 × 2, 小端)
        uint8_t enc_data[8];
        enc_data[0] =  enc_left        & 0xFF;
        enc_data[1] = (enc_left >> 8)  & 0xFF;
        enc_data[2] = (enc_left >> 16) & 0xFF;
        enc_data[3] = (enc_left >> 24) & 0xFF;
        enc_data[4] =  enc_right       & 0xFF;
        enc_data[5] = (enc_right >> 8) & 0xFF;
        enc_data[6] = (enc_right >> 16)& 0xFF;
        enc_data[7] = (enc_right >> 24)& 0xFF;
        send_frame(0x20, enc_data, 8);

        HAL_Delay(10);   // 10ms → ~100Hz，不冲垮上位机
    }
}

/* ================================================================
 *  编码器读取
 *  每次读取 TIM 计数器的累加值后清零
 * ================================================================ */
void Read_Encoders(void)
{
    enc_left  += (int16_t)__HAL_TIM_GET_COUNTER(&htim2);
    enc_right += (int16_t)__HAL_TIM_GET_COUNTER(&htim3);
    __HAL_TIM_SET_COUNTER(&htim2, 0);
    __HAL_TIM_SET_COUNTER(&htim3, 0);
}

/* ================================================================
 *  电机控制
 *  speed > 0 → 正转, speed < 0 → 反转, = 0 → 停止
 *  PWM 值范围 0~999 (对应 0%~100% 占空比)
 *  传入的 speed 单位 mm/s, 需要映射到 PWM 占空比
 * ================================================================ */
void MotorLeft(int16_t speed)
{
    uint16_t pwm_val;
    if (speed > 0)
    {
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
        pwm_val = (speed > 999) ? 999 : speed;
        __HAL_TIM_SET_COMPARE(&htim4, TIM_CHANNEL_3, pwm_val);
    }
    else if (speed < 0)
    {
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
        pwm_val = (-speed > 999) ? 999 : (-speed);
        __HAL_TIM_SET_COMPARE(&htim4, TIM_CHANNEL_3, pwm_val);
    }
    else
    {
        __HAL_TIM_SET_COMPARE(&htim4, TIM_CHANNEL_3, 0);
    }
}

void MotorRight(int16_t speed)
{
    uint16_t pwm_val;
    if (speed > 0)
    {
        HAL_GPIO_WritePin(GPIOE, GPIO_PIN_11, GPIO_PIN_SET);
        pwm_val = (speed > 999) ? 999 : speed;
        __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_1, pwm_val);
    }
    else if (speed < 0)
    {
        HAL_GPIO_WritePin(GPIOE, GPIO_PIN_11, GPIO_PIN_RESET);
        pwm_val = (-speed > 999) ? 999 : (-speed);
        __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_1, pwm_val);
    }
    else
    {
        __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_1, 0);
    }
}

/* ================================================================
 *  发送帧
 *  协议: AA C8 LEN CMD DATA[] CRC
 *  CRC = XOR(LEN, CMD, all DATA bytes)
 * ================================================================ */
void send_frame(uint8_t cmd, uint8_t *data, uint8_t len)
{
    uint8_t buf[32];
    buf[0] = 0xAA;
    buf[1] = 0xC8;
    buf[2] = len + 2;          // LEN = CMD(1) + DATA(n) + CRC(1)
    uint8_t crc = buf[2];
    buf[3] = cmd;
    crc ^= cmd;
    for (int i = 0; i < len; i++)
    {
        buf[4 + i] = data[i];
        crc ^= data[i];
    }
    buf[4 + len] = crc;
    HAL_UART_Transmit(&huart1, buf, 5 + len, 100);
}

/* ================================================================
 *  解析接收帧
 *  收到完整帧后由中断回调调用
 * ================================================================ */
void parse_frame(uint8_t *buf)
{
    uint8_t len  = buf[2];
    uint8_t cmd  = buf[3];

    // 校验 CRC
    uint8_t crc = len ^ cmd;
    for (int i = 0; i < len - 2; i++)
        crc ^= buf[4 + i];
    if (crc != buf[4 + len - 2])
        return;   // CRC 不匹配，丢弃

    switch (cmd)
    {
    case 0x10:  // CMD_MOTOR_SPEED
    {
        // RDK 发的是小端 int16 (struct.pack('<hh'))
        int16_t vL = buf[4] | (buf[5] << 8);   // 小端转 int16
        int16_t vR = buf[6] | (buf[7] << 8);
        MotorLeft(vL);
        MotorRight(vR);
        break;
    }
    case 0x11:  // CMD_MOTOR_STOP
        MotorLeft(0);
        MotorRight(0);
        break;
    case 0x30:  // CMD_PING
    {
        uint8_t ack[1] = {0x00};
        send_frame(0x31, ack, 1);   // RSP_PONG
        break;
    }
    default:
        break;
    }
}

/* ================================================================
 *  串口接收中断回调（单字节模式）
 * ================================================================ */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART1)
    {
        uint8_t c = rx_buf[0];

        if (frame_idx == 0 && c == 0xAA)
        {
            frame_buf[0] = 0xAA;
            frame_idx = 1;
        }
        else if (frame_idx == 1 && c == 0xC8)
        {
            frame_buf[1] = 0xC8;
            frame_idx = 2;
        }
        else if (frame_idx >= 2)
        {
            frame_buf[frame_idx++] = c;

            // 完整帧条件: frame_idx == 2(LEN) + 1(CMD) + (LEN-2)(DATA+CRC)
            // 简化: 已收字节数 = 2(header) + len_field
            if (frame_idx >= 4 && frame_idx == 2 + frame_buf[2])
            {
                parse_frame(frame_buf);
                frame_idx = 0;
            }
        }
        else
        {
            frame_idx = 0;   // 丢帧，重新同步
        }

        HAL_UART_Receive_IT(&huart1, rx_buf, 1);
    }
}

/* ================================================================
 *  CubeMX 自动生成的外设初始化
 *  以下需要根据你的 CubeMX 配置微调
 * ================================================================ */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    RCC_OscInitStruct.HSIState = RCC_HSI_ON;
    RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    RCC_OscInitStruct.PLL.PLLM = 16;
    RCC_OscInitStruct.PLL.PLLN = 336;
    RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
    RCC_OscInitStruct.PLL.PLLQ = 4;
    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) Error_Handler();

    RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                                | RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK) Error_Handler();
}

static void MX_TIM1_Init(void)
{
    TIM_ClockConfigTypeDef sClockSourceConfig = {0};
    TIM_MasterConfigTypeDef sMasterConfig = {0};
    TIM_OC_InitTypeDef sConfigOC = {0};
    TIM_BreakDeadTimeConfigTypeDef sBreakDeadTimeConfig = {0};

    htim1.Instance = TIM1;
    htim1.Init.Prescaler = 167;
    htim1.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim1.Init.Period = 999;
    htim1.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim1.Init.RepetitionCounter = 0;
    htim1.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    if (HAL_TIM_Base_Init(&htim1) != HAL_OK) Error_Handler();

    sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
    if (HAL_TIM_ConfigClockSource(&htim1, &sClockSourceConfig) != HAL_OK) Error_Handler();
    if (HAL_TIM_PWM_Init(&htim1) != HAL_OK) Error_Handler();

    sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
    sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
    if (HAL_TIMEx_MasterConfigSynchronization(&htim1, &sMasterConfig) != HAL_OK) Error_Handler();

    sConfigOC.OCMode = TIM_OCMODE_PWM1;
    sConfigOC.Pulse = 0;
    sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
    sConfigOC.OCNPolarity = TIM_OCNPOLARITY_HIGH;
    sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
    sConfigOC.OCIdleState = TIM_OCIDLESTATE_RESET;
    sConfigOC.OCNIdleState = TIM_OCNIDLESTATE_RESET;
    if (HAL_TIM_PWM_ConfigChannel(&htim1, &sConfigOC, TIM_CHANNEL_1) != HAL_OK) Error_Handler();

    sBreakDeadTimeConfig.OffStateRunMode = TIM_OSSR_DISABLE;
    sBreakDeadTimeConfig.OffStateIDLEMode = TIM_OSSI_DISABLE;
    sBreakDeadTimeConfig.LockLevel = TIM_LOCKLEVEL_OFF;
    sBreakDeadTimeConfig.DeadTime = 0;
    sBreakDeadTimeConfig.BreakState = TIM_BREAK_DISABLE;
    sBreakDeadTimeConfig.BreakPolarity = TIM_BREAKPOLARITY_HIGH;
    sBreakDeadTimeConfig.AutomaticOutput = TIM_AUTOMATICOUTPUT_DISABLE;
    if (HAL_TIMEx_ConfigBreakDeadTime(&htim1, &sBreakDeadTimeConfig) != HAL_OK) Error_Handler();
    HAL_TIM_MspPostInit(&htim1);
}

static void MX_TIM2_Init(void)
{
    TIM_Encoder_InitTypeDef sConfig = {0};
    TIM_MasterConfigTypeDef sMasterConfig = {0};

    htim2.Instance = TIM2;
    htim2.Init.Prescaler = 0;
    htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim2.Init.Period = 65535;
    htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    sConfig.EncoderMode = TIM_ENCODERMODE_TI12;
    sConfig.IC1Polarity = TIM_ICPOLARITY_RISING;
    sConfig.IC1Selection = TIM_ICSELECTION_DIRECTTI;
    sConfig.IC1Prescaler = TIM_ICPSC_DIV1;
    sConfig.IC1Filter = 10;
    sConfig.IC2Polarity = TIM_ICPOLARITY_RISING;
    sConfig.IC2Selection = TIM_ICSELECTION_DIRECTTI;
    sConfig.IC2Prescaler = TIM_ICPSC_DIV1;
    sConfig.IC2Filter = 0;
    if (HAL_TIM_Encoder_Init(&htim2, &sConfig) != HAL_OK) Error_Handler();

    sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
    sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
    if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK) Error_Handler();
}

static void MX_TIM3_Init(void)
{
    TIM_Encoder_InitTypeDef sConfig = {0};
    TIM_MasterConfigTypeDef sMasterConfig = {0};

    htim3.Instance = TIM3;
    htim3.Init.Prescaler = 0;
    htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim3.Init.Period = 65535;
    htim3.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    sConfig.EncoderMode = TIM_ENCODERMODE_TI12;
    sConfig.IC1Polarity = TIM_ICPOLARITY_RISING;
    sConfig.IC1Selection = TIM_ICSELECTION_DIRECTTI;
    sConfig.IC1Prescaler = TIM_ICPSC_DIV1;
    sConfig.IC1Filter = 10;
    sConfig.IC2Polarity = TIM_ICPOLARITY_RISING;
    sConfig.IC2Selection = TIM_ICSELECTION_DIRECTTI;
    sConfig.IC2Prescaler = TIM_ICPSC_DIV1;
    sConfig.IC2Filter = 0;
    if (HAL_TIM_Encoder_Init(&htim3, &sConfig) != HAL_OK) Error_Handler();

    sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
    sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
    if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK) Error_Handler();
}

static void MX_TIM4_Init(void)
{
    TIM_OC_InitTypeDef sConfigOC = {0};
    TIM_MasterConfigTypeDef sMasterConfig = {0};

    /* TIM4 仅做 PWM（不配编码器） */
    htim4.Instance = TIM4;
    htim4.Init.Prescaler = 167;
    htim4.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim4.Init.Period = 999;
    htim4.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    if (HAL_TIM_PWM_Init(&htim4) != HAL_OK) Error_Handler();

    sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
    sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
    if (HAL_TIMEx_MasterConfigSynchronization(&htim4, &sMasterConfig) != HAL_OK) Error_Handler();

    sConfigOC.OCMode = TIM_OCMODE_PWM1;
    sConfigOC.Pulse = 0;
    sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
    sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
    if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_3) != HAL_OK) Error_Handler();
    HAL_TIM_MspPostInit(&htim4);
}

static void MX_USART1_UART_Init(void)
{
    huart1.Instance = USART1;
    huart1.Init.BaudRate = 115200;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart1) != HAL_OK) Error_Handler();
}

static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOE, GPIO_PIN_11, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);

    GPIO_InitStruct.Pin = GPIO_PIN_11;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOE, &GPIO_InitStruct);

    GPIO_InitStruct.Pin = GPIO_PIN_9;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);
}

void Error_Handler(void)
{
    __disable_irq();
    while(1) {}
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line) {}
#endif
