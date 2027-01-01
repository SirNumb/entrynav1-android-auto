# Used by run.sh. Each test runs with the address and undefined sanitizers and once more with the
# thread sanitizer.
AA   := $(HERE)/../aa
CC   := gcc
WARN := -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter
INC  := -I$(HERE)/include -I$(HERE) -I$(AA)
ASAN := -fsanitize=address,undefined -fno-sanitize-recover=all
TSAN := -fsanitize=thread
LIBS := -lpthread -ldl -lm
HDRS := $(wildcard $(HERE)/include/*.h $(HERE)/*.h $(AA)/*.h)
PY   := python3 -B

SRC_state := $(HERE)/test_state.c $(AA)/en1_aa_state.c $(AA)/en1_aa_input.c $(AA)/en1_aa_ctl.c
SRC_crash := $(HERE)/test_crash.c $(AA)/en1_crash.c
SRC_usb := $(HERE)/test_usb.c
DEP_usb := $(AA)/en1_usb_aoa.c
SRC_audio := $(HERE)/test_audio.c $(AA)/aap_audio_en1.c $(AA)/aap_mic_en1.c
SRC_audioqemu := $(SRC_audio)
DEP_audio := $(OUT)/lib/libasound.so.2
PRE_audio := rm -f asound.*;
PRE_audioqemu := rm -f aud.fifo; mkfifo aud.fifo;
ARG_audioqemu := qemu
SRC_nvomx := $(HERE)/test_nvomx.c $(AA)/en1_h264_nvomx.c
DEP_nvomx := $(OUT)/lib/libnvomx.so
SRC_video := $(HERE)/test_video.c $(AA)/aap_video_gl.c
DEP_video := $(OUT)/lib/libilmClient.so
# The next ones are programs, a Python script plays the other side.
SRC_main := $(HERE)/fake_session.c $(AA)/en1_aa_main.c $(AA)/en1_aa_state.c $(AA)/en1_aa_input.c $(AA)/en1_aa_ctl.c $(AA)/en1_crash.c
CMD_main := $(PY) $(HERE)/test_main.py
DEP_main := $(HERE)/test_main.py $(HERE)/common.py
SRC_menu := $(AA)/en1_aa_menu.c $(AA)/en1_crash.c
CMD_menu := $(PY) $(HERE)/test_menu.py
DEP_menu := $(HERE)/test_menu.py
TESTS := state crash usb audio audioqemu nvomx video main

# TLS needs the mbedTLS sources, in aa/ as for the real build or in MBEDTLS=<folder>.
MBEDTLS ?= $(patsubst %/library,%,$(wildcard $(AA)/mbedtls/library))
MBEDDEF := -DMBEDTLS_USER_CONFIG_FILE='"en1_mbedtls_config.h"'
ifneq ($(MBEDTLS),)
SRC_tls := $(HERE)/tls_client.c $(AA)/aap_cryptor_mbedtls.c $(OUT)/mbedtls.a
FLAGS_tls := $(MBEDDEF) -I$(MBEDTLS)/include
CMD_tls := $(PY) $(HERE)/test_tls.py
DEP_tls := $(HERE)/test_tls.py
TESTS += tls

# The whole program, when all third-party sources of the real build are there.
MICRO := $(AA)/ref_limcet/custom_ui/micro_aap
OH264 := $(AA)/openh264/codec
ifneq ($(and $(wildcard $(MICRO)/src),$(wildcard $(AA)/nanopb/pb.h),$(wildcard $(OH264)/decoder)),)
INC_aap := -I$(AA) -I$(MICRO)/include -I$(MICRO)/proto_gen -I$(AA)/nanopb
SRC_aap := $(MICRO)/src/aap_session.c $(MICRO)/src/aap_wire.c $(addprefix $(AA)/,aap_cryptor_mbedtls.c aap_audio_en1.c \
	aap_mic_en1.c aap_stubs.c aap_video_gl.c en1_usb_aoa.c en1_aa_main.c en1_aa_state.c en1_aa_input.c en1_aa_ctl.c en1_crash.c) \
	$(OUT)/third.a $(OUT)/mbedtls.a
FLAGS_aap := $(MBEDDEF) -I$(MBEDTLS)/include
LIBS_aap := -lstdc++
CMD_aap := $(PY) $(HERE)/test_aap.py
DEP_aap := $(HERE)/test_aap.py $(HERE)/common.py $(OUT)/lib/libasound.so.2 $(OUT)/lib/libilmClient.so
TESTS += aap
endif
endif

ALL := $(foreach t,$(TESTS),run-$(t)-asan run-$(t)-tsan) run-menu run-script build-other
.PHONY: all $(ALL) $(TESTS) menu script
all: $(ALL)
$(foreach t,$(TESTS),$(eval $(t): run-$(t)-asan run-$(t)-tsan))
menu: run-menu
script: run-script

define TEST_RULES
$(OUT)/$(1)-asan: $(SRC_$(1)) $(HDRS) $(DEP_$(1)) | $(OUT)
	$(CC) $(WARN) $(ASAN) $(or $(INC_$(1)),$(INC)) $(FLAGS_$(1)) $(SRC_$(1)) -o $$@ $(LIBS) $(LIBS_$(1))
$(OUT)/$(1)-tsan: $(SRC_$(1)) $(HDRS) $(DEP_$(1)) | $(OUT)
	$(CC) $(WARN) $(TSAN) $(or $(INC_$(1)),$(INC)) $(FLAGS_$(1)) $(SRC_$(1)) -o $$@ $(LIBS) $(LIBS_$(1))
run-$(1)-asan run-$(1)-tsan: run-$(1)-%: $(OUT)/$(1)-%
	mkdir -p $(OUT)/d-$(1)-$$* && cd $(OUT)/d-$(1)-$$* && $(PRE_$(1)) LD_LIBRARY_PATH=$(OUT)/lib timeout 100 $(CMD_$(1)) $$< $(ARG_$(1))
endef
$(foreach t,$(TESTS),$(eval $(call TEST_RULES,$(t))))

$(OUT):
	mkdir -p $(OUT)

run-menu: $(SRC_menu) $(DEP_menu) | $(OUT)
	mkdir -p $(OUT)/d-menu
	$(CC) $(WARN) $(ASAN) -DEN1_DLT_PORT=34901 -DEN1_AA_FILES='"$(OUT)/d-menu/aa"' $(SRC_menu) -o $(OUT)/menu
	cd $(OUT)/d-menu && timeout 60 $(CMD_menu) $(OUT)/menu 34901 $(OUT)/d-menu/aa

run-script: | $(OUT)
	timeout 100 $(PY) $(HERE)/test_script.py $(AA)/en1_aa.sh

# Only compiled here: they need a head unit or QEMU to run.
build-other: | $(OUT)
	$(CC) $(WARN) -Wno-unused-result -c $(AA)/en1_label.c -o $(OUT)/label.o
	$(CC) $(WARN) -Wno-unused-result $(HERE)/../src/en1_devd.c -o $(OUT)/devd
	$(CC) $(WARN) $(INC) -c $(AA)/aap_stubs.c -o $(OUT)/stubs.o
	sh $(AA)/en1_probe.sh > $(OUT)/probe.txt

$(OUT)/mbedtls.a: | $(OUT)
	mkdir -p $(OUT)/mbed
	cd $(OUT)/mbed && $(CC) -O1 -w -c $(FLAGS_tls) -I$(AA) $(MBEDTLS)/library/*.c
	ar rcs $@ $(OUT)/mbed/*.o

$(OUT)/third.a: $(AA)/en1_h264_dec.cpp | $(OUT)
	mkdir -p $(OUT)/third
	cd $(OUT)/third && find $(MICRO)/proto_gen $(AA)/nanopb -name '*.c' | \
		xargs -P 8 -I{} sh -c '$(CC) -O1 -w -c $(INC_aap) {} -o $$(echo {} | md5sum | cut -c1-12).o'
	cd $(OUT)/third && ls $< $(OH264)/common/src/*.cpp $(OH264)/decoder/core/src/*.cpp $(OH264)/decoder/plus/src/*.cpp | \
		xargs -P 8 -I{} sh -c 'g++ -O2 -w -c $(addprefix -I$(OH264)/,api/wels common/inc decoder/core/inc decoder/plus/inc) {} -o $$(echo {} | md5sum | cut -c1-12).o'
	ar rcs $@ $(OUT)/third/*.o

$(OUT)/lib/libasound.so.2: $(HERE)/fake/asound.c | $(OUT)
	mkdir -p $(OUT)/lib
	$(CC) $(WARN) -shared -fPIC $< -o $@

$(OUT)/lib/libnvomx.so: $(HERE)/fake/nvomx.c $(AA)/en1_h264_nvomx.c | $(OUT)
	mkdir -p $(OUT)/lib
	$(CC) $(WARN) -Wno-unused-function -shared -fPIC -fvisibility=hidden $< -o $@

$(OUT)/lib/libilmClient.so: $(HERE)/fake/gfx.c | $(OUT)
	mkdir -p $(OUT)/lib
	$(CC) $(WARN) -shared -fPIC $< -o $@
	ln -sf libilmClient.so $(OUT)/lib/libEGL.so
	ln -sf libilmClient.so $(OUT)/lib/libGLESv2.so
