#!/usr/bin/env python3
"""
Costmap Layer
=============
2D costmap with obstacle and inflation layers for navigation.
"""

import math
import numpy as np
from typing import List, Tuple
from sensor_msgs.msg import LaserScan


class Costmap:
    """2D grid-based costmap with obstacle and inflation layers."""

    def __init__(
        self,
        width_m: float = 10.0,
        height_m: float = 10.0,
        resolution: float = 0.05,
        origin_x: float = -5.0,
        origin_y: float = -5.0,
        inflation_radius: float = 0.3,
        obstacle_cost: int = 254,
    ):
        self.resolution = resolution
        self.width = int(width_m / resolution)
        self.height = int(height_m / resolution)
        self.origin_x = origin_x
        self.origin_y = origin_y
        self.inflation_radius_cells = int(inflation_radius / resolution)
        self.obstacle_cost = obstacle_cost

        # 2D grid: 0 = free, 1-253 = cost, 254 = obstacle, 255 = unknown
        self.grid = np.zeros((self.height, self.width), dtype=np.uint8)

        # Subscribers to update
        self._scan_callback = None

    def world_to_grid(self, wx: float, wy: float) -> Tuple[int, int]:
        """Convert world coordinates to grid cell indices."""
        gx = int((wx - self.origin_x) / self.resolution)
        gy = int((wy - self.origin_y) / self.resolution)
        return max(0, min(self.width - 1, gx)), max(0, min(self.height - 1, gy))

    def grid_to_world(self, gx: int, gy: int) -> Tuple[float, float]:
        """Convert grid cell to world center coordinates."""
        wx = gx * self.resolution + self.origin_x + self.resolution / 2.0
        wy = gy * self.resolution + self.origin_y + self.resolution / 2.0
        return wx, wy

    def update_from_scan(self, scan: LaserScan, robot_x: float, robot_y: float, robot_theta: float):
        """Update costmap from laser scan data."""
        # Clear previous scan obstacles (only within scan range)
        # We'll just add new obstacles on top

        angles = np.linspace(scan.angle_min, scan.angle_max, len(scan.ranges))

        for i, (angle, dist) in enumerate(zip(angles, scan.ranges)):
            if dist < scan.range_min or dist > scan.range_max:
                continue

            # Convert to world coordinates
            world_angle = robot_theta + angle
            ox = robot_x + dist * math.cos(world_angle)
            oy = robot_y + dist * math.sin(world_angle)

            gx, gy = self.world_to_grid(ox, oy)
            if 0 <= gx < self.width and 0 <= gy < self.height:
                self.grid[gy, gx] = self.obstacle_cost

    def inflate_obstacles(self):
        """Apply inflation layer around obstacles."""
        # Find all obstacle cells
        obstacle_mask = self.grid == self.obstacle_cost

        # Brute force inflation for simplicity
        # For each obstacle cell, mark nearby cells with decreasing cost
        obstacle_indices = np.argwhere(obstacle_mask)
        cost_grid = np.zeros_like(self.grid, dtype=np.float32)

        for oy, ox in obstacle_indices:
            y_min = max(0, oy - self.inflation_radius_cells)
            y_max = min(self.height, oy + self.inflation_radius_cells + 1)
            x_min = max(0, ox - self.inflation_radius_cells)
            x_max = min(self.width, ox + self.inflation_radius_cells + 1)

            for y in range(y_min, y_max):
                for x in range(x_min, x_max):
                    dist = math.sqrt((y - oy) ** 2 + (x - ox) ** 2) * self.resolution
                    if dist <= self.inflation_radius_cells * self.resolution:
                        # Linear cost decay from obstacle outward
                        cost = max(0, int(self.obstacle_cost * (1.0 - dist / (self.inflation_radius_cells * self.resolution))))
                        if cost > cost_grid[y, x]:
                            cost_grid[y, x] = cost

        # Apply inflation costs (don't overwrite actual obstacles)
        actual_obstacles = self.grid == self.obstacle_cost
        self.grid = np.maximum(cost_grid.astype(np.uint8), self.grid)
        self.grid[actual_obstacles] = self.obstacle_cost

    def clear(self):
        """Reset the costmap."""
        self.grid.fill(0)

    def is_free(self, gx: int, gy: int) -> bool:
        """Check if a cell is traversable (not obstacle)."""
        if 0 <= gx < self.width and 0 <= gy < self.height:
            return self.grid[gy, gx] < self.obstacle_cost
        return False

    def get_cost(self, gx: int, gy: int) -> int:
        """Get cost at cell."""
        if 0 <= gx < self.width and 0 <= gy < self.height:
            return int(self.grid[gy, gx])
        return 255

    def world_is_free(self, wx: float, wy: float) -> bool:
        """Check if world position is free."""
        gx, gy = self.world_to_grid(wx, wy)
        return self.is_free(gx, gy)

    def world_get_cost(self, wx: float, wy: float) -> int:
        """Get cost at world position."""
        gx, gy = self.world_to_grid(wx, wy)
        return self.get_cost(gx, gy)


class CostmapConfig:
    """Configuration for the costmap."""
    def __init__(
        self,
        width_m: float = 10.0,
        height_m: float = 10.0,
        resolution: float = 0.05,
        inflation_radius: float = 0.3,
        robot_radius: float = 0.15,
    ):
        self.width_m = width_m
        self.height_m = height_m
        self.resolution = resolution
        self.inflation_radius = inflation_radius
        self.robot_radius = robot_radius
