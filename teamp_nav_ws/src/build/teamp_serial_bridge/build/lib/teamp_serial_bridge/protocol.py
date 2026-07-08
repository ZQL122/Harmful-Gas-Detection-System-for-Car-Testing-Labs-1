"""
RDK ↔ STM32 Serial Communication Protocol
===========================================
Version: 1.0
Baud Rate: 115200 (configurable)
Data Bits: 8
Parity: None
Stop Bits: 1
Flow Control: None

Frame Format:
┌─────────┬──────────┬──────────┬──────────┬──────────┬──────────┐
│  HEADER  │  HEADER  │   LEN    │   CMD    │  DATA[]  │  CHECKSUM│
│  0xAA    │  0xC8    │ n bytes  │ 1 byte   │ n bytes  │ 1 byte   │
└─────────┴──────────┴──────────┴──────────┴──────────┴──────────┘

LEN = 1 (CMD) + len(DATA) + 1 (CHECKSUM)
CHECKSUM = XOR of LEN + CMD + all DATA bytes

Commands (RDK → STM32):
------------------------
0x10  CMD_MOTOR_SPEED     DATA: [left_speed_high, left_speed_low,
                                   right_speed_high, right_speed_low]
      电机速度控制 (mm/s, signed int16 × 2)

0x11  CMD_MOTOR_STOP      DATA: none
      紧急停止

0x12  CMD_SET_PID         DATA: [kp_left, ki_left, kd_left,
                                   kp_right, ki_right, kd_right]
      设置 PID 参数 (float32 × 6)

0x13  CMD_RESET_ODOM      DATA: none
      重置里程计归零

0x30  CMD_PING            DATA: none
      Ping 心跳检测

Commands (STM32 → RDK, reply):
-------------------------------
0x20  RSP_ENCODER         DATA: [left_enc_h, left_enc_l, left_enc_h_ext,
                                   right_enc_h, right_enc_l, right_enc_h_ext]
      编码器脉冲计数反馈 (int32 × 2)

0x21  RSP_ODOMETRY        DATA: [x_h, x_l, y_h, y_l, theta_h, theta_l,
                                   vx_h, vx_l, vth_h, vth_l]
      里程计数据: x(mm), y(mm), theta(0.01°), vx(mm/s), vth(0.01°/s)
      (int16 × 10)

0x22  RSP_BATTERY         DATA: [voltage_h, voltage_l]
      电池电压 (mV, uint16)

0x23  RSP_IMU             DATA: [ax_h, ax_l, ay_h, ay_l, az_h, az_l,
                                   gx_h, gx_l, gy_h, gy_l, gz_h, gz_l]
      IMU 原始数据: accel(m/s²), gyro(°/s) (int16 × 6)

0x31  RSP_PONG            DATA: [status]
      Ping 响应, status: 0=OK

Error Response:
--------------
0xFF  RSP_ERROR           DATA: [error_code]
      Error codes:
      0x01 - Checksum mismatch
      0x02 - Invalid command
      0x03 - Motor fault
      0x04 - Encoder fault
"""

import struct
import threading
from enum import IntEnum

# --- Constants ---
FRAME_HEADER_0 = 0xAA
FRAME_HEADER_1 = 0xC8

# Commands (RDK → STM32)
class Cmd(IntEnum):
    MOTOR_SPEED  = 0x10
    MOTOR_STOP   = 0x11
    SET_PID      = 0x12
    RESET_ODOM   = 0x13
    PING         = 0x30

# Responses (STM32 → RDK)
class Rsp(IntEnum):
    ENCODER   = 0x20
    ODOMETRY  = 0x21
    BATTERY   = 0x22
    IMU       = 0x23
    PONG      = 0x31
    ERROR     = 0xFF

# Valid response commands (for validating parsed frames)
VALID_RESPONSE_CMDS = {Rsp.ENCODER, Rsp.ODOMETRY, Rsp.BATTERY, Rsp.IMU, Rsp.PONG, Rsp.ERROR}


# Error codes
class ErrorCode(IntEnum):
    CHECKSUM_ERR = 0x01
    INVALID_CMD  = 0x02
    MOTOR_FAULT  = 0x03
    ENCODER_FAULT = 0x04


def pack_frame(cmd: int, data: bytes = b'') -> bytes:
    """Pack a command frame with header, length, command, data, and checksum."""
    payload = bytes([cmd]) + data
    length = len(payload) + 1  # +1 for checksum itself
    checksum = length ^ cmd
    for b in data:
        checksum ^= b
    return bytes([FRAME_HEADER_0, FRAME_HEADER_1, length, cmd]) + data + bytes([checksum])


def parse_frame(frame: bytes) -> dict | None:
    """
    Parse a complete frame.
    Returns dict with keys: cmd, data, checksum, checksum_ok
    or None if invalid.
    """
    if len(frame) < 5:
        return None
    if frame[0] != FRAME_HEADER_0 or frame[1] != FRAME_HEADER_1:
        return None

    length = frame[2]
    if len(frame) < 3 + length:
        return None

    cmd = frame[3]
    data = frame[4:4 + length - 2]  # length-2 because: 1(CMD) + len(data) + 1(CHECKSUM) = length
    received_crc = frame[3 + length - 1]

    # Verify checksum
    calculated_crc = length ^ cmd
    for b in data:
        calculated_crc ^= b

    return {
        'cmd': cmd,
        'data': data,
        'checksum': received_crc,
        'checksum_ok': calculated_crc == received_crc,
    }
