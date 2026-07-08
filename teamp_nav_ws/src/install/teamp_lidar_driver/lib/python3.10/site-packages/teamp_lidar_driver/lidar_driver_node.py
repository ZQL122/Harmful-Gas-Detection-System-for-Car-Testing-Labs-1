#!/usr/bin/env python3
"""
RDK LiDAR Custom Driver v2
============================
Reads raw serial data from LD-format USB LiDARs (A5 5A protocol).
Publishes /scan (sensor_msgs/LaserScan).

Protocol:
  Frame: A5 5A 3A 10 [seq] [points...] [footer]
  Each point: [intensity, dist_low, dist_high] (3 bytes)
  distance_mm = (dist_high << 8) | dist_low
  Footer: 3 bytes (timestamp/speed/checksum)
"""

import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, ReliabilityPolicy
from sensor_msgs.msg import LaserScan
import serial
import serial.tools.list_ports
import math
import struct
import time
import threading


class LiDARDriverNode(Node):

    SYNC = b'\xA5\x5A\x3A\x10'

    def __init__(self):
        super().__init__('teamp_lidar_driver')

        self.declare_parameter('port', '/dev/ttyACM0')
        self.declare_parameter('baudrate', 230400)
        self.declare_parameter('frame_id', 'laser_link')
        self.declare_parameter('range_min', 0.02)
        self.declare_parameter('range_max', 8.0)
        self.declare_parameter('scan_frequency', 6.0)
        self.declare_parameter('scan_points', 360)
        # Watchdog: 默认关闭。原始实现每 5s 硬关+重开串口,
        # 会造成 ~50ms scan 黑洞, 长时间累积会让 slam_toolbox 漂移。
        # 改为可配置: 打开后只在 buffer 长时间没新数据时才重连。
        self.declare_parameter('enable_watchdog', False)
        self.declare_parameter('watchdog_interval_sec', 60.0)
        self.declare_parameter('watchdog_stale_sec', 10.0)

        port = self.get_parameter('port').value
        baudrate = self.get_parameter('baudrate').value
        self.frame_id = self.get_parameter('frame_id').value
        self.range_min = self.get_parameter('range_min').value
        self.range_max = self.get_parameter('range_max').value
        self.scan_freq = self.get_parameter('scan_frequency').value
        self.scan_points = self.get_parameter('scan_points').value
        self._wd_enabled = self.get_parameter('enable_watchdog').value
        self._wd_interval = self.get_parameter('watchdog_interval_sec').value
        self._wd_stale = self.get_parameter('watchdog_stale_sec').value
        self._last_rx_time = time.time()

        # Data buffer: list of (angle_index, distance_mm, intensity)
        self.scan_buffer = []
        self.buffer_lock = threading.Lock()
        self.point_count = 0

        # Serial
        self.serial = None
        self.running = False
        self.connect_serial(port, baudrate)

        # Publisher
        sensor_qos = QoSProfile(depth=10, reliability=ReliabilityPolicy.BEST_EFFORT)
        self.scan_pub = self.create_publisher(LaserScan, '/scan', sensor_qos)

        # Timer: publish scans periodically
        self.create_timer(1.0 / self.scan_freq, self.publish_scan)
        # Watchdog (默认关闭): 只在串口 buffer 长时间没新数据时才重连,
        # 避免周期性硬关+重开引起的 scan 黑洞 / slam_toolbox 漂移
        if self._wd_enabled:
            self.create_timer(self._wd_interval, self._watchdog)
            self.get_logger().info(
                f'Watchdog ENABLED: interval={self._wd_interval}s, stale={self._wd_stale}s'
            )
        else:
            self.get_logger().info('Watchdog DISABLED (default). Set enable_watchdog:=true to enable.')
        self._wd_port = None
        self._wd_baudrate = None

        self.get_logger().info(
            f'RDK LiDAR Driver v7 (smart-watchdog): {port} @ {baudrate}, frame={self.frame_id}'
        )

    def connect_serial(self, port, baudrate):
        try:
            if port.startswith('auto'):
                ports = serial.tools.list_ports.comports()
                for p in ports:
                    if any(x in p.device for x in ['ttyACM', 'ttyUSB']) and \
                       not any(x in p.description for x in ['STLink', 'ST-Link']):
                        port = p.device
                        break

            self.serial = serial.Serial(
                port=port, baudrate=baudrate,
                bytesize=serial.EIGHTBITS, parity=serial.PARITY_NONE,
                stopbits=serial.STOPBITS_ONE, timeout=0.1,
            )
            self.serial.reset_input_buffer()
            self.serial.reset_output_buffer()
            self.running = True
            self.raw_buffer = bytearray()
            self.point_count = 0

            self._wd_port = port
            self._wd_baudrate = baudrate
            self.get_logger().info(f'Connected to LiDAR on {port}')
            t = threading.Thread(target=self.reader_loop, daemon=True)
            t.start()

        except serial.SerialException as e:
            self.get_logger().error(f'Serial failed: {e}, retrying...')
            self.create_timer(3.0, lambda: self.connect_serial(port, baudrate))

            self.get_logger().warn(f'keep_alive write failed: {e}')


    def _watchdog(self):
        """智能 watchdog: 只在串口长时间没收到新数据时才重连。

        旧版每 5 秒硬关+重开串口, 会造成 scan 黑洞 + slam_toolbox 漂移。
        新版只在 stale_sec 内没收到新字节时才重连 (默认 60s 间隔检查一次)。
        """
        try:
            now = time.time()
            if (now - self._last_rx_time) < self._wd_stale:
                return  # 串口正常, 不动

            port = None; baud = None
            if self.serial:
                try: port = self.serial.port; baud = self.serial.baudrate
                except: pass
            if not port or not baud:
                port = getattr(self, '_wd_port', None)
                baud = getattr(self, '_wd_baudrate', None)
            if not port or not baud:
                self.get_logger().warn('watchdog: no port/baud, skip')
                return

            self.get_logger().warn(
                f'watchdog: no data for {now - self._last_rx_time:.1f}s, reconnecting'
            )
            if self.serial and self.serial.is_open:
                self.serial.close()
            time.sleep(0.3)
            self.serial = serial.Serial(
                port=port, baud=baud,
                bytesize=serial.EIGHTBITS, parity=serial.PARITY_NONE,
                stopbits=serial.STOPBITS_ONE, timeout=0.1,
            )
            self.serial.reset_input_buffer()
            self.serial.reset_output_buffer()
            self.raw_buffer = bytearray()
            self._last_rx_time = time.time()
            self.get_logger().info('watchdog: reconnected')
        except Exception as e:
            self.get_logger().warn(f'watchdog failed: {e}')

    def reader_loop(self):
        """Read serial data and extract frames."""
        while self.running and self.serial and self.serial.is_open:
            try:
                # CH340 on Linux sometimes triggers select() but read() returns 0.
                # Just ignore that and keep reading - data arrives next cycle.
                chunk = self.serial.read(1024)
                if chunk:
                    self.raw_buffer.extend(chunk)
                    self._last_rx_time = time.time()
                    self.parse_frames()
            except serial.SerialException:
                # Known CH340 quirk: 'device reports readiness to read but returned no data'
                # This can safely be ignored - just retry on next loop iteration
                pass

    def parse_frames(self):
        """Extract all complete frames from the buffer."""
        while True:
            # Find sync
            idx = self.raw_buffer.find(self.SYNC)
            if idx < 0:
                if len(self.raw_buffer) > 2000:
                    self.raw_buffer.clear()
                return

            if idx > 0:
                self.raw_buffer = self.raw_buffer[idx:]
                continue

            # Look for next sync to determine frame boundary
            next_idx = self.raw_buffer.find(self.SYNC, 5)
            if next_idx < 0:
                if len(self.raw_buffer) > 2000:
                    self.raw_buffer = self.raw_buffer[-500:]
                return

            # Extract frame between syncs
            frame = self.raw_buffer[idx+4:next_idx]  # Skip 4-byte sync
            self.raw_buffer = self.raw_buffer[next_idx:]

            self.process_frame(frame)

    def process_frame(self, data: bytes):
        """Parse a single frame of 3-byte measurement points."""
        # Skip first byte (seq/frame counter)
        if len(data) < 4:
            return

        payload = data[1:]  # Remove seq byte

        # Parse 3-byte groups, skip last 3 (footer)
        i = 0
        points_in_frame = (len(payload) - 3) // 3

        if points_in_frame <= 0:
            return

        with self.buffer_lock:
            for _ in range(points_in_frame):
                if i + 2 < len(payload) - 3:
                    intensity = payload[i]
                    d_low = payload[i + 1]
                    d_high = payload[i + 2]
                    dist_mm = (d_high << 8) | d_low
                    angle_idx = self.point_count % self.scan_points
                    self.scan_buffer.append((angle_idx, dist_mm, intensity))
                    self.point_count += 1
                    i += 3

    def publish_scan(self):
        """Publish accumulated data as LaserScan."""
        with self.buffer_lock:
            if not self.scan_buffer:
                return

            # Build range array indexed by angle
            ranges = [float('inf')] * self.scan_points
            intensities = [0.0] * self.scan_points

            for angle_idx, dist_mm, intensity in self.scan_buffer:
                if 0 < dist_mm < 20000:
                    dist_m = dist_mm / 1000.0
                    if self.range_min <= dist_m <= self.range_max:
                        idx = angle_idx % self.scan_points
                        ranges[idx] = dist_m
                        intensities[idx] = float(intensity)

            self.scan_buffer = []

        # ROS LaserScan 约定: angle_max = angle_min + (N-1) * angle_increment
        # 若 angle_max = angle_min + N * angle_inc, slam_toolbox 会越界 segfault
        # ("unable to get pointer in probability search")
        angle_min = -math.pi
        angle_max = math.pi
        angle_inc = (angle_max - angle_min) / (self.scan_points - 1)

        scan = LaserScan()
        scan.header.stamp = self.get_clock().now().to_msg()
        scan.header.frame_id = self.frame_id
        scan.angle_min = angle_min
        scan.angle_max = angle_max
        scan.angle_increment = angle_inc
        scan.time_increment = 1.0 / (self.scan_freq * max(1, self.scan_points))
        scan.range_min = self.range_min
        scan.range_max = self.range_max
        scan.ranges = ranges
        scan.intensities = intensities

        self.scan_pub.publish(scan)

    def destroy_node(self):
        self.running = False
        if self.serial:
            try:
                self.serial.close()
            except Exception:
                pass
        super().destroy_node()


def main(args=None):
    rclpy.init(args=args)
    node = LiDARDriverNode()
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
