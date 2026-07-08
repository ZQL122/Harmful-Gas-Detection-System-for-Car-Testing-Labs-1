import sys
if sys.prefix == '/usr':
    sys.real_prefix = sys.prefix
    sys.prefix = sys.exec_prefix = '/root/teamp_nav_ws/src/install/teamp_serial_bridge'
