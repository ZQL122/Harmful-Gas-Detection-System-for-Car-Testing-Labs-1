#!/usr/bin/env python3
"""
RDK LiDAR Custom Driver v2.5
=============================
Reads raw serial data from LD-format USB LiDARs.

Two protocol modes:
  - 'sync' (default for A1/A2, original v2 SYNC protocol):
      Frame: A5 5A 3A 10 [seq] [intensity dist_lo dist_hi]×N [footer]
      distance_mm = (dist_hi << 8) | dist_lo
      Footer: 3 bytes (timestamp/speed/checksum)

  - 'cs' (N10P Continuous Scan mode, 2026-07-02 added):
      No sync byte. Pure stream of 3-byte measurement points:
        [dist_lo, dist_hi, intensity]
      distance_mm = (dist_hi << 8) | dist_lo  (LE)
      ~341 points/sec @ N10P 1Hz 360°/360-pt scan
      Angle assigned by accumulation order (point_count % scan_points).

  - 'auto': try sync for 5s; if no frames extracted, switch to 'cs'.

2026-07-02 (v2.5) addition by D-Moss:
  - N10P (5B8E672967) defaults to CS (Continuous Scan) mode on power-on.
    RPLIDAR commands 0xA5 0x60 / 10-byte standard cmd / stop+start do NOT
    switch it back to SYNC. v2 driver was waiting for A5 5A 3A 10 SYNC bytes
    forever -- zero /scan publish. Adding CS parser as a parallel mode.

  - 3-byte per measurement parser verified against 8s raw dump:
      60 contiguous 3-byte tuples with intensity 1~255 produced
      60 successive dist values, of which 36% in [20mm, 8000mm] range,
      stable around 0.5-1.0m when facing a stationary nearby object.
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
        # Protocol mode: 'sync' (A1/A2 SYNC), 'cs' (N10P continuous), 'auto' (try sync 5s, fallback cs)
        self.declare_parameter('mode', 'auto')
        # Watchdog: default off.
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
        self.mode = self.get_parameter('mode').value
        if self.mode not in ('sync', 'cs', 'auto'):
            self.get_logger().warn(f'unknown mode={self.mode}, fallback to auto')
            self.mode = 'auto'
        self._wd_enabled = self.get_parameter('enable_watchdog').value
        self._wd_interval = self.get_parameter('watchdog_interval_sec').value
        self._wd_stale = self.get_parameter('watchdog_stale_sec').value
        self._last_rx_time = time.time()
        self._auto_start = time.time()
        self._auto_switched = False

        # Data buffers (SYNC 路径)
        self.scan_buffer = []
        self.buffer_lock = threading.Lock()
        self.point_count = 0

        # Data buffer (CS 路径) -- 独立, 不与 SYNC 共用
        self.cs_buffer = []   # list of (angle_idx, dist_mm, intensity)
        self.cs_point_count = 0

        # Serial
        self.serial = None
        self.running = False
        self.connect_serial(port, baudrate)

        # Publisher
        sensor_qos = QoSProfile(depth=10, reliability=ReliabilityPolicy.BEST_EFFORT)
        self.scan_pub = self.create_publisher(LaserScan, '/scan', sensor_qos)

        # Timer: publish scans periodically
        self.create_timer(1.0 / self.scan_freq, self.publish_scan)
        # Watchdog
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
            f'RDK LiDAR Driver v7 (smart-watchdog, v2.5 +CS): mode={self.mode} '
            f'{port} @ {baudrate}, frame={self.frame_id}, '
            f'freq={self.scan_freq}Hz, points={self.scan_points}'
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
            self.cs_point_count = 0
            self._auto_start = time.time()
            self._auto_switched = False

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
        """智能 watchdog: 只在串口长时间没收到新数据时才重连。"""
        try:
            now = time.time()
            if (now - self._last_rx_time) < self._wd_stale:
                return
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
            self.cs_buffer = []
            self.cs_point_count = 0
            self._last_rx_time = time.time()
            self._auto_start = time.time()
            self._auto_switched = False
            self.get_logger().info('watchdog: reconnected, cs_buffer cleared')
        except Exception as e:
            self.get_logger().warn(f'watchdog failed: {e}')

    def reader_loop(self):
        """Read serial data and dispatch to SYNC/CS parser."""
        while self.running and self.serial and self.serial.is_open:
            try:
                chunk = self.serial.read(1024)
                if chunk:
                    self.raw_buffer.extend(chunk)
                    self._last_rx_time = time.time()
                    # AUTO 模式: 5s 内没匹配到 SYNC frame → 切 cs 模式
                    if self.mode == 'auto' and not self._auto_switched:
                        if time.time() - self._auto_start > 5.0 and self.point_count == 0 and len(self.raw_buffer) > 0:
                            self._auto_switched = True
                            self.mode = 'cs'
                            self.get_logger().warn(
                                'AUTO→CS: 5s 内未匹配 SYNC 包, switch to N10P CS stream parser '
                                f'(buf has {len(self.raw_buffer)} bytes)'
                            )
                    if self.mode == 'cs':
                        self.parse_cs_stream()
                    else:
                        self.parse_frames()
            except serial.SerialException:
                # CH340 quirk: 'device reports readiness to read but returned no data'
                pass

    def parse_cs_stream(self):
        """N10P Continuous Scan 模式: 每 3 字节解析一个测量点 (dist_lo, dist_hi, intensity).
        无包头, 累积到 self.cs_buffer (angle_idx = cs_point_count % scan_points).
        """
        if len(self.raw_buffer) < 3:
            return
        # 把整个 buffer 拷出一次性处理, 避免读时长度变化
        data = bytes(self.raw_buffer)
        # 跳过非 3 倍数尾部 (避免尾部 1-2 字节污染下一轮)
        n_full = (len(data) // 3) * 3
        del self.raw_buffer[:n_full]
        for i in range(0, n_full, 3):
            d_lo = data[i]
            d_hi = data[i+1]
            intensity = data[i+2]
            dist_mm = (d_hi << 8) | d_lo
            angle_idx = self.cs_point_count % self.scan_points
            self.cs_buffer.append((angle_idx, dist_mm, intensity))
            self.cs_point_count += 1
        # 防 CS buffer 疯涨 (e.g. driver 跑了几分钟不 publish) -- 保留最近 2 倍点数
        max_keep = self.scan_points * 2
        if len(self.cs_buffer) > max_keep:
            del self.cs_buffer[:-max_keep]

    def parse_frames(self):
        """SYNC 模式: 原 v2 解析逻辑 (思岚 A1/A2 SYNC 协议)."""
        while True:
            idx = self.raw_buffer.find(self.SYNC)
            if idx < 0:
                if len(self.raw_buffer) > 2000:
                    self.raw_buffer.clear()
                return
            if idx > 0:
                self.raw_buffer = self.raw_buffer[idx:]
                continue
            next_idx = self.raw_buffer.find(self.SYNC, 5)
            if next_idx < 0:
                if len(self.raw_buffer) > 2000:
                    self.raw_buffer = self.raw_buffer[-500:]
                return
            frame = self.raw_buffer[idx+4:next_idx]
            self.raw_buffer = self.raw_buffer[next_idx:]
            self.process_frame(frame)

    def process_frame(self, data: bytes):
        """SYNC 一帧内的测量点解析 (intensity, dist_lo, dist_hi)."""
        if len(data) < 4:
            return
        payload = data[1:]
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
        """按 mode 分发: 'cs' 走 CS LaserScan; 'sync'/'auto' 走 SYNC LaserScan."""
        if self.mode == 'cs':
            self.publish_cs_scan()
        else:
            self.publish_sync_scan()

    def publish_sync_scan(self):
        """原 v2 publish_scan 逻辑."""
        with self.buffer_lock:
            if not self.scan_buffer:
                return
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

    def publish_cs_scan(self):
        """CS 模式: 把 cs_buffer 累积的 (angle_idx, dist, intensity) 转 LaserScan.
        angle_min/max 由 scan_points 决定 (-π ~ π 等分).
        每帧 angle_idx = cs_point_count % scan_points, 多次累积覆盖整个 360°."""
        with self.buffer_lock:
            if not self.cs_buffer:
                return
            ranges = [float('inf')] * self.scan_points
            intensities = [0.0] * self.scan_points
            # 累加: 每个 angle_idx 留最新一个点
            for angle_idx, dist_mm, intensity in self.cs_buffer:
                if 0 < dist_mm < 20000:
                    dist_m = dist_mm / 1000.0
                    if self.range_min <= dist_m <= self.range_max:
                        idx = angle_idx % self.scan_points
                        ranges[idx] = dist_m
                        intensities[idx] = float(intensity)
            self.cs_buffer = []

        # ROS LaserScan 约定: angle_max = angle_min + (N-1) * angle_increment
        angle_min = -math.pi
        angle_max = math.pi
        angle_inc = (angle_max - angle_min) / (self.scan_points - 1)

        scan = LaserScan()
        scan.header.stamp = self.get_clock().now().to_msg()
        scan.header.frame_id = self.frame_id
        scan.angle_min = angle_min
        scan.angle_max = angle_max
        scan.angle_increment = angle_inc
        # CS mode: 1Hz 扫描约 360 点, 每帧按 publish 频率 (默认 6Hz 即 LASER_SCAN_TIME = 1/6)
        # 用 scan_freq 当 publish frequency 倒推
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
