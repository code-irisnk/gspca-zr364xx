// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * gspca subdriver for cameras with a Zoran COACH (ZR364xx) chip
 *
 * The init sequences, the JPEG header and the device list come from the
 * zr364xx driver, which was removed from the kernel in 2023:
 *   Copyright (C) 2004  Antoine Jacquet <royale@zerezo.com>
 *
 * Tested device: Trust PowerC@m 910Z (0461:0827).
 *
 * Protocol:
 *  - Commands are vendor control requests (bRequest 1), command in wValue.
 *  - Each image arrives on the bulk IN endpoint: two 64-byte quantization
 *    tables, then baseline 4:2:2 entropy-coded data, an EOI marker and padding.
 *    A short transfer ends the image. The host supplies all other JPEG
 *    segments.
 *  - METHOD0 cameras swap the bytes in each 16-bit word.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/swab.h>

#include "gspca.h"

MODULE_AUTHOR("Antoine Jacquet <royale@zerezo.com>");
MODULE_DESCRIPTION("GSPCA/ZR364xx (Zoran COACH) USB camera driver");
MODULE_LICENSE("GPL");

#define ZR_BULK_SIZE	0x1000
#define ZR_CTRL_TIMEOUT	500	/* ms */
#define ZR_QTABLE_SIZE	64
#define ZR_SKIP_FRAMES	2	/* the first images are usually bad */

/* Init methods. The chip names that they belong to are not known. */
enum zr_method { METHOD0, METHOD1, METHOD2, METHOD3 };

/* driver_info: the init method, and flags */
#define ZR_METHOD_MASK	0x0f
#define ZR_NO_VGA	0x10	/* the camera has no 640x480 mode */

/* Resolution codes, in v4l2_pix_format.priv */
enum zr_mode { MODE_320x240, MODE_160x120, MODE_640x480 };

struct zr_cmd {
	u16 value;
	u8 len;
	u8 data[10];
};

/* DQT marker and length; the two tables come from the camera */
static const u8 jpeg_start[] = { 0xff, 0xd8, 0xff, 0xdb, 0x00, 0x84 };

/* Huffman tables, SOF0 (4:2:2) and SOS */
static const u8 jpeg_tables[] = {
	0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01,
	0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
	0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02,
	0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01,
	0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
	0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1,
	0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33,
	0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25,
	0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
	0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54,
	0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67,
	0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
	0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94,
	0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
	0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8,
	0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
	0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
	0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3,
	0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00, 0x1f,
	0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
	0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04,
	0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5,
	0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05,
	0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11,
	0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
	0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1,
	0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16,
	0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27,
	0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
	0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57,
	0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a,
	0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84,
	0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96,
	0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8,
	0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
	0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3,
	0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5,
	0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
	0xf8, 0xf9, 0xfa, 0xff, 0xc0, 0x00, 0x11, 0x08, 0x00, 0xf0, 0x01,
	0x40, 0x03, 0x01, 0x21, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01,
	0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11,
	0x00, 0x3f, 0x00
};

#define ZR_SOF_HEIGHT	437	/* offset of the height in jpeg_tables */

#define ZR_QT0_OFF	(sizeof(jpeg_start) + 1)
#define ZR_QT1_OFF	(ZR_QT0_OFF + ZR_QTABLE_SIZE + 1)
#define ZR_TABLES_OFF	(ZR_QT1_OFF + ZR_QTABLE_SIZE)
#define ZR_HEADER_SIZE	(ZR_TABLES_OFF + sizeof(jpeg_tables))

struct sd {
	struct gspca_dev gspca_dev;	/* !! must be the first item */

	struct v4l2_ctrl *exposure_auto;	/* cluster of 2 */
	struct v4l2_ctrl *exposure;
	enum zr_method method;
	u8 skip;			/* images still to drop */
	bool in_frame;			/* a header was received */
	u8 header[ZR_HEADER_SIZE];
};

/* The size is an upper limit, the camera has no fixed compression ratio */
#define ZR_MODE(w, h, code) {						\
	w, h, V4L2_PIX_FMT_JPEG, V4L2_FIELD_NONE,			\
	.bytesperline = w,						\
	.sizeimage = (w) * (h) + 1024,					\
	.colorspace = V4L2_COLORSPACE_JPEG,				\
	.priv = code }

/* 640x480 must be the last entry, see ZR_NO_VGA */
static const struct v4l2_pix_format zr_modes[] = {
	ZR_MODE(160, 120, MODE_160x120),
	ZR_MODE(320, 240, MODE_320x240),
	ZR_MODE(640, 480, MODE_640x480),
};

static void zr_cmd(struct gspca_dev *gspca_dev, u16 value,
		   const u8 *data, u8 len)
{
	int ret;

	if (gspca_dev->usb_err < 0)
		return;

	if (len)
		memcpy(gspca_dev->usb_buf, data, len);

	ret = usb_control_msg(gspca_dev->dev,
			      usb_sndctrlpipe(gspca_dev->dev, 0), 1,
			      USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
			      value, 0, len ? gspca_dev->usb_buf : NULL, len,
			      ZR_CTRL_TIMEOUT);
	if (ret < 0) {
		gspca_err(gspca_dev, "command 0x%04x failed: %d\n", value, ret);
		gspca_dev->usb_err = ret;
	}
}

static void zr_cmds(struct gspca_dev *gspca_dev, const struct zr_cmd *cmd,
		    int n)
{
	for (; n > 0; n--, cmd++)
		zr_cmd(gspca_dev, cmd->value, cmd->data, cmd->len);
}

static void zr_start_method0(struct gspca_dev *gspca_dev, u8 mode)
{
	const struct zr_cmd cmds[] = {
		{ 0x1f30 },
		{ 0xd000 },
		{ 0x3370, 10, { mode } },
		{ 0x2000 },
		{ 0x2f0f },
		{ 0x2f0f },
		{ 0x2610, 6 },
		{ 0xe107 },
		{ 0x2502 },
		{ 0x1f70 },
		{ 0xd000 },
		{ 0x9a01, 2 },
	};

	zr_cmds(gspca_dev, cmds, ARRAY_SIZE(cmds));
}

static void zr_start_method1(struct gspca_dev *gspca_dev, u8 mode)
{
	const struct zr_cmd cmds[] = {
		{ 0x1f30 },
		{ 0xd000 },
		{ 0xf000 + mode },
		{ 0x2000 },
		{ 0x2f0f },
		{ 0x2650 },
		{ 0xe107 },
		{ 0x2502, 2, { 0xff, 0xff } },
		{ 0x1f70 },
		{ 0xd000 },
		{ 0xd000 },
		{ 0xd000 },
		{ 0x9a01, 2 },
	};

	zr_cmds(gspca_dev, cmds, ARRAY_SIZE(cmds));
}

static void zr_start_method2(struct gspca_dev *gspca_dev, u8 mode)
{
	const struct zr_cmd cmds[] = {
		{ 0x1f30 },
		{ 0xf000 + mode },
		{ 0x2000 },
		{ 0x2f0f },
		{ 0x2650 },
		{ 0xe107 },
		{ 0x2502, 2, { 0xff, 0xff } },
		{ 0x1f70 },
	};

	zr_cmds(gspca_dev, cmds, ARRAY_SIZE(cmds));
}

/*
 * 0x2000 selects automatic exposure and 0x2001 manual exposure. 0x60xx sets
 * the exposure time in steps of 1/8 EV: t = 8 s / 2^(xx / 8). The formula is
 * from frame rates measured on a 0461:0827. The zr364xx driver used 0x2001 and
 * 0x60xx as a brightness control, which disabled the automatic exposure.
 */
static void zr_set_exposure(struct gspca_dev *gspca_dev, bool manual, s32 val)
{
	if (!manual) {
		zr_cmd(gspca_dev, 0x2000, NULL, 0);
		return;
	}
	zr_cmd(gspca_dev, 0x2001, NULL, 0);
	zr_cmd(gspca_dev, 0x6000 + 127 - val, NULL, 0);
}

/* called on probe */
static int sd_config(struct gspca_dev *gspca_dev,
		     const struct usb_device_id *id)
{
	struct sd *sd = (struct sd *)gspca_dev;
	struct cam *cam = &gspca_dev->cam;

	sd->method = id->driver_info & ZR_METHOD_MASK;

	cam->cam_mode = zr_modes;
	cam->nmodes = ARRAY_SIZE(zr_modes);
	if (id->driver_info & ZR_NO_VGA)
		cam->nmodes--;
	cam->bulk = 1;
	cam->bulk_size = ZR_BULK_SIZE;
	cam->bulk_nurbs = 1;
	return 0;
}

/* called on probe and resume; the camera needs no setup before streaming */
static int sd_init(struct gspca_dev *gspca_dev)
{
	return 0;
}

static int sd_start(struct gspca_dev *gspca_dev)
{
	struct sd *sd = (struct sd *)gspca_dev;
	const struct v4l2_pix_format *pix = &gspca_dev->pixfmt;
	u8 mode = zr_modes[gspca_dev->curr_mode].priv;
	u8 *tables = sd->header + ZR_TABLES_OFF;
	static const u8 method3_mode[] = {
		[MODE_320x240] = 1,
		[MODE_160x120] = 4,
		[MODE_640x480] = 0,
	};

	memcpy(sd->header, jpeg_start, sizeof(jpeg_start));
	sd->header[ZR_QT0_OFF - 1] = 0;		/* table 0, 8 bits */
	sd->header[ZR_QT1_OFF - 1] = 1;		/* table 1, 8 bits */
	memcpy(tables, jpeg_tables, sizeof(jpeg_tables));
	tables[ZR_SOF_HEIGHT] = pix->height >> 8;
	tables[ZR_SOF_HEIGHT + 1] = pix->height;
	tables[ZR_SOF_HEIGHT + 2] = pix->width >> 8;
	tables[ZR_SOF_HEIGHT + 3] = pix->width;

	sd->in_frame = false;
	sd->skip = ZR_SKIP_FRAMES;

	switch (sd->method) {
	case METHOD0:
		zr_start_method0(gspca_dev, mode);
		break;
	case METHOD1:
		zr_start_method1(gspca_dev, mode);
		break;
	case METHOD2:
		zr_start_method2(gspca_dev, mode);
		break;
	case METHOD3:
		zr_start_method2(gspca_dev, method3_mode[mode]);
		break;
	}

	/*
	 * The core applies the controls before it sets the streaming flag, so
	 * sd_s_ctrl() ignores them. The init sequence selected auto exposure.
	 */
	if (v4l2_ctrl_g_ctrl(sd->exposure_auto) == V4L2_EXPOSURE_MANUAL)
		zr_set_exposure(gspca_dev, true,
				v4l2_ctrl_g_ctrl(sd->exposure));

	return gspca_dev->usb_err;
}

/* called on streamoff, and on disconnect */
static void sd_stopN(struct gspca_dev *gspca_dev)
{
	if (!gspca_dev->present)
		return;

	zr_cmd(gspca_dev, 0x1f30, NULL, 0);
	if (((struct sd *)gspca_dev)->method != METHOD2 &&
	    ((struct sd *)gspca_dev)->method != METHOD3)
		zr_cmd(gspca_dev, 0xd000, NULL, 0);

	/* a fast stop and start can crash the camera */
	msleep(100);
}

/*
 * Finish the image: cut the padding after EOI. Returns false if the image is
 * damaged: no EOI, or a run of 0xff, which entropy-coded data cannot contain.
 */
static bool zr_trim_image(struct gspca_dev *gspca_dev)
{
	const u8 *p = gspca_dev->image;
	int i, eoi = -1;

	for (i = gspca_dev->image_len - 2; i >= (int)ZR_HEADER_SIZE; i--) {
		if (p[i] != 0xff)
			continue;
		if (eoi < 0) {
			if (p[i + 1] == 0xd9)
				eoi = i;
		} else if (p[i + 1] == 0xff && p[i + 2] == 0xff) {
			return false;
		}
	}
	if (eoi < 0)
		return false;

	gspca_dev->image_len = eoi + 2;
	return true;
}

/* called in interrupt context for each bulk transfer */
static void sd_pkt_scan(struct gspca_dev *gspca_dev, u8 *data, int len)
{
	struct sd *sd = (struct sd *)gspca_dev;
	bool last = len < ZR_BULK_SIZE;

	if (sd->method == METHOD0)
		swab16_array((u16 *)data, len / 2);

	if (!sd->in_frame) {
		if (len < 2 * ZR_QTABLE_SIZE) {
			gspca_dbg(gspca_dev, D_PACK, "no image header, len %d\n",
				  len);
			return;
		}
		sd->in_frame = true;
		if (!sd->skip) {
			memcpy(sd->header + ZR_QT0_OFF, data, ZR_QTABLE_SIZE);
			memcpy(sd->header + ZR_QT1_OFF, data + ZR_QTABLE_SIZE,
			       ZR_QTABLE_SIZE);
			gspca_frame_add(gspca_dev, FIRST_PACKET,
					sd->header, ZR_HEADER_SIZE);
		}
		data += 2 * ZR_QTABLE_SIZE;
		len -= 2 * ZR_QTABLE_SIZE;
	}

	if (!sd->skip)
		gspca_frame_add(gspca_dev, INTER_PACKET, data, len);

	if (!last)
		return;

	sd->in_frame = false;
	if (sd->skip) {
		sd->skip--;
		return;
	}

	/* no image: no buffer was queued, or it was too small */
	if (!gspca_dev->image || gspca_dev->last_packet_type == DISCARD_PACKET)
		return;

	if (!zr_trim_image(gspca_dev)) {
		gspca_dbg(gspca_dev, D_FRAM, "damaged image dropped\n");
		gspca_frame_add(gspca_dev, DISCARD_PACKET, NULL, 0);
		return;
	}
	gspca_frame_add(gspca_dev, LAST_PACKET, NULL, 0);
}

static int sd_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gspca_dev *gspca_dev =
		container_of(ctrl->handler, struct gspca_dev, ctrl_handler);
	struct sd *sd = (struct sd *)gspca_dev;

	gspca_dev->usb_err = 0;

	if (!gspca_dev->streaming)
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE_AUTO:
		zr_set_exposure(gspca_dev, ctrl->val == V4L2_EXPOSURE_MANUAL,
				sd->exposure->val);
		break;
	}
	return gspca_dev->usb_err;
}

static const struct v4l2_ctrl_ops sd_ctrl_ops = {
	.s_ctrl = sd_s_ctrl,
};

static int sd_init_controls(struct gspca_dev *gspca_dev)
{
	struct sd *sd = (struct sd *)gspca_dev;
	struct v4l2_ctrl_handler *hdl = &gspca_dev->ctrl_handler;

	gspca_dev->vdev.ctrl_handler = hdl;
	v4l2_ctrl_handler_init(hdl, 2);
	sd->exposure_auto = v4l2_ctrl_new_std_menu(hdl, &sd_ctrl_ops,
						   V4L2_CID_EXPOSURE_AUTO,
						   V4L2_EXPOSURE_MANUAL, 0,
						   V4L2_EXPOSURE_AUTO);
	/* the camera accepts up to 127 (8 s), 104 is approximately 1 s */
	sd->exposure = v4l2_ctrl_new_std(hdl, &sd_ctrl_ops,
					 V4L2_CID_EXPOSURE, 0, 104, 1, 64);
	if (hdl->error) {
		pr_err("Could not initialize controls\n");
		return hdl->error;
	}
	v4l2_ctrl_auto_cluster(2, &sd->exposure_auto, V4L2_EXPOSURE_MANUAL,
			       false);
	return 0;
}

static const struct sd_desc sd_desc = {
	.name		= KBUILD_MODNAME,
	.config		= sd_config,
	.init		= sd_init,
	.init_controls	= sd_init_controls,
	.start		= sd_start,
	.stopN		= sd_stopN,
	.pkt_scan	= sd_pkt_scan,
};

static const struct usb_device_id device_table[] = {
	/* tested with this driver */
	{ USB_DEVICE(0x0461, 0x0827), .driver_info = METHOD0 | ZR_NO_VGA },
	/* same Windows driver package as 0461:0827, not tested */
	{ USB_DEVICE(0x0461, 0x0823), .driver_info = METHOD0 | ZR_NO_VGA },
	{ USB_DEVICE(0x06d6, 0x003d), .driver_info = METHOD0 | ZR_NO_VGA },
	/* from the zr364xx driver, not tested with this one */
	{ USB_DEVICE(0x08ca, 0x0109), .driver_info = METHOD0 },
	{ USB_DEVICE(0x041e, 0x4024), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0d64, 0x0108), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0546, 0x3187), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0d64, 0x3108), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0595, 0x4343), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0bb0, 0x500d), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0feb, 0x2004), .driver_info = METHOD0 },
	{ USB_DEVICE(0x055f, 0xb500), .driver_info = METHOD0 },
	{ USB_DEVICE(0x08ca, 0x2062), .driver_info = METHOD2 },
	{ USB_DEVICE(0x052b, 0x1a18), .driver_info = METHOD1 },
	{ USB_DEVICE(0x04c8, 0x0729), .driver_info = METHOD0 },
	{ USB_DEVICE(0x04f2, 0xa208), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0784, 0x0040), .driver_info = METHOD1 },
	{ USB_DEVICE(0x06d6, 0x0034), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0a17, 0x0062), .driver_info = METHOD2 },
	{ USB_DEVICE(0x06d6, 0x003b), .driver_info = METHOD0 },
	{ USB_DEVICE(0x0a17, 0x004e), .driver_info = METHOD2 },
	{ USB_DEVICE(0x041e, 0x405d), .driver_info = METHOD2 },
	{ USB_DEVICE(0x08ca, 0x2102), .driver_info = METHOD3 },
	{ }
};
MODULE_DEVICE_TABLE(usb, device_table);

static int sd_probe(struct usb_interface *intf, const struct usb_device_id *id)
{
	return gspca_dev_probe(intf, id, &sd_desc, sizeof(struct sd),
			       THIS_MODULE);
}

static struct usb_driver sd_driver = {
	.name		= KBUILD_MODNAME,
	.id_table	= device_table,
	.probe		= sd_probe,
	.disconnect	= gspca_disconnect,
#ifdef CONFIG_PM
	.suspend	= gspca_suspend,
	.resume		= gspca_resume,
	.reset_resume	= gspca_resume,
#endif
};

module_usb_driver(sd_driver);
