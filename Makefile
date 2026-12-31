RACK_DIR ?= $(abspath ../Rack-SDK)

FLAGS += -Isrc

SOURCES += $(wildcard src/*.cpp)

DISTRIBUTABLES += $(wildcard LICENSE*) res

include $(RACK_DIR)/plugin.mk
