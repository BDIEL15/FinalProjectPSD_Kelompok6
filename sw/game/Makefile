# Game Jump-to-Flap (C).
#   make pc        build alat uji untuk PC (Windows: mingw32-make pc)
#   make check     SEMUA uji: file generate, selftest, jejak Python vs C,
#                  register -> gambar, loop board (main.c) dengan platform PC
#   make trace     hanya uji jejak Python vs C
#   make clean
#   make board     game + detektor webcam untuk board Linux:
#                  make board CC=arm-linux-gnueabihf-gcc   (atau gcc di board / PC untuk uji)

CC      = gcc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
LDLIBS  = -lm
PYTHON  ?= python

ifeq ($(OS),Windows_NT)
EXE = .exe
endif

GAME_SRC = game.c config.c
GAME_HDR = game.h config.h
TRACE    = game_trace$(EXE)
REGS     = game_regs$(EXE)
BSIM     = board_sim$(EXE)
PLATFORM = ../platform
DETECTOR = ../detector
DETTEST  = detector_test$(EXE)
BOARD    = jump_to_flap$(EXE)

.PHONY: pc check trace clean board

pc: $(TRACE) $(REGS) $(BSIM) $(DETTEST)

$(TRACE): trace_main.c $(GAME_SRC) $(GAME_HDR)
	$(CC) $(CFLAGS) -o $@ trace_main.c $(GAME_SRC) $(LDLIBS)

$(REGS): regs_main.c render_regs.c $(GAME_SRC) $(GAME_HDR) regs.h render_regs.h
	$(CC) $(CFLAGS) -o $@ regs_main.c render_regs.c $(GAME_SRC) $(LDLIBS)

# main.c (loop board) + platform tiruan PC
BSIM_SRC = board_sim.c main.c render_regs.c game.c config_default.c $(PLATFORM)/platform_pc.c
$(BSIM): $(BSIM_SRC) game.h regs.h render_regs.h $(PLATFORM)/platform.h
	$(CC) $(CFLAGS) -DBOARD_SIM -o $@ $(BSIM_SRC)

# detektor lompatan (inti murni) + uji
$(DETTEST): $(DETECTOR)/detector_test.c $(DETECTOR)/detector.c $(DETECTOR)/detector.h \
            $(DETECTOR)/cam_accel.c $(DETECTOR)/cam_accel.h
	$(CC) $(CFLAGS) -o $@ $(DETECTOR)/detector_test.c $(DETECTOR)/detector.c $(DETECTOR)/cam_accel.c $(LDLIBS)

# game untuk board Linux: loop main.c + platform_linux.c + detektor webcam (V4L2, thread).
# gnu99 (bukan c99 ketat): butuh clock_nanosleep/usleep dan <linux/videodev2.h>.
BOARD_SRC = main.c render_regs.c game.c config_default.c $(PLATFORM)/platform_linux.c \
            $(DETECTOR)/detector.c $(DETECTOR)/detector_cam.c
board: $(BOARD)
$(BOARD): $(BOARD_SRC) game.h regs.h render_regs.h $(PLATFORM)/platform.h $(DETECTOR)/detector.h
	$(CC) -std=gnu99 -O2 -Wall -Wextra -o $@ $(BOARD_SRC) -lm -lpthread

trace: $(TRACE)
	$(PYTHON) ../../tools/trace_compare.py

check: pc
	$(PYTHON) ../../tools/gen_vhdl_assets.py --check
	$(PYTHON) ../../tools/gen_config_c.py --check
	$(PYTHON) ../../tools/game_model.py --selftest
	./$(REGS) --selftest
	$(PYTHON) ../../tools/trace_compare.py
	$(PYTHON) ../../tools/render_check.py
	./$(BSIM)
	./$(DETTEST)
	$(PYTHON) ../../tools/detector_lib.py --selftest
	$(PYTHON) ../../tools/detector_compare.py
	$(PYTHON) ../../tools/ref_cam_accel.py --selftest

# Lewat Python agar jalan di PowerShell (tanpa rm) maupun Linux/WSL.
clean:
	$(PYTHON) -c "import os; [os.remove(f) for f in ('game_trace','game_trace.exe','game_regs','game_regs.exe','board_sim','board_sim.exe','detector_test','detector_test.exe','jump_to_flap','jump_to_flap.exe') if os.path.exists(f)]"
