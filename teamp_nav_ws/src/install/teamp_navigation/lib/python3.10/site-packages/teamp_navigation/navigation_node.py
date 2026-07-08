#!/usr/bin/env python3
"""
RDK Navigation Node
===================
Main navigation node that coordinates:
- LiDAR /scan → costmap update
- /map + /tf → localization (pose estimate)
- Goal pose → A* global planning → DWA local planning → /cmd_vel
- RViz visualization markers
"""

import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, ReliabilityPolicy, DurabilityPolicy
from geometry_msgs.msg import Twist, PoseStamped, PoseWithCovarianceStamped, Point, Quaternion
from nav_msgs.msg import Odometry, OccupancyGrid, MapMetaData, Path
from sensor_msgs.msg import LaserScan
from visualization_msgs.msg import Marker, MarkerArray
from tf2_ros import Buffer, TransformListener
import tf_transformations
import math
import numpy as np
from typing import List, Tuple

from .costmap import Costmap, CostmapConfig
from .global_planner import AStarPlanner
from .local_planner import DWAPlanner


class NavigationNode(Node):
    """Main navigation node."""

    def __init__(self):
        super().__init__('teamp_navigation')

        # --- Parameters ---
        self.declare_parameter('map_frame', 'map')
        self.declare_parameter('odom_frame', 'odom')
        self.declare_parameter('base_frame', 'base_link')
        self.declare_parameter('robot_radius', 0.15)
        self.declare_parameter('control_frequency', 20.0)
        self.declare_parameter('costmap_width', 10.0)
        self.declare_parameter('costmap_height', 10.0)
        self.declare_parameter('costmap_resolution', 0.05)
        self.declare_parameter('inflation_radius', 0.3)
        self.declare_parameter('publish_costmap', True)

        self.map_frame = self.get_parameter('map_frame').value
        self.odom_frame = self.get_parameter('odom_frame').value
        self.base_frame = self.get_parameter('base_frame').value
        self.publish_costmap = self.get_parameter('publish_costmap').value

        # TF
        self.tf_buffer = Buffer()
        self.tf_listener = TransformListener(self.tf_buffer, self)

        # Navigation state
        self.current_scan: LaserScan | None = None
        self.global_path: List[Tuple[float, float]] = []
        self.active_goal: Tuple[float, float, float] | None = None  # x, y, theta
        self.is_navigating = False
        self.last_replan_time = 0.0
        self.replan_interval = 0.5  # Replan every 0.5s

        # Robot pose (in odom frame from /odom, transformed to /map if /map→/odom exists)
        self.robot_x = 0.0
        self.robot_y = 0.0
        self.robot_theta = 0.0
        self.robot_vx = 0.0
        self.robot_vth = 0.0

        # Has map (from SLAM or set 2D pose)?
        self.has_map_transform = False

        # --- Costmap ---
        cm_config = CostmapConfig(
            width_m=self.get_parameter('costmap_width').value,
            height_m=self.get_parameter('costmap_height').value,
            resolution=self.get_parameter('costmap_resolution').value,
            inflation_radius=self.get_parameter('inflation_radius').value,
            robot_radius=self.get_parameter('robot_radius').value,
        )
        self.costmap = Costmap(
            width_m=cm_config.width_m,
            height_m=cm_config.height_m,
            resolution=cm_config.resolution,
            origin_x=-cm_config.width_m / 2.0,
            origin_y=-cm_config.height_m / 2.0,
            inflation_radius=cm_config.inflation_radius,
        )
        self.global_planner = AStarPlanner(self.costmap)
        self.local_planner = DWAPlanner(self.costmap)

        # --- QoS ---
        sensor_qos = QoSProfile(depth=10, reliability=ReliabilityPolicy.BEST_EFFORT)
        latched_qos = QoSProfile(
            depth=1,
            reliability=ReliabilityPolicy.RELIABLE,
            durability=DurabilityPolicy.TRANSIENT_LOCAL,
        )

        # --- Subscribers ---
        self.scan_sub = self.create_subscription(
            LaserScan, '/scan', self.scan_callback, sensor_qos)
        self.goal_sub = self.create_subscription(
            PoseStamped, '/goal_pose', self.goal_callback, 10)
        self.initialpose_sub = self.create_subscription(
            PoseWithCovarianceStamped, '/initialpose', self.initialpose_callback, 10)
        self.odom_sub = self.create_subscription(
            Odometry, '/odom', self.odom_callback, sensor_qos)

        # --- Publishers ---
        self.cmd_vel_pub = self.create_publisher(Twist, '/cmd_vel', 10)

        # Costmap visualization
        self.costmap_pub = self.create_publisher(OccupancyGrid, '/costmap', latched_qos)

        # Path visualization
        self.path_pub = self.create_publisher(Path, '/planned_path', 10)
        self.marker_pub = self.create_publisher(MarkerArray, '/navigation_markers', 10)

        # --- Timer ---
        freq = self.get_parameter('control_frequency').value
        self.control_timer = self.create_timer(1.0 / freq, self.control_loop)
        self.costmap_timer = self.create_timer(2.0, self.publish_costmap_viz)
        self.path_visual_timer = self.create_timer(1.0, self.publish_path_viz)

        self.get_logger().info('Navigation Node started')
        self.get_logger().info('Set a 2D Nav Goal in RViz or publish to /goal_pose')
        self.get_logger().info('Use "2D Pose Estimate" in RViz to initialize position')

    def get_robot_pose_in_map(self) -> Tuple[float, float, float] | None:
        """Get robot pose in the map frame."""
        try:
            if self.tf_buffer.can_transform(
                self.map_frame, self.base_frame, rclpy.time.Time()
            ):
                t = self.tf_buffer.lookup_transform(
                    self.map_frame, self.base_frame, rclpy.time.Time())
                self.has_map_transform = True
                x = t.transform.translation.x
                y = t.transform.translation.y
                q = t.transform.rotation
                _, _, theta = tf_transformations.euler_from_quaternion([q.x, q.y, q.z, q.w])
                return (x, y, theta)
        except Exception:
            pass
        return None

    def scan_callback(self, msg: LaserScan):
        """Update costmap with new laser scan data."""
        self.current_scan = msg
        pose_map = self.get_robot_pose_in_map()
        if pose_map:
            rx, ry, rtheta = pose_map
            self.costmap.update_from_scan(msg, rx, ry, rtheta)
        else:
            # Use odom position as fallback
            self.costmap.update_from_scan(msg, self.robot_x, self.robot_y, self.robot_theta)

    def odom_callback(self, msg: Odometry):
        """Update robot state from odometry."""
        self.robot_x = msg.pose.pose.position.x
        self.robot_y = msg.pose.pose.position.y
        q = msg.pose.pose.orientation
        _, _, self.robot_theta = tf_transformations.euler_from_quaternion(
            [q.x, q.y, q.z, q.w])
        self.robot_vx = msg.twist.twist.linear.x
        self.robot_vth = msg.twist.twist.angular.z

    def goal_callback(self, msg: PoseStamped):
        """Handle navigation goal."""
        goal_x = msg.pose.position.x
        goal_y = msg.pose.position.y
        q = msg.pose.orientation
        _, _, goal_theta = tf_transformations.euler_from_quaternion(
            [q.x, q.y, q.z, q.w])

        self.get_logger().info(f'New navigation goal: ({goal_x:.2f}, {goal_y:.2f}, {goal_theta:.2f})')
        self.active_goal = (goal_x, goal_y, goal_theta)
        self.is_navigating = True
        self.replan_path()

    def initialpose_callback(self, msg: PoseWithCovarianceStamped):
        """Handle 2D pose estimate from RViz."""
        self.get_logger().info('Received initial pose estimate')
        # The pose is published to /initialpose and picked up by Cartographer/SLAM

    def replan_path(self):
        """Recompute the global path from current pose to goal."""
        if not self.active_goal:
            return

        pose = self.get_robot_pose_in_map() or (self.robot_x, self.robot_y, self.robot_theta)
        sx, sy, _ = pose
        gx, gy, _ = self.active_goal

        self.costmap.inflate_obstacles()
        path = self.global_planner.plan(sx, sy, gx, gy)

        if path:
            self.global_path = path
            self.get_logger().info(f'Path found: {len(path)} waypoints')
            self.last_replan_time = self.get_clock().now().nanoseconds / 1e9
        else:
            self.get_logger().warn('No path found! Obstacle or goal unreachable.')
            self.global_path = []

    def control_loop(self):
        """Main control loop: compute and publish velocity commands."""
        now = self.get_clock().now().nanoseconds / 1e9

        # Replan periodically
        if self.is_navigating and now - self.last_replan_time > self.replan_interval:
            self.replan_path()

        if not self.is_navigating or not self.active_goal:
            return

        if not self.global_path:
            # Publish zero velocity if no path
            self.cmd_vel_pub.publish(Twist())
            return

        # Get robot pose
        pose = self.get_robot_pose_in_map() or (self.robot_x, self.robot_y, self.robot_theta)
        rx, ry, rtheta = pose

        # Check if at goal
        gx, gy, gtheta = self.active_goal
        dist_to_goal = math.sqrt((rx - gx) ** 2 + (ry - gy) ** 2)
        if dist_to_goal < self.local_planner.goal_dist_tolerance:
            self.get_logger().info('Goal reached!')
            self.cmd_vel_pub.publish(Twist())
            self.is_navigating = False
            self.active_goal = None
            self.global_path = []
            return

        # Compute velocity using DWA
        twist = self.local_planner.compute_velocity(
            current_vx=self.robot_vx,
            current_vth=self.robot_vth,
            robot_x=rx,
            robot_y=ry,
            robot_theta=rtheta,
            global_path=self.global_path,
            goal_x=gx,
            goal_y=gy,
        )

        self.cmd_vel_pub.publish(twist)

    def publish_costmap_viz(self):
        """Publish costmap as OccupancyGrid for RViz."""
        if not self.publish_costmap:
            return

        grid = OccupancyGrid()
        grid.header.stamp = self.get_clock().now().to_msg()
        grid.header.frame_id = 'map' if self.has_map_transform else self.odom_frame

        grid.info = MapMetaData()
        grid.info.resolution = self.costmap.resolution
        grid.info.width = self.costmap.width
        grid.info.height = self.costmap.height
        grid.info.origin.position.x = self.costmap.origin_x
        grid.info.origin.position.y = self.costmap.origin_y

        # Convert uint8 grid to int8 OccupancyGrid (0-100)
        # 0 = free, 100 = occupied, -1 = unknown
        occ_data = np.clip(self.costmap.grid.astype(np.int32) * 100 // 255, 0, 100)
        occ_data[self.costmap.grid == 0] = 0
        occ_data[self.costmap.grid >= 254] = 100
        grid.data = occ_data.flatten().tolist()

        self.costmap_pub.publish(grid)

    def publish_path_viz(self):
        """Publish global path as nav_msgs/Path for RViz."""
        if not self.global_path:
            return

        path_msg = Path()
        path_msg.header.stamp = self.get_clock().now().to_msg()
        path_msg.header.frame_id = 'map' if self.has_map_transform else self.odom_frame

        for wx, wy in self.global_path:
            pose = PoseStamped()
            pose.header = path_msg.header
            pose.pose.position.x = wx
            pose.pose.position.y = wy
            pose.pose.position.z = 0.0
            pose.pose.orientation.w = 1.0
            path_msg.poses.append(pose)

        self.path_pub.publish(path_msg)

    def destroy_node(self):
        # Stop robot on shutdown
        self.cmd_vel_pub.publish(Twist())
        super().destroy_node()


def main(args=None):
    rclpy.init(args=args)
    node = NavigationNode()
    try:
        rclpy.spin(node)
    except (KeyboardInterrupt, rclpy.executors.ExternalShutdownException):
        pass
    finally:
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()
