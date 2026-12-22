"""Write three test photos with EXIF thumbnails, at chunk size edge cases."""
import os, struct, sys

THUMB = b"\xff\xd8" + b"thumbnail" * 20 + b"\xff\xd9"


def photo(total):
    ifd0 = struct.pack(">HI", 0, 14)
    ifd1 = struct.pack(">HHHIIHHIII", 2, 0x0201, 4, 1, 14 + 30, 0x0202, 4, 1, len(THUMB), 0)
    tiff = b"MM\0*" + struct.pack(">I", 8) + ifd0 + ifd1 + THUMB
    app1 = b"Exif\0\0" + tiff
    head = b"\xff\xd8\xff\xe1" + struct.pack(">H", len(app1) + 2) + app1
    return head + os.urandom(total - len(head) - 2) + b"\xff\xd9"


for name, size in (("01010001.JPG", 5000), ("01010002.JPG", 8192), ("01010003.JPG", 100001)):
    with open(os.path.join(sys.argv[1], name), "wb") as f:
        f.write(photo(size))
