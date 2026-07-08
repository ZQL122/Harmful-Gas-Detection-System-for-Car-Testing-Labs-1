#!/usr/bin/env python3
"""
RDK Serial Bridge Node
=======================
Connects RDK X5 to STM32F407VET6 via UART.
- Receives /cmd_vel → sends motor speed commands to STM32
- Receives encoder/odometry data from STM32 → publishes /odom
- Publishes /tf (odom → base_link)
- Handles heartbeat/ping for connection health
"""

import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, ReliabilityPolicy
from geometry_msgs.msg import Twist, TransformStamped
from nav_msgs.msg import Odometry
from std_msgs.msg import Float32
from tf2_ros import TransformBroadcaster
import serial
import serial.tools.list_ports
import struct
import threading
import time
import math

from .protocol import (
    Cmd, Rsp, pack_frame, parse_frame,
    FRAME_HEADER_0, FRAME_HEADER_1,
    VALID_RESPONSE_CMDS,
)

# Robot physical parameters (tunable)
WHEEL_BASE = 0.240       # Wheel track (m) - adjust for your robot
WHEEL_RADIUS = 0.0325    # Wheel radius (m) - adjust for your robot
ENCODER_PPR = 1140       # Pulses per revolution (on motor shaft)
GEAR_RATIO = 30          # Motor gear ratio
TICKS_PER_MM = (ENCODER_PPR * GEAR_RATIO) / (2 * math.pi * WHEEL_RADIUS * 1000)

# Odometry initial values
Pose = tuple[float, float, float]  # x, y, theta


class SerialBridgeNode(Node):
    def __init__(self):
        super().__init__('teamp_serial_bridge')

        # --- Parameters ---
        self.declare_parameter('port', '/dev/rdk_stm32')   # RDK X5 UART3 (TX: PA14, RX: PA15)
        self.declare_parameter('baudrate', 115200)
        self.declare_parameter('wheel_base', WHEEL_BASE)
        self.declare_parameter('wheel_radius', WHEEL_RADIUS)
        self.declare_parameter('encoder_ppr', ENCODER_PPR)
        self.declare_parameter('gear_ratio', GEAR_RATIO)
        self.declare_parameter('odom_frame', 'odom')
        self.declare_parameter('base_frame', 'base_link')
        self.declare_parameter('publish_tf', True)
        self.declare_parameter('stm32_protocol', 'auto')  # auto, aa_c8, legacy_7b, balance_car, or wheeltec_c30d

        # Unit mode for MOTOR_SPEED data:
        #   'mms'  - int16 mm/s, used by RDK pid firmware (app_rdk_nav.c)
        #   'pwm'  - int16 PWM duty 0-999, used by simple main_fixed.c
        self.declare_parameter('speed_units', 'mms')
        # PWM duty scale: 1.0 = no change (vx*1000 → PWM).
        # Reduce this if motors are over-powered (e.g. 0.1 means vx=0.1m/s → 1% duty).
        # Only meaningful when speed_units='pwm'.
        self.declare_parameter('pwm_speed_scale', 1.0)

        port = self.get_parameter('port').value
        baudrate = self.get_parameter('baudrate').value
        self.odom_frame = self.get_parameter('odom_frame').value
        self.base_frame = self.get_parameter('base_frame').value
        self.publish_tf = self.get_parameter('publish_tf').value
        self.stm32_protocol = self.get_parameter('stm32_protocol').value
        self.speed_units = self.get_parameter('speed_units').value
        self.get_logger().info(f'speed_units={self.speed_units} (use "pwm" for main_fixed.c, "mms" for app_rdk_nav.c)')
        self.pwm_speed_scale = float(self.get_parameter('pwm_speed_scale').value)
        self.get_logger().info(f'pwm_speed_scale={self.pwm_speed_scale}')

        # Odometry state
        self.x: float = 0.0
        self.y: float = 0.0
        self.theta: float = 0.0
        self.vx: float = 0.0
        self.vy: float = 0.0
        self.vth: float = 0.0
        self.last_time: float | None = None
        self.last_good_x: float = 0.0
        self.last_good_y: float = 0.0
        self.last_good_theta: float = 0.0
        self.odom_lock = threading.Lock()

        # Encoder tick tracking for differential speed computation
        self.last_enc_left: int | None = None
        self.last_enc_right: int | None = None
        self.last_enc_time: float | None = None

        # Odometry sanity filtering
        self.declare_parameter('odom_max_delta_m', 0.5)     # max position jump per update (m)
        self.declare_parameter('odom_max_velocity', 2.0)    # max plausible speed (m/s)
        self.declare_parameter('odom_max_range', 500.0)     # max absolute position (m)
        self.odom_max_delta_m = self.get_parameter('odom_max_delta_m').value
        self.odom_max_velocity = self.get_parameter('odom_max_velocity').value
        self.odom_max_range = self.get_parameter('odom_max_range').value

        # Serial connection
        self.serial: serial.Serial | None = None
        self.rx_buffer = bytearray()
        self.running = False

        # TF broadcaster
        self.tf_broadcaster = TransformBroadcaster(self)

        # --- Publishers ---
        qos = QoSProfile(depth=10, reliability=ReliabilityPolicy.RELIABLE)
        self.odom_pub = self.create_publisher(Odometry, '/odom', qos)

        # Hydrogen gas sensor publisher
        self.gas_pub = self.create_publisher(Float32, '/hydrogen_ppm', qos)

        # --- Subscribers ---
        self.cmd_vel_sub = self.create_subscription(
            Twist, '/cmd_vel', self.cmd_vel_callback, qos
        )

        # --- Timers ---
        self.heartbeat_timer = self.create_timer(1.0, self.heartbeat_callback)
        self.odom_timer = self.create_timer(0.05, self.publish_odom)  # 20Hz

        # Delay first odom publish to avoid TF_OLD_DATA during system startup.
        self._odom_ready = False
        self.odom_ready_timer = self.create_timer(2.0, self._mark_odom_ready)

        # --- Connect ---
        self.connect_serial(port, baudrate)

        self.get_logger().info(f'Serial Bridge Node started on {port} @ {baudrate} baud')
        self.get_logger().info(f'Odometry frame: {self.odom_frame}, Base frame: {self.base_frame}')

        # Publish an initial zero TF immediately so costmap doesn't timeout
        self.publish_odom()

    def find_serial_port(self, target: str) -> str | None:
        """Auto-detect serial port if not explicitly provided."""
        ports = serial.tools.list_ports.comports()
        for p in ports:
            if target in p.device:
                return p.device
            # Try to match by description
            if 'ttyACM' in p.device or 'ttyUSB' in p.device:
                self.get_logger().info(f'Found port: {p.device} - {p.description}')
                if p.device.startswith('/dev/ttyACM') or p.device.startswith('/dev/ttyUSB'):
                    return p.device
            if 'STM32' in p.description or 'STLink' in p.serial_number or 'Serial' in p.description:
                return p.device
        return None

    def _retry_connect(self, port: str, baudrate: int):
        """Reconnect attempt; cancels the retry timer on success."""
        self.connect_serial(port, baudrate)
        if self.running and getattr(self, '_reconnect_timer', None) is not None:
            self._reconnect_timer.cancel()

    def connect_serial(self, port: str, baudrate: int):
        """Open serial connection to STM32."""
        try:
            # Auto-detect if needed
            if port.startswith('auto'):
                port = self.find_serial_port(port) or port

            self.serial = serial.Serial(
                port=port,
                baudrate=baudrate,
                bytesize=serial.EIGHTBITS,
                parity=serial.PARITY_NONE,
                stopbits=serial.STOPBITS_ONE,
                timeout=0.01,
            )
            self.serial.reset_input_buffer()
            self.serial.reset_output_buffer()
            self.running = True
            self.rx_buffer = bytearray()
            self.get_logger().info(f'Connected to STM32 on {port}')

            # Start reader thread
            self.reader_thread = threading.Thread(target=self.reader_loop, daemon=True)
            self.reader_thread.start()

        except serial.SerialException as e:
            self.get_logger().error(f'Failed to open serial port {port}: {e}')
            self.get_logger().warn('Will retry in 5 seconds...')
            # Track retry timer so we don't accumulate dead timers on every failure
            if getattr(self, '_reconnect_timer', None) is None or self._reconnect_timer.is_canceled():
                self._reconnect_timer = self.create_timer(
                    5.0, lambda: self._retry_connect(port, baudrate))

    def reader_loop(self):
        """Background thread: read serial data and parse frames."""
        while self.running and self.serial and self.serial.is_open:
            try:
                if self.serial.in_waiting > 0:
                    data = self.serial.read(self.serial.in_waiting)

                    self.rx_buffer.extend(data)
                    self.process_buffer()
                else:
                    time.sleep(0.001)
            except serial.SerialException:
                self.get_logger().error('Serial connection lost')
                self.running = False
                break

    def process_buffer(self):
        """Extract and process STM32 frames from the receive buffer."""
        while len(self.rx_buffer) >= 5:
            if self.stm32_protocol in ('auto', 'aa_c8') and self._try_process_aa_c8_frame():
                continue
            if self.stm32_protocol in ('auto', 'legacy_7b', 'balance_car', 'wheeltec_c30d') and self._try_process_legacy_7b_frame():
                continue

            if len(self.rx_buffer) >= 64:
                self.get_logger().warn(
                    f'STM32 data does not match configured protocol '
                    f'(protocol={self.stm32_protocol}, first bytes: {self.rx_buffer[:16].hex()}).',
                    throttle_duration_sec=5.0)
                self.rx_buffer.clear()
                return
            return

    def _try_process_aa_c8_frame(self) -> bool:
        """Process one AA C8 frame if one is available."""
        start_idx = self.rx_buffer.find(bytes([FRAME_HEADER_0, FRAME_HEADER_1]))
        if start_idx < 0:
            return False
        if start_idx > 0:
            self.rx_buffer = self.rx_buffer[start_idx:]

        if len(self.rx_buffer) < 5:
            return False

        frame_len = 2 + 1 + self.rx_buffer[2]
        if len(self.rx_buffer) < frame_len:
            return False

        frame = bytes(self.rx_buffer[:frame_len])
        self.rx_buffer = self.rx_buffer[frame_len:]
        result = parse_frame(frame)
        if result and result['checksum_ok']:
            if result['cmd'] in VALID_RESPONSE_CMDS:
                self.handle_response(result['cmd'], result['data'])
        elif result and result['cmd'] in VALID_RESPONSE_CMDS:
            self.get_logger().warn(f'Checksum error on AA C8 response 0x{result["cmd"]:02X}')
        return True

    def _try_process_legacy_7b_frame(self) -> bool:
        """Process one 0x7B...0x7D legacy STM32 frame if one is available."""
        start_idx = self.rx_buffer.find(b'\x7b')
        if start_idx < 0:
            return False
        if start_idx > 0:
            self.rx_buffer = self.rx_buffer[start_idx:]

        end_idx = self.rx_buffer.find(b'\x7d', 1)
        if end_idx < 0:
            return False

        frame = bytes(self.rx_buffer[:end_idx + 1])
        self.rx_buffer = self.rx_buffer[end_idx + 1:]
        if len(frame) != 24:
            return True

        checksum = 0
        for b in frame[:-2]:
            checksum ^= b
        if checksum != frame[-2]:
            self.get_logger().warn('Checksum error on legacy 7B response', throttle_duration_sec=5.0)
            return True

        if self.stm32_protocol == 'wheeltec_c30d':
            self.handle_wheeltec_c30d_status(frame)
        else:
            self.handle_legacy_7b_response(frame)
        return True

    def _odom_is_sane(self, x_m: float, y_m: float, theta_rad: float,
                        vx_mms: float, vth_q100: float, dt: float) -> bool:
        """Check if odometry update is physically plausible."""
        # Absolute position sanity
        if abs(x_m) > self.odom_max_range or abs(y_m) > self.odom_max_range:
            return False

        # Delta check vs last good position
        if self.last_time is not None and dt > 0:
            dx = abs(x_m - self.last_good_x)
            dy = abs(y_m - self.last_good_y)
            dist = math.sqrt(dx*dx + dy*dy)
            speed = dist / dt
            if dist > self.odom_max_delta_m and speed > self.odom_max_velocity:
                return False

        # Velocity sanity
        abs_vx = abs(vx_mms) / 1000.0
        if abs_vx > self.odom_max_velocity:
            return False

        return True

    def handle_wheeltec_c30d_status(self, frame: bytes):
        """Process WHEELTEC C30D 24-byte status frames."""
        if len(frame) != 24:
            return
        checksum = 0
        for b in frame[1:22]:
            checksum ^= b
        if checksum != frame[22]:
            self.get_logger().warn('Checksum error on WHEELTEC status frame', throttle_duration_sec=5.0)
            return

        vx_mms = struct.unpack('>h', frame[2:4])[0]
        vy_mms = struct.unpack('>h', frame[4:6])[0]
        vth_mrad = struct.unpack('>h', frame[6:8])[0]
        vx = vx_mms / 1000.0
        vy = vy_mms / 1000.0
        vth = vth_mrad / 1000.0

        with self.odom_lock:
            now = time.time()
            dt = (now - self.last_time) if self.last_time is not None else 0.0
            if 0.0 < dt < 0.5:
                cos_t = math.cos(self.theta)
                sin_t = math.sin(self.theta)
                self.x += (vx * cos_t - vy * sin_t) * dt
                self.y += (vx * sin_t + vy * cos_t) * dt
                self.theta += vth * dt
                self.last_good_x = self.x
                self.last_good_y = self.y
                self.last_good_theta = self.theta
            self.last_time = now

    def handle_legacy_7b_response(self, frame: bytes):
        """Process 24-byte 0x7B telemetry frame from STM32.

        Frame format (all fields big-endian):
          [0]    = 0x7B header
          [1]    = stop_flag (0=normal)
          [2-3]  = X_speed    (int16 mm/s) — 0 when PID disabled
          [4-5]  = Y_speed    (int16 mm/s, always 0)
          [6-7]  = Z_speed    (int16 rad/s*1000) — 0 when PID disabled
          [8-9]  = left_enc   (int16, signed counts)
          [10-11]= right_enc  (int16, signed counts)
          [12-13]= TIM5 CNT   (int16, left raw timer — diagnostic)
          [14-15]= TIM3 CNT   (int16, right raw timer — diagnostic)
          [16-17]= left_enc   (repeat, int16)
          [18-19]= right_enc  (repeat, int16)
          [20]   = air_raw    (uint8, diagnostic)
          [21]   = frame_cnt  (uint8)
          [22]   = XOR checksum (byte[0] ^ ... ^ byte[21])
          [23]   = 0x7D footer

        Odometry computed from encoder tick differentials (signed int16).
        Speed integration is used as fallback when X_speed != 0.
        """
        if len(frame) != 24:
            return

        # --- Extract all fields ---
        stop_flag = frame[1]
        vx_mms = struct.unpack('>h', frame[2:4])[0]       # mm/s (int16)
        vz_raw = struct.unpack('>h', frame[6:8])[0]       # rad/s*1000 (int16)
        enc_left = struct.unpack('>h', frame[8:10])[0]    # left encoder (int16!)
        enc_right = struct.unpack('>h', frame[10:12])[0]  # right encoder (int16!)
        tim5 = struct.unpack('>h', frame[12:14])[0]       # TIM5 raw
        tim3 = struct.unpack('>h', frame[14:16])[0]       # TIM3 raw
        frame_cnt = frame[21]

        if stop_flag != 0:
            self.get_logger().warn(f'STM32 stop flag active ({stop_flag})', throttle_duration_sec=5.0)

        # mm per encoder tick from wheel geometry
        mm_per_tick = (2.0 * math.pi * WHEEL_RADIUS * 1000.0) / (ENCODER_PPR * GEAR_RATIO)

        with self.odom_lock:
            now = time.time()
            vx, vth = 0.0, 0.0
            updated = False

            # === Primary: encoder tick differential (signed int16, works even without PID) ===
            if self.last_enc_left is not None and self.last_enc_time is not None:
                dt = now - self.last_enc_time
                if 0.001 < dt < 1.0:
                    delta_left = enc_left - self.last_enc_left
                    delta_right = enc_right - self.last_enc_right

                    # Python int16 wrap: if delta exceeds ±32767, cross the 65536 boundary
                    if delta_left < -32768:
                        delta_left += 65536
                    elif delta_left > 32767:
                        delta_left -= 65536
                    if delta_right < -32768:
                        delta_right += 65536
                    elif delta_right > 32767:
                        delta_right -= 65536

                    d_left_m = (delta_left * mm_per_tick) / 1000.0   # ticks → mm → m
                    d_right_m = (delta_right * mm_per_tick) / 1000.0

                    vx = (d_left_m + d_right_m) / (2.0 * dt)
                    vth = (d_right_m - d_left_m) / (WHEEL_BASE * dt)

                    if abs(vx) <= self.odom_max_velocity and abs(vth) <= 12.0:
                        self.vx = vx
                        self.vy = 0.0
                        self.vth = vth

                        cos_t = math.cos(self.theta)
                        sin_t = math.sin(self.theta)
                        self.x += (vx * cos_t) * dt
                        self.y += (vx * sin_t) * dt
                        self.theta += vth * dt

                        # Normalize theta to [-pi, pi]
                        while self.theta > math.pi:
                            self.theta -= 2.0 * math.pi
                        while self.theta < -math.pi:
                            self.theta += 2.0 * math.pi

                        self.last_good_x = self.x
                        self.last_good_y = self.y
                        self.last_good_theta = self.theta
                        updated = True

            # === Fallback: speed integration (used when PID is active) ===
            if not updated and vx_mms != 0 and self.last_time is not None:
                dt = now - self.last_time
                if 0.001 < dt < 0.5:
                    vx = vx_mms / 1000.0
                    vth = vz_raw / 1000.0
                    if abs(vx) <= self.odom_max_velocity:
                        self.vx = vx
                        self.vth = vth
                        cos_t = math.cos(self.theta)
                        sin_t = math.sin(self.theta)
                        self.x += (vx * cos_t) * dt
                        self.y += (vx * sin_t) * dt
                        self.theta += vth * dt
                        while self.theta > math.pi: self.theta -= 2.0 * math.pi
                        while self.theta < -math.pi: self.theta += 2.0 * math.pi
                        self.last_good_x = self.x
                        self.last_good_y = self.y
                        self.last_good_theta = self.theta
                        updated = True

            self.last_enc_left = enc_left
            self.last_enc_right = enc_right
            self.last_enc_time = now
            self.last_time = now

            if updated or (self.get_clock().now().nanoseconds % 1_000_000_000 < 100_000):
                # Throttled debug log: ~1 Hz summary
                self.get_logger().debug(
                    f'enc(L={enc_left:+d}→{delta_left:+d} R={enc_right:+d}→{delta_right:+d}) '
                    f'spd({vx:.3f}m/s {vth:.3f}rad/s) '
                    f'TIM(L={tim5:+d} R={tim3:+d}) '
                    f'fcnt={frame_cnt}',
                    throttle_duration_sec=2.0
                )

        # --- Hydrogen sensor (byte 20-21 = 16-bit ppm) ---
        gas_conc = (frame[20] << 8) | frame[21]
        self.gas_pub.publish(Float32(data=float(gas_conc)))

        self.get_logger().debug(
            f'Gas: {gas_conc} ppm',
            throttle_duration_sec=2.0
        )

    def handle_response(self, cmd: int, data: bytes):
        """Process a parsed response frame."""
        if cmd == Rsp.ODOMETRY and len(data) >= 10:
            # Parse: x, y, theta, vx, vth (all int16)
            vals = struct.unpack('<hhhhh', data[:10])
            dx_mm, dy_mm, dtheta_q100 = vals[0], vals[1], vals[2]
            vx_mms, vtheta_q100s = vals[3], vals[4]

            with self.odom_lock:
                now = time.time()
                dt = (now - self.last_time) if self.last_time is not None else 0.0

                x_candidate = dx_mm / 1000.0
                y_candidate = dy_mm / 1000.0
                theta_candidate = dtheta_q100 * math.pi / 18000.0

                if self._odom_is_sane(x_candidate, y_candidate, theta_candidate,
                                       vx_mms, vtheta_q100s, dt):
                    self.x = x_candidate
                    self.y = y_candidate
                    self.theta = theta_candidate
                    self.last_good_x = x_candidate
                    self.last_good_y = y_candidate
                    self.last_good_theta = theta_candidate
                else:
                    # Garbage data, log and hold last good position
                    self.get_logger().warn(
                        f'Odometry outlier rejected: '
                        f'({x_candidate:.2f}, {y_candidate:.2f}, {theta_candidate:.2f}) '
                        f'vx={vx_mms/1000:.2f}m/s dt={dt:.3f}s',
                        throttle_duration_sec=2.0)

                self.last_time = now

        elif cmd == Rsp.ENCODER and len(data) >= 8:
            # Encoder raw pulses (for debugging)
            left_enc = struct.unpack('<i', data[:4])[0]
            right_enc = struct.unpack('<i', data[4:8])[0]
            self.get_logger().debug(f'Encoders: L={left_enc} R={right_enc}', throttle_duration_sec=5.0)

        elif cmd == Rsp.BATTERY and len(data) >= 2:
            voltage_mv = struct.unpack('<H', data[:2])[0]
            self.get_logger().info(f'Battery: {voltage_mv / 1000.0:.2f}V', throttle_duration_sec=60.0)

        elif cmd == Rsp.PONG:
            self.get_logger().debug('STM32 heartbeat OK')

        elif cmd == Rsp.ERROR and len(data) >= 1:
            err = data[0]
            err_msgs = {
                0x01: 'Checksum error',
                0x02: 'Invalid command',
                0x03: 'Motor fault',
                0x04: 'Encoder fault',
            }
            self.get_logger().error(f'STM32 error: {err_msgs.get(err, f"Unknown 0x{err:02X}")}')

    def cmd_vel_callback(self, msg: Twist):
        self.get_logger().info(f"cmd_vel received: vx={msg.linear.x:.3f} vz={msg.angular.z:.3f}")
        """Handle incoming /cmd_vel and forward to STM32."""
        if not self.running or not self.serial or not self.serial.is_open:
            return

        # Convert vx (m/s) and vth (rad/s) to left/right wheel speeds (mm/s)
        vx = msg.linear.x      # m/s
        vth = msg.angular.z    # rad/s
        wheel_base = self.get_parameter('wheel_base').value

        # Differential drive kinematics (output in mm/s)
        left_speed_mms = int((vx - vth * wheel_base / 2.0) * 1000)
        right_speed_mms = int((vx + vth * wheel_base / 2.0) * 1000)

        # Clamp to int16 range
        left_speed_mms = max(-32768, min(32767, left_speed_mms))
        right_speed_mms = max(-32768, min(32767, right_speed_mms))

        # Convert to PWM duty 0-999 for simple firmware (main_fixed.c)
        if self.speed_units == 'pwm':
            # mm/s → PWM: assume 1000 mm/s ≈ 100% duty, clamp to 999
            left_speed = max(-999, min(999, int(left_speed_mms * self.pwm_speed_scale)))
            right_speed = max(-999, min(999, int(right_speed_mms * self.pwm_speed_scale)))
        else:
            left_speed = left_speed_mms
            right_speed = right_speed_mms

        if self.stm32_protocol == 'legacy_7b':
            if self.speed_units == "pwm":
                vx_scaled = vx * self.pwm_speed_scale
                vth_scaled = vth * self.pwm_speed_scale
                frame = self.pack_legacy_7b_control(vx_scaled, 0.0, vth_scaled)
            else:
                frame = self.pack_legacy_7b_control(vx, 0.0, vth)
        elif self.stm32_protocol == 'balance_car':
            frame = self.pack_balance_car_control(vx, vth)
        elif self.stm32_protocol == 'wheeltec_c30d':
            frame = self.pack_wheeltec_c30d_control(vx, 0.0, vth)
        else:
            data = struct.pack('<hh', left_speed, right_speed)
            frame = pack_frame(Cmd.MOTOR_SPEED, data)

        # Throttled log to avoid spamming (cmd_vel comes at 20-50Hz)
        if not hasattr(self, '_last_cmdvel_log_t') or \
                (self.get_clock().now().nanoseconds - self._last_cmdvel_log_t) > 1_000_000_000:
            self.get_logger().info(
                f'cmd_vel vx={vx:.2f}m/s vth={vth:.2f}rad/s → '
                f'L={left_speed} R={right_speed} ({self.speed_units}) '
                f'frame={frame.hex()}'
            )
            self._last_cmdvel_log_t = self.get_clock().now().nanoseconds

        try:
            self.serial.write(frame)
        except serial.SerialException:
            self.get_logger().error('Failed to write to serial port')

    def pack_legacy_7b_control(self, vx: float, vy: float, vth: float) -> bytes:
        """Pack STM32 control frame (0x7B protocol).

        Frame format:
        ┌────┬────┬────┬──────┬──────┬──────┬──────┬──────┐
        │7B  │ 00 │ 00 │Vx BE │Vy BE │Vz BE │ XOR  │ 7D  │
        │hdr │type│rsv │int16  │int16  │int16  │chk[0:8]│ftr│
        └────┴────┴────┴──────┴──────┴──────┴──────┴──────┘
        Vx,Vy in mm/s.  Vz: 1000 ≈ 1 rad/s (empirical).
        """
        vx_mms = max(-32768, min(32767, int(vx * 1000.0)))        # m/s → mm/s
        vy_mms = max(-32768, min(32767, int(vy * 1000.0)))
        vz = max(-32768, min(32767, int(vth * 180.0 / math.pi * 1000.0)))  # fix: deg/s*1000
        frame = bytearray([0x7B, 0x00])  # fix: 无 reserved (byte 2-3 = X_speed)
        frame.extend(struct.pack('>hhh', vx_mms, vy_mms, vz))     # big-endian int16 × 3
        frame.append(0x00)  # byte 8: 保留
        checksum = 0
        for b in frame:
            checksum ^= b
        frame.extend([checksum, 0x7D])
        return bytes(frame)

    def pack_balance_car_control(self, vx: float, vth: float) -> bytes:
        """Pack Pingheng balance-car serial control: speed, sign, angle."""
        speed = max(0, min(255, int(abs(vx) * 1000.0)))
        sign = 0 if vx >= 0.0 else 1
        angle_deg = 90 + int(max(-45.0, min(45.0, vth * 180.0 / math.pi)))
        frame = bytearray([0x7B, speed, sign, angle_deg, 0x00, 0x00])
        checksum = 0
        for b in frame:
            checksum ^= b
        frame.extend([checksum, 0x7D])
        return bytes(frame)

    def pack_wheeltec_c30d_control(self, vx: float, vy: float, vth: float) -> bytes:
        """Pack WHEELTEC C30D control frame: 7B type reserved X/Y/Z checksum 7D."""
        x = max(-32768, min(32767, int(vx * 1000.0)))
        y = max(-32768, min(32767, int(vy * 1000.0)))
        z = max(-32768, min(32767, int(vth * 1000.0)))
        frame = bytearray([0x7B, 0x00, 0x00])
        frame.extend(struct.pack('>hhh', x, y, z))
        checksum = 0
        for b in frame[1:9]:
            checksum ^= b
        frame.extend([checksum, 0x7D])
        return bytes(frame)

    def heartbeat_callback(self):
        """Send periodic heartbeat to STM32."""
        if self.running and self.serial and self.serial.is_open:
            try:
                if self.stm32_protocol == 'legacy_7b':
                    return
                frame = pack_frame(Cmd.PING)
                self.serial.write(frame)
                # Log pong arrivals via handle_response path; no need to spam here
            except serial.SerialException:
                pass

    def _mark_odom_ready(self):
        """Allow odom publishing after startup delay."""
        self._odom_ready = True
        self.odom_ready_timer.cancel()

    def publish_odom(self):
        """Publish odometry message and TF."""
        if not getattr(self, '_odom_ready', False):
            return
        with self.odom_lock:
            x, y, theta = self.x, self.y, self.theta
            vx, vy, vth = self.vx, self.vy, self.vth

        # Create Odometry message
        odom = Odometry()
        odom.header.stamp = self.get_clock().now().to_msg()
        odom.header.frame_id = self.odom_frame
        odom.child_frame_id = self.base_frame

        odom.pose.pose.position.x = x
        odom.pose.pose.position.y = y
        odom.pose.pose.position.z = 0.0

        # Convert theta (rad) to quaternion
        qz = math.sin(theta / 2.0)
        qw = math.cos(theta / 2.0)
        odom.pose.pose.orientation.x = 0.0
        odom.pose.pose.orientation.y = 0.0
        odom.pose.pose.orientation.z = qz
        odom.pose.pose.orientation.w = qw

        odom.twist.twist.linear.x = vx
        odom.twist.twist.linear.y = vy
        odom.twist.twist.angular.z = vth

        self.odom_pub.publish(odom)

        # Publish TF odom → base_link
        if self.publish_tf:
            t = TransformStamped()
            t.header.stamp = odom.header.stamp
            t.header.frame_id = self.odom_frame
            t.child_frame_id = self.base_frame
            t.transform.translation.x = x
            t.transform.translation.y = y
            t.transform.translation.z = 0.0
            t.transform.rotation.x = 0.0
            t.transform.rotation.y = 0.0
            t.transform.rotation.z = qz
            t.transform.rotation.w = qw
            self.tf_broadcaster.sendTransform(t)

    def stop_motors(self):
        """Emergency stop."""
        if self.serial and self.serial.is_open:
            try:
                frame = pack_frame(Cmd.MOTOR_STOP)
                self.get_logger().info(f'Emergency stop: {frame.hex()}')
                self.serial.write(frame)
            except serial.SerialException:
                pass

    def destroy_node(self):
        self.running = False
        self.stop_motors()
        if self.serial:
            try:
                self.serial.close()
            except Exception:
                pass
        super().destroy_node()


def main(args=None):
    rclpy.init(args=args)
    node = SerialBridgeNode()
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
