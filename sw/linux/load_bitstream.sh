#!/bin/sh
# Muat bitstream Jump-to-Flap ke PL lewat FPGA Manager Linux (root).
#   sh load_bitstream.sh system_wrapper.bit.bin
# Vivado menghasilkan .bit; ubah ke .bit.bin di PC dengan Vivado/bootgen:
#   echo 'all:{ system_wrapper.bit }' > b.bif
#   bootgen -image b.bif -arch zynq -process_bitstream bin -o system_wrapper.bit.bin
set -e
BIN=${1:?pakai: load_bitstream.sh system_wrapper.bit.bin}
[ -d /sys/class/fpga_manager/fpga0 ] || { echo "kernel tanpa FPGA Manager (fpga0)"; exit 1; }
install -D "$BIN" /lib/firmware/$(basename "$BIN")
echo 0 > /sys/class/fpga_manager/fpga0/flags
echo "$(basename "$BIN")" > /sys/class/fpga_manager/fpga0/firmware
echo "state: $(cat /sys/class/fpga_manager/fpga0/state)"    # harus "operating"
