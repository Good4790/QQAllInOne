export TARGET = iphone:clang:16.5:15.0
export ARCHS = arm64
export DEBUG = 0

include $(THEOS)/makefiles/common.mk

TWEAK_NAME = QQMsgListTopAd
QQMsgListTopAd_FILES = ad184.c load.m
QQMsgListTopAd_CFLAGS = -O2
QQMsgListTopAd_LDFLAGS = -lobjc \
	-Wl,-install_name,@loader_path/.jbroot/Library/MobileSubstrate/DynamicLibraries/QQMsgListTopAd.dylib \
	-Wl,-current_version,1.0.0 -Wl,-compatibility_version,1.0.0 \
	-Wl,-headerpad_max_install_names

include $(THEOS_MAKE_PATH)/tweak.mk
