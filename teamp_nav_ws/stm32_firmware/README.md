# STM32F407 Firmware - RDK Navigation Robot

## 项目概述

左侧代码生成自 `TeamP_serial_bridge` 的通信协议，是 STM32F407VET6 端的固件框架，配合 RDK X5 上的 `TeamP_serial_bridge` ROS2 节点使用。

## 通信方式

USB CDC（虚拟串口），通过 USB 线直连 RDK X5。

## 目录结构

```
stm32_firmware/
├── README.md
└── Core/
    ├── Inc/
    │   ├── main.h              # 应用主头文件（参数定义、函数声明）
    │   ├── protocol.h          # 通信协议（帧格式、命令/应答定义）
    │   ├── motor.h             # 电机控制接口（PWM + 编码器 + PID）
    │   └── odometry.h          # 差速里程计
    └── Src/
        ├── app_rdk_nav.c       # 主应用逻辑（命令处理、数据发送、控制循环）
        ├── protocol.c          # 协议打包/解析实现
        ├── motor.c             # 电机控制实现
        └── odometry.c          # 里程计实现
```

## 如何集成到 STM32CubeMX 项目

### 第一步：CubeMX 配置

新建 STM32F407VET6 项目，配置以下外设：

| 外设 | 配置 | 用途 |
|------|------|------|
| **USB_OTG_FS** | Mode: `Device_Only`, USB_DEVICE: `Communication Device Class (CDC)` | 与 RDK 通信的虚拟串口 |
| **TIM2** | Clock Source: `Internal`, Channel 1/2: `PWM Generation CHx` | 左/右电机 PWM（20kHz） |
| **TIM3** | Combined Channels: `Encoder Mode` | 左电机编码器 |
| **TIM4** | Combined Channels: `Encoder Mode` | 右电机编码器 |
| **ADC1** | IN4 (PC4) | 电池电压检测 |
| GPIO | 4 个引脚设为 Output 用于电机方向控制 | IN1/IN2 ± IN3/IN4 |

**时钟配置：**
- HSE: 8MHz 晶振
- SYSCLK: 168MHz
- APB1 Timer: 84MHz
- APB2 Timer: 168MHz
- USB: 48MHz（从 PLLQ 分频出）

### 第二步：生成代码后复制文件

将本项目 `Core/Inc/` 和 `Core/Src/` 下的文件复制到 CubeMX 生成的 `/Core/` 目录中。

### 第三步：添加调用

**在 `usbd_cdc_if.c` 中：**

找到 `CDC_Receive_FS` 函数，在函数体内添加：

```c
#include "app_rdk_nav.h"   // 或直接在文件上方声明外部函数

// 在 CDC_Receive_FS 函数 return 之前：
App_OnDataReceived(Buf, *Len);
```

**在 `main.c` 中：**

```c
// 包含头文件
#include "app_rdk_nav.h"

// 在 main 函数内，MX 初始化之后，while(1) 之前：
App_Init();

// 在 while(1) 循环内：
App_Tick();
```

### 第四步：完成 motor.c 中的硬件适配

`motor.c` 中有多处 `/* Placeholder: implement with HAL */` 注释，需要根据 CubeMX 生成的定时器/GPIO 句柄名称填入实际的 HAL 调用。

### 第五步：编译烧录

使用 Keil / IAR / STM32CubeIDE 编译并烧录到 STM32F407VET6。

## 引脚分配（参考）

| 功能 | 引脚 | 定时器/外设 |
|------|------|------------|
| 左电机 PWM | PA0 | TIM2_CH1 |
| 右电机 PWM | PA1 | TIM2_CH2 |
| 左编码器 A | PB4 | TIM3_CH1 |
| 左编码器 B | PB5 | TIM3_CH2 |
| 右编码器 A | PB6 | TIM4_CH1 |
| 右编码器 B | PB7 | TIM4_CH2 |
| 左电机 IN1 | PC0 | GPIO Output |
| 左电机 IN2 | PC1 | GPIO Output |
| 右电机 IN3 | PC2 | GPIO Output |
| 右电机 IN4 | PC3 | GPIO Output |
| USB DM | PA11 | USB_OTG_FS |
| USB DP | PA12 | USB_OTG_FS |
| 电池电压 | PC4 | ADC1_IN4 |

> **注意：** 以上引脚分配是参考值，请根据你的实际 PCB 原理图调整。

## 协议速查

详见 `Core/Inc/protocol.h`，关键点：

- 帧头: `0xAA 0xC8`
- 校验: XOR of `LEN + CMD + DATA`
- 波特率: 115200 8N1
- RDK 发 `0x10`(电机速度) → STM32 控制电机
- STM32 定期发 `0x21`(里程计) → RDK 做导航
- RDK 每 1 秒发 `0x30`(Ping) → STM32 回 `0x31`(Pong)
- 3 秒收不到 Ping → STM32 应急停
