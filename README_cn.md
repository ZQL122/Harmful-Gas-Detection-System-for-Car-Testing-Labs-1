# teamp_nav_ws — TeamP Tracked Robot Autonomous Navigation Workspace

A **ROS2 Humble** navigation stack for the **RDK X5 + STM32F407VET6** tracked robot platform, integrating **slam_toolbox online mapping + Nav2 path planning + custom LiDAR driver + serial bridge**, enabling autonomous mapping, localization, and navigation in indoor environments.

---

## Hardware Architecture

```
┌─────────────────────────────────────────────────┐
│  RDK X5 (ROS2 Humble)                           │
│  ├─ /dev/rdk_lidar  → LiDAR (230400 baud)       │
│  ├─ /dev/rdk_stm32  → STM32F407 (USB CDC)       │
│  └─ Foxglove Bridge :8765                       │
└────────────┬────────────────────────────────────┘
             │ USB CDC (Virtual COM Port)
┌────────────▼────────────────────────────────────┐
│  STM32F407VET6 (Firmware: stm32_firmware/)      │
│  ├─ TIM2 CH1/CH2 → Left/Right Motor PWM (20kHz) │
│  ├─ TIM3/TIM4    → Left/Right Encoders           │
│  ├─ ADC1 IN4     → Battery Voltage Detection     │
│  └─ GPIO         → Motor Direction (IN1~IN4)     │
└─────────────────────────────────────────────────┘
```

| Device | Model / Interface | Role |
|--------|-------------------|------|
| Main Controller | RDK X5 (8GB) | ROS2 host |
| Chassis | Tracked differential-drive | Motion execution |
| MCU | STM32F407VET6 | Motor PWM + Encoder acquisition |
| LiDAR | LD-format USB LiDAR (N10P etc.) | Environment scan → `/scan` |
| Communication | USB CDC Virtual COM (115200 / 230400 baud) | RDK ↔ STM32 |

---

## Software Architecture

```
teamp_nav_ws/
├── src/
│   ├── teamp_bringup/        # One-click launch (Nav2 + slam_toolbox + drivers + Foxglove)
│   ├── teamp_serial_bridge/  # STM32 serial bridge (/cmd_vel → STM32, STM32 → /odom)
│   ├── teamp_navigation/     # Custom Python 2D navigation stack (costmap / global / local planner)
│   ├── teamp_lidar_driver/   # Custom LD-format USB LiDAR driver
│   ├── sllidar_ros2/         # Slamtec RPLIDAR driver (alternative)
│   ├── lslidar_ros2/         # LSLIDAR driver (N10/P/X10 series)
│   └── ch343ser_linux-main/  # CH343 USB-TTL driver source
├── stm32_firmware/           # STM32F407 firmware (app_rdk_nav.c + protocol + motor/odometry)
├── mini_tank_robot.urdf      # Complete URDF model (backup)
├── build/ install/ log/      # colcon build artifacts
```

### ROS2 Node Topology

```
                   ┌──────────────┐
                   │  /cmd_vel    │  ← Nav2 planner / keyboard / line-follow
                   └──────┬───────┘
                          │
┌──────────┐     ┌────────▼────────┐     ┌──────────────┐
│ LiDAR    │────▶│ teamp_lidar     │────▶│ /scan_fixed  │──▶ slam_toolbox
│ 230400   │     │ _driver         │     │ (tf_stamper) │    + Nav2
└──────────┘     └─────────────────┘     └──────────────┘
                                                 │
┌──────────┐     ┌─────────────────┐     ┌──────▼───────┐
│ STM32    │◀───▶│ full_bridge.py  │────▶│ /odom        │──▶ Nav2 costmap
│ USB CDC  │     │ (external)       │     │ odom→base TF │
└──────────┘     └─────────────────┘     └──────────────┘
```

---

## Prerequisites

### System
- **RDK OS 3.x** (Ubuntu 22.04 + TROS Humble)
- ROS2 Humble (`/opt/tros/humble/`)
- Python 3.10+

### APT Packages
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

### Python Dependencies
```bash
pip3 install pyserial numpy transforms3d
```

---

## Build

```bash
cd /root/teamp_nav_ws
source /opt/tros/humble/setup.bash

# Build only workspace packages (skip sllidar/lslidar if not needed)
colcon build --symlink-install \
    --packages-select teamp_bringup teamp_serial_bridge \
                        teamp_lidar_driver teamp_navigation

source install/setup.bash
```

> **Note:** `sllidar_ros2` is a CMake package (requires Slamtec SDK), and `lslidar_ros2` includes large driver files. Skip them if only using the custom `teamp_lidar_driver`.

---

## Quick Start

### One-Click Launch (SLAM mapping + Nav2 + Foxglove)

```bash
source /opt/tros/humble/setup.bash
source /root/teamp_nav_ws/install/setup.bash

# Main launch
ros2 launch teamp_bringup rdk_nav_bringup.launch.py

# Optional arguments:
#   rviz:=true              Launch RViz2
#   slam:=False             Localization only (requires pre-built map)
#   map:=/path/to/map.yaml  Map file for localization mode
#   lidar_port:=/dev/rdk_lidar   LiDAR serial port
#   stm32_port:=/dev/rdk_stm32   STM32 serial port
#   stm32_protocol:=legacy_7b    Protocol type (legacy_7b / aa_c8)
#   speed_units:=mms             Speed unit (mms / pwm)
#   pwm_speed_scale:=0.3         PWM scale factor (pwm mode only)
#   wheel_base:=0.252            Wheel track distance (m)
#   wheel_radius:=0.025          Drive wheel radius (m)
```

### Launch Timing (Automatic)

| Delay | Component | Purpose |
|-------|-----------|---------|
| 0s | `robot_state_publisher` + `teamp_lidar_driver` + `static_tf` + `tf_stamper` + `foxglove_bridge` | TF tree + LiDAR + visualization |
| 5s | `full_bridge.py` | STM32 serial bridge (`/odom` + `odom→base_link` TF) |
| 10s | `slam_toolbox` (async) | Online mapping (`/map` + `map→odom` TF) |
| 20s | `Nav2` (navigation_launch.py) | Planner + controller + costmap + BT navigator |

---

## Visualization

### Foxglove (Browser)
```
http://<RDK_IP>:8765
```
No installation required. Recommended panels:
- **Image**: `/yolo/overlay_jpg` (YOLO BPU annotations)
- **Map**: `/map`
- **LaserScan**: `/scan_fixed`
- **Odometry**: `/odom`

### RViz2
```bash
ros2 launch teamp_bringup rdk_nav_bringup.launch.py rviz:=true
```

---

## Control

### Keyboard Teleoperation
```bash
ros2 run teleop_twist_keyboard teleop_twist_keyboard
```

### Nav2 Goal (Rviz / Programmatic)
```bash
# Send navigation goal
ros2 action send_goal /navigate_to_pose nav2_msgs/action/NavigateToPose \
  "{pose: {header: {frame_id: 'map'}, pose: {position: {x: 1.0, y: 0.0, z: 0.0}, orientation: {x: 0.0, y: 0.0, z: 0.0, w: 1.0}}}}"
```

### Line Following (requires STM32 firmware support)
```bash
# Start line following (200 mm/s)
ros2 topic pub /line_follow_cmd std_msgs/msg/String "data: 'on:200'" --once

# Stop line following
ros2 topic pub /line_follow_cmd std_msgs/msg/String "data: 'off'" --once
```

---

## Package Reference

### teamp_bringup — One-Click Launch Package
| File | Purpose |
|------|---------|
| `launch/rdk_nav_bringup.launch.py` | Main launch file: starts all nodes |
| `launch/rdk_nav_bringup_custom.launch.py` | Custom launch configuration |
| `config/nav2_params.yaml` | Nav2 parameters (planner/controller/costmap/BT) |
| `config/slam_toolbox_params.yaml` | slam_toolbox parameters (online_async) |
| `config/cartographer/*.lua` | Cartographer configs (backup; default is slam_toolbox) |
| `rviz/teamp_nav.rviz` | RViz2 layout |

### teamp_serial_bridge — STM32 Serial Bridge
| File | Purpose |
|------|---------|
| `serial_bridge_node.py` | Main node: `/cmd_vel` → serial, serial → `/odom` + TF + `/hydrogen_ppm` |
| `protocol.py` | AA C8 frame packing/parsing (pack_frame / parse_frame) |

Supported protocols:
- **legacy_7b**: `0x7B ... XOR ... 0x7D` 10-byte downlink / 24-byte uplink
- **aa_c8**: `0xAA 0xC8 LEN CMD DATA XOR` frame format
- **wheeltec_c30d**: WHEELTEC C30D chassis protocol
- **balance_car**: Balance car protocol

> **Note:** The current deployment uses external `full_bridge.py` instead of this package; `teamp_serial_bridge` is commented out in the launch file.

### teamp_navigation — Custom Navigation Stack
A pure-Python 2D navigation framework:

| Module | Function |
|--------|----------|
| `costmap.py` | 2D cost map |
| `global_planner.py` | Global path planning (A*) |
| `local_planner.py` | Local obstacle avoidance + trajectory tracking |
| `navigation_node.py` | Main navigation node |

> **Note:** The current launch uses the official Nav2 stack. This package is a development/experimental custom solution.

### teamp_lidar_driver — LD-Format LiDAR Driver
| File | Purpose |
|------|---------|
| `lidar_driver_node.py` | Main driver: LD format parsing → `/scan` |

Parameters:
- `port`: Serial device (default `/dev/rdk_lidar`)
- `baudrate`: 230400
- `frame_id`: laser_link
- `range_min` / `range_max`: 0.02m / 8.0m

### sllidar_ros2 — Slamtec RPLIDAR Driver
Official RPLIDAR ROS2 driver, supporting A1/A2/A3/S1/S2/S3 models. CMake build, requires SDK dependency.

### lslidar_ros2 — LSLIDAR Driver
Supports N10/N10P/M10/X10/CX series with multiple communication modes (UART/Ethernet).

---

## STM32 Firmware (`stm32_firmware/`)

See `stm32_firmware/README.md` for details. Quick integration steps:

1. Create a new STM32F407VET6 project in CubeMX, configure USB CDC + TIM2 PWM + TIM3/4 Encoder + ADC1
2. Copy `Core/Inc/` and `Core/Src/` into the CubeMX project
3. Call `App_OnDataReceived()` in `CDC_Receive_FS` of `usbd_cdc_if.c`
4. Call `App_Init()` + `App_Tick()` in `main.c`
5. Fill in HAL pin handles in `motor.c` according to your actual schematic

| File | Function |
|------|----------|
| `app_rdk_nav.c` | Main application: command handling + data transmission + control loop |
| `protocol.c/h` | Frame packing/parsing (AA C8 protocol) |
| `motor.c/h` | PWM motor + encoder PID |
| `odometry.c/h` | Differential-drive odometry |
| `main_fixed.c` | Simplified firmware (direct PWM duty, no PID) |

---

## Protocol Quick Reference

### Downlink Frames (RDK → STM32)

**AA C8 Format:**
```
| 0xAA | 0xC8 | LEN | CMD | DATA... | XOR |
```
- `0x10`: Motor speed (4 bytes: L_speed R_speed, int16 LE)
- `0x30`: Ping heartbeat
- `0x40`: Emergency motor stop

**Legacy 7B Format (10 bytes):**
```
| 0x7B | CMD | DATA[6] | XOR | 0x7D |
```
- `0x00`: Normal motion control (vx/vy/vz int16 BE mm/s or PWM)
- `0x04`: Enable line following (speed int16 BE mm/s)
- `0x05`: Disable line following

### Uplink Frames (STM32 → RDK)

**AA C8 Format:**
- `0x21`: Odometry (10 bytes: x y theta vx vth, int16 LE)
- `0x31`: Pong heartbeat response
- `0x80`: Error

**Legacy 7B Format (24 bytes):**
```
| 0x7B | FLAG | VX(2) | VY(2) | VZ(2) | ENC_L(2) | ENC_R(2) | TIM5(2) | TIM3(2) | ENC_L2(2) | ENC_R2(2) | AIR(1) | FCNT(1) | XOR | 0x7D |
```
- `FLAG` bit4: line-follow status (1=on, 0=off)
- `VX/VY/VZ`: int16 BE mm/s or rad/s×1000
- `ENC_L/R`: signed encoder tick counts (int16)

Full protocol specification: `/userdata/rdkstudio/projects/studio-default-project/PROTOCOL.md`.

---

## Diagnostics

```bash
# Check nodes
ros2 node list

# Check topics
ros2 topic list
ros2 topic hz /scan_fixed
ros2 topic hz /odom

# Check TF tree
ros2 run tf2_tools view_frames

# Check Nav2 status
ros2 topic echo /plan
ros2 topic echo /local_plan

# Save map
ros2 run nav2_map_server map_saver_cli -f ~/my_map

# Localization mode (with pre-built map)
ros2 launch teamp_bringup rdk_nav_bringup.launch.py \
    slam:=False map:=/root/my_map.yaml
```

---

## Lessons Learned

1. **`tf_stamper` necessity**: Some N10P LiDAR data carries stale timestamps, causing slam_toolbox to throw `Message older than cache`. `tf_stamper.py` rewrites `/scan` header.stamp to current time → `/scan_fixed`.

2. **slam_toolbox respawn**: Karto solver occasionally hits a FATAL error → node dies. The launch file sets `respawn=True` for automatic recovery.

3. **Launch timing**: LiDAR + odometry must start before slam_toolbox to fill the TF cache, or Nav2 costmap will report `extrapolation into the past`. `TimerAction` staggers startup (0s / 5s / 10s / 20s).

4. **Inline URDF**: The current launch uses an inline simplified URDF. The complete URDF is at `mini_tank_robot.urdf`.

5. **Int16 encoder wraparound**: Legacy 7B protocol encoders are int16. If the delta between two frames exceeds ±32767, handle the 65536 wraparound.

---

## Related Resources

| Resource | Path / Link |
|----------|-------------|
| Line-follow control & YOLO scripts | `/home/sunrise/teamp_onekey/` |
| Full chain protocol reference | `/userdata/rdkstudio/projects/studio-default-project/PROTOCOL.md` |
| BLE ↔ PC bridge | `/userdata/rdkstudio/projects/studio-default-project/ble_to_pc/` |
| LSLIDAR driver manual | `src/镭神雷达LSLidar的ROS2驱动使用说明20260417.pdf` |
