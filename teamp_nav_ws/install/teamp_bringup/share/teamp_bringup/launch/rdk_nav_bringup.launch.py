#!/usr/bin/env python3
"""
teamp Robot Nav2 Bringup
=========================
Launches the complete navigation system using Nav2 + slam_toolbox.

Components:
  - Custom LiDAR driver (USB serial LiDAR → /scan)
  - Serial bridge (RDK ↔ STM32, /odom + /cmd_vel)
  - Robot state publisher (URDF)
  - Static TF (base_link → laser_link)
  - slam_toolbox (online_async for mapping, localization mode for pre-built map)
  - map_server (only when using a pre-built map)
  - Nav2 stack (planner, controller, costmaps, BT navigator, behaviors)
  - RViz (optional, disabled by default for headless boards)
  - tf_stamper (rewrites /scan header.stamp -> /scan_fixed, avoids N10P stale timestamp)
  - Foxglove Bridge (browser-based viz, default port 8765, http://<板IP>:8765)

Usage:
  # Headless (no RViz):
  ros2 launch teamp_bringup rdk_nav_bringup.launch.py

  # With RViz + SLAM:
  ros2 launch teamp_bringup rdk_nav_bringup.launch.py rviz:=true

  # With pre-built map (localization only, no SLAM):
  ros2 launch teamp_bringup rdk_nav_bringup.launch.py rviz:=true slam:=False map:=/path/to/map.yaml
"""

import os
from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, ExecuteProcess, IncludeLaunchDescription, TimerAction
from launch.conditions import IfCondition, UnlessCondition
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration, PathJoinSubstitution
from launch_ros.actions import Node


def generate_launch_description():
    bringup_dir = get_package_share_directory('teamp_bringup')
    nav2_bringup_dir = get_package_share_directory('nav2_bringup')

    # ---- Launch arguments ----
    arg_rviz = DeclareLaunchArgument(
        'rviz', default_value='false',
        description='Launch RViz2 for visualization'
    )
    arg_slam = DeclareLaunchArgument(
        'slam', default_value='True',
        description='Run slam_toolbox (online_async) for mapping. Set False to use pre-built map (localization mode).'
    )
    arg_map = DeclareLaunchArgument(
        'map', default_value='',
        description='Path to map YAML (used when slam:=False)'
    )
    arg_lidar_port = DeclareLaunchArgument(
        'lidar_port', default_value='/dev/rdk_lidar',
        description='LiDAR serial port'
    )
    arg_lidar_baudrate = DeclareLaunchArgument(
        'lidar_baudrate', default_value='256000',
        description='LiDAR baudrate. N10P factory default 256000; 思岚 A1=115200.'
    )
    arg_stm32_port = DeclareLaunchArgument(
        'stm32_port', default_value='/dev/rdk_stm32',
        description='STM32 serial port'
    )
    arg_stm32_protocol = DeclareLaunchArgument(
        'stm32_protocol', default_value='aa_c8',
        description='STM32 protocol: legacy_7b (7B frames), '
                    'aa_c8 (AA C8 protcol, used by main_fixed.c), '
                    'wheeltec_c30d, balance_car, or auto'
    )
    arg_speed_units = DeclareLaunchArgument(
        'speed_units', default_value='mms',
        description='MOTOR_SPEED data unit: pwm (0-999 duty) '
                    'or mms (mm/s, signed int16). main_fixed.c uses raw value as PWM 0-999.'
    )
    arg_pwm_scale = DeclareLaunchArgument(
        'pwm_speed_scale', default_value='1.0',
        description='Scale factor applied to vx/vth before sending to STM32 in pwm mode. '
                    '1.0 = full. 0.3 = 30%% power. Lower for small/fast cars.'
    )
    arg_wheel_base = DeclareLaunchArgument(
        'wheel_base', default_value='0.252',
        description='Track center-to-center distance in meters. For tracked chassis, this is the distance between the two tracks. User car: 268mm wide → ~240mm.'
    )
    arg_wheel_radius = DeclareLaunchArgument(
        'wheel_radius', default_value='0.025',
        description='Drive wheel radius in meters. User car: drive wheel diameter 50mm → radius 25mm.'
    )

    # Config values
    rviz_enabled = LaunchConfiguration('rviz')
    slam = LaunchConfiguration('slam')
    lidar_port = LaunchConfiguration('lidar_port')
    lidar_baudrate = LaunchConfiguration('lidar_baudrate')
    stm32_port = LaunchConfiguration('stm32_port')
    stm32_protocol = LaunchConfiguration('stm32_protocol')
    speed_units = LaunchConfiguration('speed_units')
    pwm_speed_scale = LaunchConfiguration('pwm_speed_scale')
    wheel_base = LaunchConfiguration('wheel_base')
    wheel_radius = LaunchConfiguration('wheel_radius')

    # Config file paths
    nav2_params_file = PathJoinSubstitution([
        bringup_dir, 'config', 'nav2_params.yaml'
    ])
    slam_toolbox_params_file = PathJoinSubstitution([
        bringup_dir, 'config', 'slam_toolbox_params.yaml'
    ])
    rviz_config = PathJoinSubstitution([
        bringup_dir, 'rviz', 'teamp_nav.rviz'
    ])

# Inline URDF - 2026-07-01 aligned with /root/teamp_nav_ws/src/mini_tank_robot.urdf
    # Old link name laser_link + position (0,0,0.05) mismatched real radar position:
    #   slam_toolbox TF cache base_link->laser_link edge buffer=0 -> map not accumulating
    # Real radar params from mini_tank_robot.urdf (SolidWorks export, auto mirror flip):
    #   xyz = 0.0279882295123445 -5.40628963424597E-05 0.0960241837414311
    #   rpy = 0 0 pi   (radar +X points to base_link -X)
    # Mesh/inertial simplified; only TF preserved.
    robot_description = '''
<robot name="teamp_robot">
  <link name="base_footprint"/>
  <link name="base_link"/>
  <joint name="base_footprint_to_base_link" type="fixed">
    <parent link="base_footprint"/>
    <child link="base_link"/>
    <origin xyz="0 0 0.027" rpy="0 0 0"/>
  </joint>
  <link name="laser"/>
  <joint name="laser_joint" type="fixed">
    <parent link="base_link"/>
    <child link="laser"/>
    <origin xyz="-0.040 -5.40628963424597E-05 0.0960241837414311"
            rpy="0 0 3.14159265358979"/>
  </joint>
</robot>
'''

    ld = LaunchDescription([
        arg_rviz,
        arg_slam,
        arg_map,
        arg_lidar_port,
        arg_lidar_baudrate,
        arg_stm32_port,
        arg_stm32_protocol,
        arg_speed_units,
        arg_pwm_scale,
        arg_wheel_base,
        arg_wheel_radius,

        # ---- Robot State Publisher ----
        Node(
            package='robot_state_publisher',
            executable='robot_state_publisher',
            parameters=[{'robot_description': robot_description}],
            output='screen',
        ),

        # ---- Custom LiDAR Driver ----
        Node(
            package='teamp_lidar_driver',
            executable='lidar_driver_node',
            name='teamp_lidar_driver',
            parameters=[{
                'port': lidar_port,
                'baudrate': lidar_baudrate,   # N10P 出厂 256000
                'frame_id': 'laser',          # aligned with URDF link + scan_fixed header.frame_id
                'range_min': 0.02,
                'range_max': 8.0,
                'scan_frequency': 2.0,
            }],
            output='screen',
        ),
        # ---- full_bridge.py (STM32 ↔ /odom + /teamp_imu, 替代 serial_bridge) ----
        TimerAction(
            period=5.0,
            actions=[
                ExecuteProcess(
                    cmd=['python3', '-u', '/home/sunrise/teamp_onekey/full_bridge.py'],
                    name='full_bridge',
                    output='screen',
                ),
            ],
        ),


        # ---- tf_stamper: 重写 /scan header.stamp -> /scan_fixed (避免 N10P 雷达老时间戳) ----
        # 替代之前 launch 外手启: slam_toolbox 需要 current header.stamp 才能吃 scan
        ExecuteProcess(
            cmd=['python3', '-u', '/home/sunrise/teamp_onekey/tf_stamper.py'],
            name='tf_stamper',
            output='screen',
        ),


        # ---- Serial Bridge (RDK X5 ↔ STM32) ----
        # NOTE: teamp_serial_bridge 已停用（full_bridge.py 替代）
        # 它会在 port=/dev/ttyACM_DISABLED 时仍发 stale TF 导致地图抖动

        # ---- slam_toolbox: online mapping (slam:=True, 替换 cartographer) ----
        # async_slam_toolbox_node = 纯 mapping 模式, 启动后建图 + 发布 map→odom TF
        # 延迟 10s: lidar_driver / full_bridge 先起来把 TF cache 填满
        TimerAction(
            period=10.0,
            actions=[
                Node(
                    package='slam_toolbox',
                    executable='async_slam_toolbox_node',
                    name='slam_toolbox',
                    parameters=[slam_toolbox_params_file, {'use_sim_time': False}],
                    remappings=[('/scan', '/scan_fixed')],
                    condition=IfCondition(slam),
                    respawn=True,             # 2026-06-30: Karto FATAL 后自动拉起, 不再卡死在地图一帧
                    output='screen',
                ),
            ],
        ),

#         # ---- Serial Bridge: full_bridge.py (STM32 ↔ /odom) ----
#         # 发布 /odom + odom→base_link TF
#         # TPM=2516 (1560 ticks/motor ÷ 0.62m 履带周长), WB=0.252m (两驱动轮中心距)
#         TimerAction(
#             period=5.0,
#             actions=[
#                 ExecuteProcess(
#                     cmd=['python3', '/home/sunrise/teamp_onekey/full_bridge.py'],
#                     name='full_bridge',
#                     output='screen',
#                 ),
#             ],
#         ),

        # slam_toolbox localization 模式 (slam:=False 时启动)
        # map_server 由 nav2_bringup 的 navigation_launch.py 通过 yaml_filename 自动启动
        Node(
            package='slam_toolbox',
            executable='localization_slam_toolbox_node',
            name='slam_toolbox',
            parameters=[slam_toolbox_params_file, {'use_sim_time': False}],
            remappings=[
                ('/scan', '/scan_fixed'),
            ],
            condition=UnlessCondition(slam),
                    respawn=True,
            output='screen',
        ),

        # ---- Nav2 Navigation Stack ----
        # 延后 20s 启动: 给 slam_toolbox 留时间建图出 /map + 填 TF cache,
        # 否则 costmap 会一直报 "extrapolation into the past"
        TimerAction(
            period=20.0,
            actions=[
                IncludeLaunchDescription(
                    PythonLaunchDescriptionSource(
                        os.path.join(nav2_bringup_dir, 'launch', 'navigation_launch.py')
                    ),
            launch_arguments={
                'use_sim_time': 'false',
                'autostart': 'true',
                'params_file': nav2_params_file,
                # costmap / planner / controller 等 nav2 节点都是 ComposableNode, 必须用 composable container 加载,
                # 否则 costmap_2d 节点不会启动 → nav2 path planning 不可用
                # 用独立进程不用 composable (避免 nav2_container 没启导致 nav2 节点全死)
                'use_composition': 'False',
                'use_respawn': 'False',
                'container_name': 'nav2_container',
                # 传 map 给 nav2_bringup,这样 slam:=False 时会自动启 map_server 加载地图
                'map': LaunchConfiguration('map'),
            }.items(),
                ),
            ],
        ),

        # ---- RViz (optional) ----
        Node(
            package='rviz2',
            executable='rviz2',
            name='rviz2',
            arguments=['-d', rviz_config],
            condition=IfCondition(rviz_enabled),
            output='screen',
        ),

        # ---- Foxglove Bridge (浏览器可视化, 默认 8765 端口) ----
        # 浏览器打开 http://<板IP>:8765 即可看 /scan /map /tf /odom 全栈
        ExecuteProcess(
            cmd=['ros2', 'launch', 'foxglove_bridge', 'foxglove_bridge_launch.xml', 'port:=8765'],
            name='foxglove_bridge',
            output='screen',
        ),
    ])

    return ld
