# libgphoto2 driver for Zoran COACH cameras

Lets gphoto2 list, download and take photos on the Trust PowerC@m 910Z
(USB `0461:0827`). Deleting photos is not supported.

## Install

Needs a C compiler, `pkg-config`, gphoto2 and the libgphoto2 headers.

```sh
make
make check          # tests with a simulated camera, needs python3
sudo make install
sudo udevadm control --reload
```

Then replug the camera. Run `make clean && make && sudo make install` again
after each libgphoto2 update: drivers live in a directory named after its version.

## Use

```sh
gphoto2 --summary
gphoto2 --list-files
gphoto2 --get-file 1
gphoto2 --get-all-files
gphoto2 --capture-image-and-download --keep
```

- Video (`/dev/videoN`) is unavailable while gphoto2 runs and returns afterwards.
- If gphoto2 is killed, video stays unavailable. Replug the camera.
- Without `--keep`, gphoto2 tries to delete the new photo and reports an error.
- File managers do not mount the camera, because that would block video.
- After a failed capture gphoto2 can exit with 0. Check its messages.

## Untested

USB `0461:0823` and `06d6:003d` use the same Windows driver. They are listed as
experimental.

## License

LGPL-2.1-or-later, see [LICENSE](LICENSE).
