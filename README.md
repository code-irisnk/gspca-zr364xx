# gspca-zr364xx

Linux webcam driver for the Trust PowerC@m 910Z (USB `0461:0827`) and other
cameras with a Zoran COACH chip. It replaces the `zr364xx` driver, which was
removed from the kernel in 2023.

It gives 320x240 at about 19 fps and 160x120 at about 29 fps, as JPEG, with
automatic or manual exposure.

For the photos on the camera, see the gphoto2 driver in
[libgphoto2-coach](libgphoto2-coach/README.md).

![An orange Clawd figure with squinting eyes](docs/clawd.jpg)

Taken with the PowerC@m 910Z and gphoto2.

Only `0461:0827` is tested, on kernel 7.4.0. The other IDs in `device_table`
come from the old driver and from the Windows driver.

## Install with DKMS

Needs `dkms`, the headers of your kernel, and a kernel with `CONFIG_USB_GSPCA`.

```sh
sudo install -Dm644 -t /usr/src/gspca-zr364xx-0.1 Makefile dkms.conf gspca.h gspca_zr364xx.c
sudo dkms install gspca-zr364xx/0.1
```

Replug the camera. DKMS builds the driver again for each new kernel.

If the module fails to load with "Key was rejected by service", your kernel
accepts only signed modules and does not trust the DKMS key.

Uninstall: `sudo dkms remove gspca-zr364xx/0.1 --all`

To try it without installing: `make`, then `sudo make load`.

## Use

```sh
v4l2-ctl --list-devices
ffplay -fflags nobuffer -flags low_delay /dev/videoN
```

If the picture is dark, set a longer exposure (0 to 104, lower frame rate):

```sh
v4l2-ctl -d /dev/videoN --set-ctrl=auto_exposure=1 --set-ctrl=exposure=92
v4l2-ctl -d /dev/videoN --set-ctrl=auto_exposure=0    # automatic again
```

## License

GPL-2.0, see [LICENSE](LICENSE). `gspca.h` is a copy from the Linux kernel.
`libgphoto2-coach/` is LGPL-2.1-or-later.
