#!/usr/bin/env python3
"""
teamp Robot Navigation Bringup
===============================
Launch all nodes for autonomous navigation:
  - Custom LiDAR driver (USB serial LiDAR → /scan)
  - Serial bridge (RDK ↔ STM32)
  - Navigation node (A* global planner + DWA local planner)
  - RViz visualization (optional, disabled for headless boards)
"""

import os
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, IncludeLaunchDescription, LogInfo
from launch.substitutions import LaunchConfiguration, PathJoinSubstitution
from launch.conditions import IfCondition
from launch_ros.actions import Node
from ament_index_python.packages import get_package_share_directory


def generate_launch_description():
    # Declare launch arguments
    arg_rviz = DeclareLaunchArgument(
        'rviz', default_value='false',
        description='Launch RViz2 for visualization (set to true if display is available)'
    )
    arg_lidar_port = DeclareLaunchArgument(
        'lidar_port', default_value='/dev/rdk_lidar',
        description='LiDAR serial port'
    )
    arg_stm32_port = DeclareLaunchArgument(
        'stm32_port', default_value='/dev/rdk_stm32',
        description='STM32 serial port'
    )
    arg_stm32_protocol = DeclareLaunchArgument(
        'stm32_protocol', default_value='wheeltec_c30d',
        description='STM32 protocol: wheeltec_c30d, balance_car, legacy_7b, aa_c8, or auto'
    )

    rviz_enabled = LaunchConfiguration('rviz')
    lidar_port = LaunchConfiguration('lidar_port')
    stm32_port = LaunchConfiguration('stm32_port')
    stm32_protocol = LaunchConfiguration('stm32_protocol')

    rviz_config = PathJoinSubstitution([
        get_package_share_directory('teamp_bringup'),
        'rviz', 'teamp_nav.rviz'
    ])

    return LaunchDescription([
        arg_rviz,
        arg_lidar_port,
        arg_stm32_port,
        arg_stm32_protocol,

        # --- Robot URDF ---
        Node(
            package='robot_state_publisher',
            executable='robot_state_publisher',
            name='robot_state_publisher',
            parameters=[{
                'robot_description': '''
<?xml version="1.0"?>
<robot name="teamp_robot">
  <link name="base_link">
    <visual>
      <geometry><box size="0.30 0.24 0.10"/></geometry>
      <origin xyz="0 0 0" rpy="0 0 0"/>
    </visual>
    <inertial>
      <mass value="2.0"/>
      <inertia ixx="0.01" iyy="0.01" izz="0.01" ixy="0" ixz="0" iyz="0"/>
    </inertial>
  </link>
  <link name="laser_link">
    <visual>
      <geometry><cylinder radius="0.02" length="0.02"/></geometry>
    </visual>
  </link>
  <joint name="laser_joint" type="fixed">
    <parent link="base_link"/>
    <child link="laser_link"/>
    <origin xyz="0 0 0.05" rpy="0 0 0"/>
  </joint>
</robot>
''',
            }],
            output='screen',
        ),

        # --- Custom LiDAR Driver ---
        Node(
            package='teamp_lidar_driver',
            executable='lidar_driver_node',
            name='teamp_lidar_driver',
            parameters=[{
                'port': lidar_port,
                'baudrate': 230400,
                'frame_id': 'laser_link',
                'range_min': 0.02,
                'range_max': 8.0,
                'scan_frequency': 6.0,
            }],
            output='screen',
        ),

        # --- TF: base_link ↔ laser_link ---
        Node(
            package='tf2_ros',
            executable='static_transform_publisher',
            name='static_tf_laser',
            arguments=['0', '0', '0.05', '0', '0', '0', '1',
                       'base_link', 'laser_link'],
        ),

        # --- Serial Bridge (RDK X5 ↔ STM32F407) ---
        Node(
            package='teamp_serial_bridge',
            executable='serial_bridge_node',
            name='teamp_serial_bridge',
            parameters=[{
                'port': stm32_port,
                'baudrate': 115200,
                'stm32_protocol': stm32_protocol,
                'wheel_base': 0.240,
                'wheel_radius': 0.0325,
                'encoder_ppr': 1140,
                'gear_ratio': 30,
            }],
            output='screen',
        ),

        # --- Navigation Node (A* + DWA) ---
        Node(
            package='teamp_navigation',
            executable='navigation_node',
            name='teamp_navigation',
            parameters=[{
                'publish_costmap': True,
                'costmap_width': 10.0,
                'costmap_height': 10.0,
                'costmap_resolution': 0.05,
                'inflation_radius': 0.3,
                'robot_radius': 0.15,
                'control_frequency': 20.0,
            }],
            output='screen',
        ),

        # --- RViz (optional, disabled by default for headless boards) ---
        Node(
            package='rviz2',
            executable='rviz2',
            name='rviz2',
            arguments=['-d', rviz_config],
            condition=IfCondition(rviz_enabled),
            output='screen',
        ),

        LogInfo(msg='\n=== teamp Navigation System Ready ===\n'
                     'LiDAR → /scan | Odom → /odom | cmd_vel → STM32\n'
                     'Use: ros2 topic pub /goal_pose ... or RViz (rviz:=true)'),
    ])
