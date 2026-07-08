#!/usr/bin/env python3
"""
Global Planner - A* Pathfinding
================================
A* search algorithm on the costmap grid for global path planning.
"""

import math
import heapq
from typing import List, Tuple
from .costmap import Costmap


class AStarPlanner:
    """A* pathfinding on a 2D grid costmap."""

    def __init__(self, costmap: Costmap):
        self.costmap = costmap
        self.resolution = costmap.resolution

    def plan(
        self,
        start_wx: float, start_wy: float,
        goal_wx: float, goal_wy: float,
    ) -> List[Tuple[float, float]]:
        """
        Plan a path from start to goal.
        Returns list of (x, y) waypoints in world coordinates.
        """
        # Convert to grid coordinates
        sx, sy = self.costmap.world_to_grid(start_wx, start_wy)
        gx, gy = self.costmap.world_to_grid(goal_wx, goal_wy)

        # Quick bounds check
        if not (0 <= sx < self.costmap.width and 0 <= sy < self.costmap.height and
                0 <= gx < self.costmap.width and 0 <= gy < self.costmap.height):
            return []

        # Check if goal is free
        if not self.costmap.is_free(gx, gy):
            # Find closest free cell to goal
            gx, gy = self._find_closest_free(gx, gy, max_search=20)
            if gx is None:
                return []

        # A* search
        open_set = []
        heapq.heappush(open_set, (0.0, sx, sy))

        came_from = {}
        g_score = { (sx, sy): 0.0 }
        f_score = { (sx, sy): self._heuristic(sx, sy, gx, gy) }

        # 8-connected grid
        neighbors = [(-1, 0), (1, 0), (0, -1), (0, 1),
                     (-1, -1), (-1, 1), (1, -1), (1, 1)]

        max_iterations = 50000
        iterations = 0

        while open_set and iterations < max_iterations:
            iterations += 1
            current_f, cx, cy = heapq.heappop(open_set)

            if (cx, cy) == (gx, gy):
                return self._reconstruct_path(came_from, (cx, cy), start_wx, start_wy)

            for dx, dy in neighbors:
                nx, ny = cx + dx, cy + dy

                if not (0 <= nx < self.costmap.width and 0 <= ny < self.costmap.height):
                    continue
                if not self.costmap.is_free(nx, ny):
                    continue

                # Movement cost
                move_cost = math.sqrt(dx * dx + dy * dy) * self.resolution
                # Add costmap cost penalty
                cell_cost = self.costmap.get_cost(nx, ny)
                if cell_cost > 200:
                    continue  # Treat high cost as obstacle

                tentative_g = g_score[(cx, cy)] + move_cost + cell_cost * 0.01

                if (nx, ny) not in g_score or tentative_g < g_score[(nx, ny)]:
                    came_from[(nx, ny)] = (cx, cy)
                    g_score[(nx, ny)] = tentative_g
                    f = tentative_g + self._heuristic(nx, ny, gx, gy)
                    heapq.heappush(open_set, (f, nx, ny))

        return []  # No path found

    def _heuristic(self, ax: int, ay: int, bx: int, by: int) -> float:
        """Euclidean distance heuristic."""
        return math.sqrt((ax - bx) ** 2 + (ay - by) ** 2) * self.resolution

    def _reconstruct_path(
        self, came_from: dict, current: Tuple[int, int],
        start_wx: float, start_wy: float
    ) -> List[Tuple[float, float]]:
        """Reconstruct path from A* result and convert to world coords."""
        path_cells = [current]
        while current in came_from:
            current = came_from[current]
            path_cells.append(current)
        path_cells.reverse()

        # Convert to world coordinates and smooth
        path = []
        for gx, gy in path_cells:
            wx, wy = self.costmap.grid_to_world(gx, gy)
            path.append((wx, wy))

        # Ensure start and end are exact
        if path:
            path[0] = (start_wx, start_wy)

        # Simplify: remove collinear intermediate points
        path = self._simplify_path(path)

        return path

    def _simplify_path(self, path: List[Tuple[float, float]]) -> List[Tuple[float, float]]:
        """Remove collinear waypoints to smooth the path."""
        if len(path) < 3:
            return path

        simplified = [path[0]]
        for i in range(1, len(path) - 1):
            dx1 = path[i][0] - path[i - 1][0]
            dy1 = path[i][1] - path[i - 1][1]
            dx2 = path[i + 1][0] - path[i][0]
            dy2 = path[i + 1][1] - path[i][1]

            # Check if points are collinear (cross product near zero)
            cross = abs(dx1 * dy2 - dy1 * dx2)
            if cross > self.resolution * 0.5:
                simplified.append(path[i])

        simplified.append(path[-1])
        return simplified

    def _find_closest_free(
        self, gx: int, gy: int, max_search: int = 10
    ) -> Tuple[int, int] | Tuple[None, None]:
        """Find the closest free cell to (gx, gy) within search radius."""
        for r in range(1, max_search + 1):
            for dx in range(-r, r + 1):
                for dy in range(-r, r + 1):
                    nx, ny = gx + dx, gy + dy
                    if (0 <= nx < self.costmap.width and
                        0 <= ny < self.costmap.height and
                        self.costmap.is_free(nx, ny)):
                        return nx, ny
        return None, None
