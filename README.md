# teamp_nav_ws — TeamP 履带车自主导航工作区

基于 **RDK X5 + STM32F407VET6** 的 ROS2 Humble 导航栈，集成 **slam_toolbox 在线建图 + Nav2 路径规划 + 自定义激光雷达驱动 + 串口桥接**，实现履带车在室内环境中的自主建图、定位与导航。

---

## 硬件架构

```
┌─────────────────────────────────────────────────┐
│  RDK X5 (ROS2 Humble)                           │
│  ├─ /dev/rdk_lidar  → LiDAR (230400 baud)       │
│  ├─ /dev/rdk_stm32  → STM32F407 (USB CDC)       │
│  └─ Foxglove Bridge :8765                       │
└────────────┬────────────────────────────────────┘
             │ USB CDC (虚拟串口)
┌────────────▼────────────────────────────────────┐
│  STM32F407VET6 (固件: stm32_firmware/)          │
│  ├─ TIM2 CH1/CH2 → 左/右电机 PWM (20kHz)        │
│  ├─ TIM3/TIM4    → 左/右编码器                   │
│  ├─ ADC1 IN4     → 电池电压检测                   │
│  └─ GPIO         → 电机方向控制 (IN1~IN4)         │
└─────────────────────────────────────────────────┘
```

| 设备 | 型号 / 接口 | 用途 |
|------|------------|------|
| 主机 | RDK X5 (8GB) | ROS2 主控 |
| 底盘 | 履带式差速底盘 | 运动执行 |
| MCU | STM32F407VET6 | 电机 PWM + 编码器采集 |
| 激光雷达 | LD 格式 USB 雷达 (N10P 等) | 环境扫描 → `/scan` |
| 通信 | USB CDC 虚拟串口 (115200 / 230400 baud) | RDK ↔ STM32 |

---

## 软件架构

```
teamp_nav_ws/
├── src/
│   ├── teamp_bringup/        # 一键启动 (Nav2 + slam_toolbox + 驱动 + Foxglove)
│   ├── teamp_serial_bridge/  # STM32 串口桥接 (/cmd_vel → STM32, STM32 → /odom)
│   ├── teamp_navigation/     # 自定义 Python 导航栈 (costmap / 全局规划 / 局部规划)
│   ├── teamp_lidar_driver/   # 自定义 LD 格式 USB LiDAR 驱动
│   ├── sllidar_ros2/         # Slamtec RPLIDAR 驱动 (备选)
│   ├── lslidar_ros2/         # 镭神 LSLIDAR 驱动 (N10/P/X10 等)
│   └── ch343ser_linux-main/  # CH343 USB-TTL 驱动源码
├── stm32_firmware/           # STM32F407 端固件 (app_rdk_nav.c + 协议 + 电机/里程计)
├── mini_tank_robot.urdf      # 完整 URDF 模型 (备用)
├── build/ install/ log/      # colcon 构建产物
```

### ROS2 节点拓扑

```
                   ┌──────────────┐
                   │  /cmd_vel    │  ← Nav2 planner / 键盘控制 / 巡线
                   └──────┬───────┘
                          │
┌──────────┐     ┌────────▼────────┐     ┌──────────────┐
│ LiDAR    │────▶│ teamp_lidar     │────▶│ /scan_fixed  │──▶ slam_toolbox
│ 230400   │     │ _driver         │     │ (tf_stamper) │    + Nav2
└──────────┘     └─────────────────┘     └──────────────┘
                                                 │
┌──────────┐     ┌─────────────────┐     ┌──────▼───────┐
│ STM32    │◀───▶│ full_bridge.py  │────▶│ /odom        │──▶ Nav2 costmap
│ USB CDC  │     │ (外部脚本)       │     │ odom→base TF │
└──────────┘     └─────────────────┘     └──────────────┘
```

---

## 前置依赖

### 系统
- **RDK OS 3.x** (Ubuntu 22.04 + TROS Humble)
- ROS2 Humble (`/opt/tros/humble/`)
- Python 3.10+

### apt 包
```bash
sudo apt update
sudo apt install -y \
    ros-humble-nav2-bringup \
    ros-humble-slam-toolbox \
    ros-humble-robot-state-publisher \
    ros-humble-tf2-ros \
    ros-humble-foxglove-bridge \
    ros-humble-rviz2 \
    python3-serial \
    python3-pip
```

### Python 依赖
```bash
pip3 install pyserial numpy transforms3d
```

---

## 构建

```bash
cd /root/teamp_nav_ws
source /opt/tros/humble/setup.bash

# 仅构建本项目包（跳过 sllidar_ros2 / lslidar_ros2 若无需求）
colcon build --symlink-install \
    --packages-select teamp_bringup teamp_serial_bridge \
                        teamp_lidar_driver teamp_navigation

source install/setup.bash
```

> **注意：** `sllidar_ros2` 为 CMake 包（Slamtec SDK 依赖），`lslidar_ros2` 包含大体积驱动。若只用自定义 `teamp_lidar_driver`，可跳过这两个包的构建。

---

## 快速启动

### 一键启动全栈（slam_toolbox 建图 + Nav2 + Foxglove）

```bash
source /opt/tros/humble/setup.bash
source /root/teamp_nav_ws/install/setup.bash

# 主启动命令
ros2 launch teamp_bringup rdk_nav_bringup.launch.py

# 可选参数:
#   rviz:=true          启动 RViz2
#   slam:=False         仅定位（需预建地图）
#   map:=/path/to/map.yaml  指定地图文件
#   lidar_port:=/dev/rdk_lidar   LiDAR 串口
#   stm32_port:=/dev/rdk_stm32   STM32 串口
#   stm32_protocol:=legacy_7b    协议类型 (legacy_7b / aa_c8)
#   speed_units:=mms             速度单位 (mms / pwm)
#   pwm_speed_scale:=0.3         PWM 缩放 (仅 speed_units:=pwm)
#   wheel_base:=0.252            轮距 (m)
#   wheel_radius:=0.025          驱动轮半径 (m)
```

### 启动时序（自动）

| 延迟 | 组件 | 说明 |
|------|------|------|
| 0s | `robot_state_publisher` + `teamp_lidar_driver` + `static_tf` + `tf_stamper` + `foxglove_bridge` | TF 树 + 雷达 + 可视化 |
| 5s | `full_bridge.py` | STM32 串口桥接 (`/odom` + `odom→base_link` TF) |
| 10s | `slam_toolbox` (async) | 在线建图 (`/map` + `map→odom` TF) |
| 20s | `Nav2` (navigation_launch.py) | 规划器 + 控制器 + costmap + BT 导航 |

---

## 可视化

### Foxglove (浏览器)
```
http://<RDK_IP>:8765
```
无需安装，浏览器直接打开。推荐 Panel：
- **Image**: `/yolo/overlay_jpg`（YOLO BPU 标注）
- **Map**: `/map`
- **LaserScan**: `/scan_fixed`
- **Odometry**: `/odom`

### RViz2
```bash
ros2 launch teamp_bringup rdk_nav_bringup.launch.py rviz:=true
```

---

## 控制

### 键盘遥控
```bash
ros2 run teleop_twist_keyboard teleop_twist_keyboard
```

### Nav2 Goal（Rviz / 编程）
```bash
# 发送导航目标
ros2 action send_goal /navigate_to_pose nav2_msgs/action/NavigateToPose \
  "{pose: {header: {frame_id: 'map'}, pose: {position: {x: 1.0, y: 0.0, z: 0.0}, orientation: {x: 0.0, y: 0.0, z: 0.0, w: 1.0}}}}"
```

### 巡线控制（需要 STM32 端已适配）
```bash
# 开启循迹 (200 mm/s)
ros2 topic pub /line_follow_cmd std_msgs/msg/String "data: 'on:200'" --once

# 关闭循迹
ros2 topic pub /line_follow_cmd std_msgs/msg/String "data: 'off'" --once
```

---

## 各包说明

### teamp_bringup — 一键启动包
| 文件 | 作用 |
|------|------|
| `launch/rdk_nav_bringup.launch.py` | 主 launch 文件：启动全部节点 |
| `launch/rdk_nav_bringup_custom.launch.py` | 自定义启动配置 |
| `config/nav2_params.yaml` | Nav2 参数（planner/controller/costmap/BT）|
| `config/slam_toolbox_params.yaml` | slam_toolbox 参数（online_async） |
| `config/cartographer/*.lua` | Cartographer 配置（备份，当前默认用 slam_toolbox） |
| `rviz/teamp_nav.rviz` | RViz2 界面配置 |

### teamp_serial_bridge — STM32 串口桥接
| 文件 | 作用 |
|------|------|
| `serial_bridge_node.py` | 主节点：`/cmd_vel` → 串口，串口 → `/odom` + TF + `/hydrogen_ppm` |
| `protocol.py` | AA C8 帧格式封装 (pack/parse_frame) |

支持协议：
- **legacy_7b**: `0x7B ... XOR ... 0x7D` 10 字节下行 / 24 字节上行
- **aa_c8**: `0xAA 0xC8 LEN CMD DATA XOR` 帧格式
- **wheeltec_c30d**: 兼容 WHEELTEC C30D 底盘协议
- **balance_car**: 平衡车协议

> **注意：** 当前部署使用外部 `full_bridge.py` 替代本包，launch 文件中 `teamp_serial_bridge` 已被注释。

### teamp_navigation — 自定义导航栈
纯 Python 实现的 2D 导航框架：

| 模块 | 功能 |
|------|------|
| `costmap.py` | 2D 代价地图 |
| `global_planner.py` | 全局路径规划 (A*) |
| `local_planner.py` | 局部避障 + 轨迹跟踪 |
| `navigation_node.py` | 导航主节点 |

> **注意：** 当前 launch 使用 Nav2 官方栈，本包为开发/实验用自定义方案。

### teamp_lidar_driver — LD 格式 LiDAR 驱动
| 文件 | 作用 |
|------|------|
| `lidar_driver_node.py` | 主驱动节点：LD 格式解析 → `/scan` |

参数：
- `port`: 串口设备（默认 `/dev/rdk_lidar`）
- `baudrate`: 230400
- `frame_id`: laser_link
- `range_min` / `range_max`: 0.02m / 8.0m

### sllidar_ros2 — Slamtec RPLIDAR 驱动
官方 RPLIDAR ROS2 驱动，支持 A1/A2/A3/S1/S2/S3 等型号。CMake 构建，需 SDK 依赖。

### lslidar_ros2 — 镭神 LSLIDAR 驱动
支持 N10/N10P/M10/X10/CX 等系列，含多种通信方式（UART/Ethernet）。

---

## STM32 固件 (`stm32_firmware/`)

详见 `stm32_firmware/README.md`。快速集成步骤：

1. CubeMX 新建 STM32F407VET6 项目，配置 USB CDC + TIM2 PWM + TIM3/4 Encoder + ADC1
2. 将 `Core/Inc/` 和 `Core/Src/` 复制到 CubeMX 工程
3. 在 `usbd_cdc_if.c` 的 `CDC_Receive_FS` 中调用 `App_OnDataReceived()`
4. 在 `main.c` 中调用 `App_Init()` + `App_Tick()`
5. 根据实际原理图填写 `motor.c` 中的 HAL 引脚句柄

| 文件 | 功能 |
|------|------|
| `app_rdk_nav.c` | 主应用：命令处理 + 数据发送 + 控制循环 |
| `protocol.c/h` | 帧打包/解析 (AA C8 协议) |
| `motor.c/h` | PWM 电机 + 编码器 PID |
| `odometry.c/h` | 差速里程计 |
| `main_fixed.c` | 简版固件（PWM duty 直控，无 PID） |

---

## 协议速查

### 下行帧 (RDK → STM32)

**AA C8 格式：**
```
| 0xAA | 0xC8 | LEN | CMD | DATA... | XOR |
```
- 0x10: 电机速度 (4 字节: L_speed R_speed, int16 LE)
- 0x30: Ping 心跳
- 0x40: 电机急停

**Legacy 7B 格式 (10 字节)：**
```
| 0x7B | CMD | DATA[6] | XOR | 0x7D |
```
- 0x00: 普通运动控制 (vx/vy/vz int16 BE mm/s 或 PWM)
- 0x04: 开启循迹 (speed int16 BE mm/s)
- 0x05: 关闭循迹

### 上行帧 (STM32 → RDK)

**AA C8 格式：**
- 0x21: 里程计 (10 字节: x y theta vx vth, int16 LE)
- 0x31: Pong 心跳应答
- 0x80: 错误

**Legacy 7B 格式 (24 字节)：**
```
| 0x7B | FLAG | VX(2) | VY(2) | VZ(2) | ENC_L(2) | ENC_R(2) | TIM5(2) | TIM3(2) | ENC_L2(2) | ENC_R2(2) | AIR(1) | FCNT(1) | XOR | 0x7D |
```
- FLAG bit4: 循迹开关
- VX/VY/VZ: int16 BE mm/s 或 rad/s×1000
- ENC_L/R: 编码器计数值 (int16)

完整协议见 `/userdata/rdkstudio/projects/studio-default-project/PROTOCOL.md`。

---

## 常用诊断命令

```bash
# 检查节点
ros2 node list

# 检查话题
ros2 topic list
ros2 topic hz /scan_fixed
ros2 topic hz /odom

# 检查 TF 树
ros2 run tf2_tools view_frames

# 检查 Nav2 状态
ros2 topic echo /plan
ros2 topic echo /local_plan

# 保存地图
ros2 run nav2_map_server map_saver_cli -f ~/my_map

# 仅定位模式（加载已有地图）
ros2 launch teamp_bringup rdk_nav_bringup.launch.py \
    slam:=False map:=/root/my_map.yaml
```

---

## 踩坑记录

1. **`tf_stamper` 的必要性**：部分 N10P 雷达数据时间戳为旧值，导致 slam_toolbox 报 `Message older than cache`。`tf_stamper.py` 将 `/scan` 的 header.stamp 替换为当前时间 → `/scan_fixed`。

2. **slam_toolbox respawn**：Karto 求解器偶发 FATAL → 节点死亡。launch 中设置 `respawn=True` 自动拉起。

3. **launch 启动时序**：radar + odom 须先于 slam_toolbox 启动填满 TF cache，否则 Nav2 costmap 会报 `extrapolation into the past`。通过 `TimerAction` 错开启动（0s / 5s / 10s / 20s）。

4. **URDF 内联**：当前使用 launch 文件内联的简化 URDF。完整 URDF 见 `mini_tank_robot.urdf`。

5. **编码器 int16 回绕**：Legacy 7B 协议编码器为 int16，两帧间差值若 >32767 需处理 65536 回绕。

---

## 相关仓库

| 仓库 | 路径/链接 |
|------|----------|
| 巡线控制 & YOLO 脚本 | `/home/sunrise/teamp_onekey/` |
| 全链路协议文档 | `/userdata/rdkstudio/projects/studio-default-project/PROTOCOL.md` |
| BLE ↔ PC 桥接 | `/userdata/rdkstudio/projects/studio-default-project/ble_to_pc/` |
| 镭神雷达驱动说明 | `src/镭神雷达LSLidar的ROS2驱动使用说明20260417.pdf` |
