#!/usr/bin/env python3
"""
Local Planner - Dynamic Window Approach (DWA)
==============================================
Generates velocity commands to follow the global path while avoiding obstacles.
"""

import math
import numpy as np
from typing import List, Tuple
from .costmap import Costmap
from geometry_msgs.msg import Twist


class DWAPlanner:
    """
    Dynamic Window Approach local planner.
    Samples velocity pairs (v, w) and picks the best one.
    """

    def __init__(self, costmap: Costmap, config: dict = None):
        self.costmap = costmap

        # --- DWA Parameters ---
        self.max_vel_x = 0.5          # m/s
        self.min_vel_x = -0.2         # m/s (backward)
        self.max_vel_theta = 1.0      # rad/s
        self.min_vel_theta = -1.0     # rad/s
        self.acc_vel_x = 0.5          # m/s²
        self.acc_vel_theta = 1.0      # rad/s²
        self.vx_resolution = 0.05     # velocity sample resolution
        self.vth_resolution = 0.1     # angular velocity sample resolution
        self.dt = 0.2                 # simulation time step (s)
        self.predict_time = 1.5       # total prediction time (s)
        self.robot_radius = 0.15      # m

        # Scoring weights
        self.w_heading = 0.8          # alignment with goal
        self.w_velocity = 0.2         # prefer high speed
        self.w_obstacle = 0.5         # obstacle clearance
        self.w_path_dist = 1.0        # distance to global path
        self.w_goal_dist = 0.3        # distance to goal

        # Goal tolerance
        self.goal_dist_tolerance = 0.15  # m
        self.goal_angle_tolerance = 0.15 # rad

        # Override with config
        if config:
            for key, val in config.items():
                if hasattr(self, key):
                    setattr(self, key, val)

    def compute_velocity(
        self,
        current_vx: float,
        current_vth: float,
        robot_x: float,
        robot_y: float,
        robot_theta: float,
        global_path: List[Tuple[float, float]],
        goal_x: float,
        goal_y: float,
    ) -> Twist:
        """Compute the best velocity command."""
        # Check if at goal
        dist_to_goal = math.sqrt((robot_x - goal_x) ** 2 + (robot_y - goal_y) ** 2)
        if dist_to_goal < self.goal_dist_tolerance:
            return Twist()  # Stop

        # Get lookahead point on path
        lookahead = self._get_lookahead_point(robot_x, robot_y, global_path, lookahead_dist=0.3)

        # Dynamic window
        dw = self._calc_dynamic_window(current_vx, current_vth)

        # Sample velocities
        best_twist = Twist()
        best_score = -float('inf')

        vx_samples = np.arange(dw[0], dw[1] + self.vx_resolution / 2, self.vx_resolution)
        vth_samples = np.arange(dw[2], dw[3] + self.vth_resolution / 2, self.vth_resolution)

        for vx in vx_samples:
            for vth in vth_samples:
                # Simulate trajectory
                traj = self._simulate_trajectory(robot_x, robot_y, robot_theta, vx, vth)

                # Score
                heading_score = self._calc_heading_score(traj, lookahead if lookahead else (goal_x, goal_y))
                vel_score = abs(vx) / self.max_vel_x if self.max_vel_x > 0 else 0
                obs_score = self._calc_obstacle_score(traj)
                path_score = self._calc_path_distance_score(traj, global_path)
                goal_dist = math.sqrt((traj[-1][0] - goal_x) ** 2 + (traj[-1][1] - goal_y) ** 2)

                score = (
                    self.w_heading * heading_score +
                    self.w_velocity * vel_score +
                    self.w_obstacle * obs_score +
                    self.w_path_dist * path_score +
                    self.w_goal_dist * (1.0 / (1.0 + goal_dist))
                )

                if obs_score < 0.01:  # Collision, penalize heavily
                    score = -10000

                if score > best_score:
                    best_score = score
                    best_twist.linear.x = float(vx)
                    best_twist.angular.z = float(vth)

        return best_twist

    def _calc_dynamic_window(self, current_vx: float, current_vth: float) -> Tuple[float, float, float, float]:
        """Calculate the dynamic window [vx_min, vx_max, vth_min, vth_max]."""
        # Limits from max velocities
        vs = [self.min_vel_x, self.max_vel_x, self.min_vel_theta, self.max_vel_theta]

        # Limits from acceleration
        vx_min = max(vs[0], current_vx - self.acc_vel_x * self.dt)
        vx_max = min(vs[1], current_vx + self.acc_vel_x * self.dt)
        vth_min = max(vs[2], current_vth - self.acc_vel_theta * self.dt)
        vth_max = min(vs[3], current_vth + self.acc_vel_theta * self.dt)

        return (vx_min, vx_max, vth_min, vth_max)

    def _simulate_trajectory(
        self, x: float, y: float, theta: float, vx: float, vth: float
    ) -> List[Tuple[float, float]]:
        """Simulate the trajectory for predict_time seconds."""
        traj = [(x, y)]
        time_horizon = min(self.predict_time, 2.0)
        steps = int(time_horizon / self.dt)

        for _ in range(steps):
            x += vx * math.cos(theta) * self.dt
            y += vx * math.sin(theta) * self.dt
            theta += vth * self.dt
            traj.append((x, y))

        return traj

    def _calc_heading_score(
        self, traj: List[Tuple[float, float]], target: Tuple[float, float]
    ) -> float:
        """Score based on alignment with target direction."""
        if len(traj) < 2:
            return 0.0

        end_x, end_y = traj[-1]
        dx = target[0] - end_x
        dy = target[1] - end_y
        target_angle = math.atan2(dy, dx)

        # Angle from start to end of trajectory
        dx_traj = traj[-1][0] - traj[0][0]
        dy_traj = traj[-1][1] - traj[0][1]
        traj_angle = math.atan2(dy_traj, dx_traj)

        angle_diff = abs(math.atan2(
            math.sin(target_angle - traj_angle),
            math.cos(target_angle - traj_angle)
        ))

        return 1.0 - angle_diff / math.pi

    def _calc_obstacle_score(self, traj: List[Tuple[float, float]]) -> float:
        """Score based on distance to nearest obstacle along trajectory."""
        min_dist = float('inf')

        for px, py in traj:
            cost = self.costmap.world_get_cost(px, py)
            if cost >= 254:
                return 0.0  # Collision

            # Estimate distance from cost
            if cost > 0:
                dist = max(0.1, (254 - cost) * self.costmap.resolution)
                min_dist = min(min_dist, dist)

        if min_dist == float('inf'):
            return 1.0  # No obstacles nearby

        max_safe_dist = 0.5
        return min(1.0, min_dist / max_safe_dist)

    def _calc_path_distance_score(
        self, traj: List[Tuple[float, float]], global_path: List[Tuple[float, float]]
    ) -> float:
        """Score based on how close the trajectory stays to the global path."""
        if not global_path or len(traj) < 2:
            return 0.0

        # Check distance from trajectory midpoint to nearest path point
        mid_x, mid_y = traj[len(traj) // 2]
        min_dist = float('inf')

        for px, py in global_path:
            dist = math.sqrt((mid_x - px) ** 2 + (mid_y - py) ** 2)
            min_dist = min(min_dist, dist)

        max_dist = 0.5
        return max(0.0, 1.0 - min_dist / max_dist)

    def _get_lookahead_point(
        self, rx: float, ry: float, path: List[Tuple[float, float]], lookahead_dist: float = 0.3
    ) -> Tuple[float, float] | None:
        """Get the lookahead point on the path."""
        if not path:
            return None

        # Find the closest point on path
        min_idx = 0
        min_dist = float('inf')
        for i, (px, py) in enumerate(path):
            dist = math.sqrt((rx - px) ** 2 + (ry - py) ** 2)
            if dist < min_dist:
                min_dist = dist
                min_idx = i

        # Look ahead from that point
        accumulated = 0.0
        for i in range(min_idx, len(path)):
            if i > min_idx:
                dx = path[i][0] - path[i - 1][0]
                dy = path[i][1] - path[i - 1][1]
                accumulated += math.sqrt(dx * dx + dy * dy)
                if accumulated >= lookahead_dist:
                    return path[i]

        # Return the end of path
        return path[-1] if path else None
