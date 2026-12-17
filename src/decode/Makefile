# ZhengYuan_Visual 解码侧构建（板端 aarch64 / RDK S100）
# 在项目根目录执行：make -C src/decode
#
# 产物：src/decode/vdec
TARGET := vdec

ROOT := ../..
CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -pthread -I$(ROOT)
LDFLAGS ?= -pthread -lrt

# Horizon media codec + memory + VPS (PYM) SDK
HB_ROOT := $(HOBOT_ROOTFS_DIR)
ifeq ($(HB_ROOT),)
HB_ROOT := /usr/hobot
endif
INCS := -I$(HB_ROOT)/include
LIBS := -L$(HB_ROOT)/lib -lhbmem -lalog -lmultimedia -lvpf -lvio -lcam
# ffmpeg (libavformat/libavcodec/libavutil) for container demuxing
FFMPEG_LIBS := -lavformat -lavcodec -lavutil

OBJDIR := build
OBJS := $(OBJDIR)/hb_vdec.o \
        $(OBJDIR)/hb_vps.o \
        $(OBJDIR)/letterbox.o \
        $(OBJDIR)/sei_time.o \
        $(OBJDIR)/stream_source.o \
        $(OBJDIR)/decode_config.o \
        $(OBJDIR)/frame_sink.o \
        $(OBJDIR)/frame_shm.o \
        $(OBJDIR)/main.o
DEPS := $(OBJS:.o=.d)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS) | $(OBJDIR)
	$(CXX) -O2 -o $@ $(OBJS) $(LDFLAGS) $(LIBS) $(FFMPEG_LIBS)

$(OBJDIR)/hb_vdec.o: $(ROOT)/adapt/hb_vdec.cpp | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCS) -MMD -MP -c $< -o $@

$(OBJDIR)/hb_vps.o: $(ROOT)/adapt/hb_vps.cpp | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCS) -MMD -MP -c $< -o $@

$(OBJDIR)/frame_shm.o: $(ROOT)/src/common/frame_shm.cpp | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCS) -MMD -MP -c $< -o $@

$(OBJDIR)/%.o: %.cpp | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCS) -MMD -MP -c $< -o $@

$(OBJDIR):
	mkdir -p $(OBJDIR)

-include $(DEPS)

clean:
	rm -rf $(OBJDIR) $(TARGET)
