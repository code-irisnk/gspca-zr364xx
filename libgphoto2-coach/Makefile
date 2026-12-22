# Builds the driver outside the libgphoto2 source tree.
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -Wno-unused-parameter -fPIC
# libgphoto2 sets this define for its own drivers. It enables GP_LOG_E.
GP_CFLAGS := -D_GPHOTO2_INTERNAL_CODE $(shell pkg-config --cflags libgphoto2 libgphoto2_port) -I/usr/include
GP_LIBS := $(shell pkg-config --libs libgphoto2 libgphoto2_port)
GP_VERSION := $(shell pkg-config --modversion libgphoto2)
CAMLIBDIR := $(shell pkg-config --variable=libdir libgphoto2)/libgphoto2/$(GP_VERSION)
UDEVDIR := /etc/udev/rules.d

all: build/camlibs/coach.so

build/camlibs/coach.so: coach.c camlib.sym compat/config.h compat/libgphoto2/i18n.h
	mkdir -p build/camlibs
	$(CC) $(CFLAGS) -Icompat $(GP_CFLAGS) $(LDFLAGS) -shared \
		-Wl,--version-script=camlib.sym -Wl,-z,defs -o $@ coach.c $(GP_LIBS)

build/iolibs/fakeusb.so: tests/fakeusb.c tests/gphoto2-port-library.h
	mkdir -p build/iolibs
	$(CC) $(CFLAGS) -Itests $(GP_CFLAGS) -shared -o $@ tests/fakeusb.c $(GP_LIBS)

check: build/camlibs/coach.so build/iolibs/fakeusb.so
	tests/run.sh

install: build/camlibs/coach.so
	install -Dm755 build/camlibs/coach.so "$(DESTDIR)$(CAMLIBDIR)/coach.so"
	install -Dm644 70-coach-camera.rules "$(DESTDIR)$(UDEVDIR)/70-coach-camera.rules"

clean:
	rm -rf build

.PHONY: all check install clean
