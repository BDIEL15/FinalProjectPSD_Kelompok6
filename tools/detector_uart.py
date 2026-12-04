"""Cadangan A: laptop menjalankan detektor dan mengirim 'F'/'L'/'K' lewat USB-UART Zybo.

  python tools/detector_uart.py COM5            # Windows
  python tools/detector_uart.py /dev/ttyUSB1    # Linux
Opsi lain sama dengan tools/detector_proto.py (--camera, --body-rgb, --headless, ...).
Butuh:  python -m pip install pyserial opencv-python
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import detector_proto as dp  # noqa: E402

if __name__ == "__main__":
    argv = sys.argv[1:]
    if argv and not argv[0].startswith("-"):
        argv = ["--uart", argv[0]] + argv[1:]
    dp.run(dp.parse_args(argv, uart_required=True))
