#!/bin/sh
# Pasang game di board (jalankan sebagai root di folder ini, setelah `make board` dan
# bitstream .bit.bin disalin ke sini):  sh install.sh
set -e
D=/opt/jump-to-flap
mkdir -p $D
cp ../game/jump_to_flap $D/
cp load_bitstream.sh $D/ && chmod +x $D/load_bitstream.sh
cp "${1:-system_wrapper.bit.bin}" $D/system_wrapper.bit.bin
cp jump-to-flap.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable jump-to-flap.service
echo "Terpasang. Mulai sekarang: systemctl start jump-to-flap  | log: journalctl -fu jump-to-flap"
