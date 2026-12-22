/* coach.c
 *
 * Photo access for cameras with a Zoran COACH chip, for example the
 * Trust PowerC@m 910Z.
 *
 * Copyright (c) 2026 Iris Nkrichronos
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA
 */

/*
 * Every command is a vendor request with bRequest 1. The high byte of wValue
 * is the opcode and the low byte is an argument. Numbers are little endian.
 * Photo data arrives on the bulk IN endpoint.
 *
 * Opcode 0xba deletes objects. It was never tested, so this driver does not
 * use it. Do not send opcodes that are not listed here: some of them probably
 * write registers.
 */

#define _DEFAULT_SOURCE
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <gphoto2/gphoto2-library.h>
#include <gphoto2/gphoto2-port-log.h>
#include <gphoto2/gphoto2-port.h>
#include <gphoto2/gphoto2-result.h>

#include "libgphoto2/i18n.h"

#define GP_MODULE "coach"

#define CHECK(result) do { int r_ = (result); if (r_ < 0) return r_; } while (0)

enum {
	OP_ABORT	= 0x02,
	OP_SET_MODE	= 0x1f,
	OP_EXPOSURE	= 0x20,
	OP_DOWNLOAD	= 0x93,
	OP_OBJECT_TYPE	= 0xae,
	OP_SELECT	= 0xb2,
	OP_CARD_INFO	= 0xb6,
	OP_OBJECT_INFO	= 0xb9,
	OP_CARD_BUSY	= 0xbf,
	OP_GET_MODE	= 0xd0,
	OP_COMPRESSION	= 0xe1,
	OP_SAVING	= 0xee,
	OP_VERSION	= 0xf8
};

enum {
	MODE_IDLE	= 0x30,
	MODE_STILL_VIEW	= 0x40,
	MODE_SHOOT	= 0x50,
	MODE_SHOOTING	= 0x80	/* only reported by the camera */
};

#define OBJECT_JPEG	1
#define CHUNK_SIZE	0x1000
#define MAX_PHOTO_SIZE	(64 << 20)
#define NAME_SIZE	32

#define TIMEOUT		1000
#define TIMEOUT_STATUS	10000
#define TIMEOUT_BULK	10000
/* the camera can hold a mode request until the new mode is ready */
#define TIMEOUT_MODE	20000

static const struct {
	const char *model;
	int vendor, product;
	CameraDriverStatus status;
} models[] = {
	{ "Trust PowerC@m 910Z", 0x0461, 0x0827, GP_DRIVER_STATUS_TESTING },
	/* same Windows driver, never tested with this one */
	{ "Trust PowerC@m 910Z (0461:0823)", 0x0461, 0x0823,
	  GP_DRIVER_STATUS_EXPERIMENTAL },
	{ "Trust PowerC@m 910Z (06d6:003d)", 0x06d6, 0x003d,
	  GP_DRIVER_STATUS_EXPERIMENTAL },
};

static unsigned int
get_u16 (const unsigned char *p)
{
	return p[0] | p[1] << 8;
}

static unsigned int
get_u32 (const unsigned char *p)
{
	return get_u16 (p) | (unsigned int)get_u16 (p + 2) << 16;
}

static long
now_ms (void)
{
	struct timespec ts;

	clock_gettime (CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

/**********************************************************************/
/* Commands                                                           */
/**********************************************************************/

static int
coach_write (GPPort *port, int op, int arg, unsigned char *data, int size,
	     int timeout)
{
	int r;

	CHECK (gp_port_set_timeout (port, timeout));
	r = gp_port_usb_msg_write (port, 1, op << 8 | arg, 0, (char *)data,
				   size);
	if (r < 0)
		GP_LOG_E ("command %02x %02x failed: %s", op, arg,
			  gp_result_as_string (r));
	return r < 0 ? r : GP_OK;
}

static int
coach_write_u16 (GPPort *port, int op, unsigned int value)
{
	unsigned char data[2] = { value & 0xff, value >> 8 };

	return coach_write (port, op, 0, data, sizeof (data), TIMEOUT);
}

static int
coach_read (GPPort *port, int op, int arg, unsigned char *data, int size)
{
	int r;

	CHECK (gp_port_set_timeout (port, TIMEOUT));
	r = gp_port_usb_msg_read (port, 1, op << 8 | arg, 0, (char *)data,
				  size);
	if (r >= 0 && r != size) {
		GP_LOG_E ("command %02x %02x returned %d bytes, expected %d",
			  op, arg, r, size);
		return GP_ERROR_CORRUPTED_DATA;
	}
	if (r < 0)
		GP_LOG_E ("command %02x %02x failed: %s", op, arg,
			  gp_result_as_string (r));
	return r < 0 ? r : GP_OK;
}

static int
coach_wait_mode (GPPort *port, int mode, int timeout)
{
	long end = now_ms () + timeout;
	unsigned char status[4];
	int r;

	for (;;) {
		CHECK (gp_port_set_timeout (port, TIMEOUT_STATUS));
		r = gp_port_usb_msg_read (port, 1, OP_GET_MODE << 8, 0,
					  (char *)status, sizeof (status));
		CHECK (r);
		/* the camera can return no data while it changes modes */
		if (r == sizeof (status) && status[1] == mode)
			return GP_OK;
		if (now_ms () > end) {
			GP_LOG_E ("camera did not enter mode %02x", mode);
			return GP_ERROR_TIMEOUT;
		}
		usleep (10 * 1000);
	}
}

static int
coach_set_mode (GPPort *port, int mode)
{
	CHECK (coach_write (port, OP_SET_MODE, mode, NULL, 0, TIMEOUT_MODE));
	return coach_wait_mode (port, mode, 5000);
}

/* Mount the card. Get the number of photos and how many more fit. */
static int
coach_open_card (GPPort *port, unsigned int *count, unsigned int *space,
		 GPContext *context)
{
	long end = now_ms () + 15000;
	unsigned char d[10];
	int arg = 1;

	for (;;) {
		CHECK (coach_read (port, OP_CARD_BUSY, arg, d, 2));
		if (!get_u16 (d))
			break;
		if (now_ms () > end) {
			gp_context_error (context, _("The memory card is not "
						     "ready."));
			return GP_ERROR_TIMEOUT;
		}
		arg = 0;
		usleep (50 * 1000);
	}
	CHECK (coach_write_u16 (port, OP_OBJECT_TYPE, OBJECT_JPEG));
	CHECK (coach_read (port, OP_CARD_INFO, 0, d, 10));
	if (get_u16 (d)) {
		gp_context_error (context, _("The camera has no usable memory "
					     "card (status %d)."), get_u16 (d));
		return GP_ERROR_CAMERA_ERROR;
	}
	*count = get_u16 (d + 2);
	*space = get_u16 (d + 4);
	return GP_OK;
}

/* Select a photo, from 1, and get its name and size. */
static int
coach_select (GPPort *port, unsigned int number, char name[NAME_SIZE],
	      unsigned int *size)
{
	unsigned char d[26];
	int i;

	CHECK (coach_write_u16 (port, OP_SELECT, number));
	CHECK (coach_write_u16 (port, OP_OBJECT_TYPE, OBJECT_JPEG));
	CHECK (coach_read (port, OP_OBJECT_INFO, 0, d, sizeof (d)));
	if (get_u16 (d)) {
		GP_LOG_E ("photo %u: camera reports status %u", number,
			  get_u16 (d));
		return GP_ERROR_CAMERA_ERROR;
	}

	/* 14 characters, the two bytes of each 16-bit word are swapped */
	for (i = 0; i < 14; i++) {
		unsigned char c = d[2 + (i ^ 1)];

		if (c == '\0' || c == ' ')
			break;
		name[i] = (c > ' ' && c < 0x7f && c != '/') ? c : '_';
	}
	name[i] = '\0';
	*size = get_u32 (d + 18);
	return GP_OK;
}

static void
make_unique_name (char out[NAME_SIZE], unsigned int number, const char *name)
{
	snprintf (out, NAME_SIZE, "%05u_%.14s", number, *name ? name : "photo.jpg");
}

/* Select the photo that file_list_func() listed under this name. */
static int
coach_find (Camera *camera, const char *folder, const char *filename,
	    unsigned int *size, GPContext *context)
{
	char name[NAME_SIZE], unique[NAME_SIZE];
	int number;

	number = gp_filesystem_number (camera->fs, folder, filename, context);
	CHECK (number);
	number++;
	CHECK (coach_select (camera->port, number, name, size));
	make_unique_name (unique, number, name);
	if (strcmp (filename, name) && strcmp (filename, unique)) {
		GP_LOG_E ("photo %d is '%s', expected '%s'", number, name,
			  filename);
		return GP_ERROR_FILE_NOT_FOUND;
	}
	return GP_OK;
}

/*
 * Size of the photo up to the end of its EXIF segment, or 0 if it has none.
 * The camera writes the EXIF segment directly after SOI. Needs 12 bytes.
 */
static unsigned int
exif_end (const unsigned char *data)
{
	unsigned int size = data[4] << 8 | data[5];

	if (memcmp (data, "\xff\xd8\xff\xe1", 4) || size < 8 ||
	    memcmp (data + 6, "Exif\0", 6))
		return 0;
	return 4 + size;
}

/*
 * Download the selected photo. With exif_only, stop after the EXIF segment:
 * a full photo takes about 8 seconds. The caller frees the data.
 */
static int
coach_download (GPPort *port, unsigned int size, int exif_only,
		unsigned char **data, GPContext *context)
{
	unsigned int total = size, done = 0, end, id;
	unsigned char *buf;
	int r = GP_OK;

	if (size < 12 || size > MAX_PHOTO_SIZE) {
		GP_LOG_E ("photo size %u is not plausible", size);
		return GP_ERROR_CORRUPTED_DATA;
	}
	/* the last read also asks for a full chunk */
	buf = malloc (size + CHUNK_SIZE);
	if (!buf)
		return GP_ERROR_NO_MEMORY;

	id = gp_context_progress_start (context, size, _("Downloading..."));
	r = coach_write (port, OP_DOWNLOAD, 0, NULL, 0, TIMEOUT);
	if (r == GP_OK)
		r = gp_port_set_timeout (port, TIMEOUT_BULK);
	while (r >= 0 && done < size) {
		r = gp_port_read (port, (char *)buf + done, CHUNK_SIZE);
		if (r < 0)
			break;
		done += r;
		if (exif_only && done == (unsigned int)r && r >= 12) {
			end = exif_end (buf);
			if (!end || end > total) {
				GP_LOG_E ("photo has no EXIF data");
				r = GP_ERROR_CORRUPTED_DATA;
				break;
			}
			size = end;
		}
		if (r < CHUNK_SIZE && done < size) {
			GP_LOG_E ("transfer ended at %u of %u bytes", done,
				  size);
			r = GP_ERROR_CORRUPTED_DATA;
			break;
		}
		gp_context_progress_update (context, id,
					    done < size ? done : size);
		if (done < size && gp_context_cancel (context) ==
						GP_CONTEXT_FEEDBACK_CANCEL)
			r = GP_ERROR_CANCEL;
	}
	gp_context_progress_stop (context, id);

	if (r < 0 || done < total) {
		int abort_r = coach_write (port, OP_ABORT, 0, NULL, 0, TIMEOUT);

		if (r >= 0)
			r = abort_r;
	}
	if (r < 0) {
		free (buf);
		return r;
	}
	if (buf[0] != 0xff || buf[1] != 0xd8) {
		GP_LOG_E ("photo data does not start with a JPEG header");
		free (buf);
		return GP_ERROR_CORRUPTED_DATA;
	}
	*data = buf;
	return GP_OK;
}

/* Take one photo. It is saved on the card. Leaves the camera in any mode. */
static int
coach_shoot (GPPort *port)
{
	unsigned char d[4];
	long end;

	CHECK (coach_write (port, OP_COMPRESSION, 7, NULL, 0, TIMEOUT));
	CHECK (coach_write (port, OP_EXPOSURE, 0, NULL, 0, TIMEOUT));
	CHECK (coach_set_mode (port, MODE_STILL_VIEW));
	sleep (2);	/* let the automatic exposure settle */

	/* Never repeat this command: each one takes a photo. */
	CHECK (coach_write (port, OP_SET_MODE, MODE_SHOOT, NULL, 0,
			    TIMEOUT_MODE));
	CHECK (coach_wait_mode (port, MODE_SHOOT, 15000));
	CHECK (coach_wait_mode (port, MODE_SHOOTING, 15000));
	CHECK (coach_wait_mode (port, MODE_STILL_VIEW, 15000));

	end = now_ms () + 30000;
	for (;;) {
		CHECK (coach_read (port, OP_SAVING, 0, d, sizeof (d)));
		if (!get_u16 (d + 2))
			return GP_OK;
		if (now_ms () > end) {
			GP_LOG_E ("the camera did not finish saving");
			return GP_ERROR_TIMEOUT;
		}
		usleep (50 * 1000);
	}
}

/**********************************************************************/
/* Filesystem functions                                               */
/**********************************************************************/

static int
file_list_func (CameraFilesystem *fs, const char *folder, CameraList *list,
		void *user_data, GPContext *context)
{
	Camera *camera = user_data;
	unsigned int i, count, space, size;
	char name[NAME_SIZE], unique[NAME_SIZE];

	CHECK (coach_open_card (camera->port, &count, &space, context));
	for (i = 1; i <= count; i++) {
		CHECK (coach_select (camera->port, i, name, &size));
		/* names can repeat, the camera does not report folders */
		if (!*name || gp_list_find_by_name (list, NULL, name) >= 0) {
			make_unique_name (unique, i, name);
			CHECK (gp_list_append (list, unique, NULL));
		} else {
			CHECK (gp_list_append (list, name, NULL));
		}
	}
	return GP_OK;
}

static int
get_info_func (CameraFilesystem *fs, const char *folder, const char *filename,
	       CameraFileInfo *info, void *user_data, GPContext *context)
{
	unsigned int size;

	CHECK (coach_find (user_data, folder, filename, &size, context));
	info->preview.fields = GP_FILE_INFO_NONE;
	info->file.fields = GP_FILE_INFO_TYPE | GP_FILE_INFO_SIZE;
	strcpy (info->file.type, GP_MIME_JPEG);
	info->file.size = size;
	return GP_OK;
}

static int
get_file_func (CameraFilesystem *fs, const char *folder, const char *filename,
	       CameraFileType type, CameraFile *file, void *user_data,
	       GPContext *context)
{
	Camera *camera = user_data;
	unsigned char *data;
	unsigned int size;
	int r;

	/* libgphoto2 makes the previews from the EXIF data */
	if (type != GP_FILE_TYPE_NORMAL && type != GP_FILE_TYPE_EXIF)
		return GP_ERROR_NOT_SUPPORTED;

	CHECK (coach_find (camera, folder, filename, &size, context));
	CHECK (coach_download (camera->port, size, type == GP_FILE_TYPE_EXIF,
			       &data, context));

	if (type == GP_FILE_TYPE_EXIF) {
		size = exif_end (data) - 6;
		memmove (data, data + 6, size);
	}

	r = gp_file_set_mime_type (file, type == GP_FILE_TYPE_EXIF ?
				   GP_MIME_EXIF : GP_MIME_JPEG);
	if (r < 0) {
		free (data);
		return r;
	}
	/* takes ownership of the data */
	return gp_file_set_data_and_size (file, (char *)data, size);
}

static CameraFilesystemFuncs fsfuncs = {
	.file_list_func = file_list_func,
	.get_info_func = get_info_func,
	.get_file_func = get_file_func,
};

/**********************************************************************/
/* Camera functions                                                   */
/**********************************************************************/

static int
camera_exit (Camera *camera, GPContext *context)
{
	return coach_write (camera->port, OP_SET_MODE, MODE_IDLE, NULL, 0,
			    TIMEOUT_MODE);
}

static int
camera_capture (Camera *camera, CameraCaptureType type, CameraFilePath *path,
		GPContext *context)
{
	unsigned int before, after, space;
	CameraList *list;
	const char *name;
	int r, idle;

	if (type != GP_CAPTURE_IMAGE)
		return GP_ERROR_NOT_SUPPORTED;

	CHECK (coach_open_card (camera->port, &before, &space, context));
	if (!space) {
		gp_context_error (context, _("The memory card is full."));
		return GP_ERROR_NO_SPACE;
	}

	r = coach_shoot (camera->port);
	idle = coach_set_mode (camera->port, MODE_IDLE);
	CHECK (r);
	CHECK (idle);

	CHECK (coach_open_card (camera->port, &after, &space, context));
	if (after != before + 1) {
		GP_LOG_E ("photo count went from %u to %u", before, after);
		return GP_ERROR_CAMERA_ERROR;
	}

	/* read the list again: it decides the name of the new photo */
	CHECK (gp_filesystem_reset (camera->fs));
	CHECK (gp_list_new (&list));
	r = gp_filesystem_list_files (camera->fs, "/", list, context);
	if (r >= 0)
		r = gp_list_get_name (list, after - 1, &name);
	if (r >= 0) {
		strcpy (path->folder, "/");
		snprintf (path->name, sizeof (path->name), "%s", name);
	}
	gp_list_free (list);
	return r < 0 ? r : GP_OK;
}

static int
camera_summary (Camera *camera, CameraText *summary, GPContext *context)
{
	unsigned int count, space;
	unsigned char v[10];

	CHECK (coach_read (camera->port, OP_VERSION, 0, v, sizeof (v)));
	CHECK (coach_open_card (camera->port, &count, &space, context));
	snprintf (summary->text, sizeof (summary->text),
		  _("Photos on the card: %u\n"
		    "Space for: %u more\n"
		    "Version data: %02x%02x %02x%02x %02x%02x %02x%02x "
		    "%02x%02x\n"),
		  count, space, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
		  v[8], v[9]);
	return GP_OK;
}

static int
camera_about (Camera *camera, CameraText *about, GPContext *context)
{
	strcpy (about->text, _("Zoran COACH camera driver\n"
			       "Lists, downloads and takes photos. It cannot "
			       "delete photos."));
	return GP_OK;
}

int
camera_id (CameraText *id)
{
	strcpy (id->text, "zoran-coach");
	return GP_OK;
}

int
camera_abilities (CameraAbilitiesList *list)
{
	CameraAbilities a;
	unsigned int i;

	for (i = 0; i < sizeof (models) / sizeof (models[0]); i++) {
		memset (&a, 0, sizeof (a));
		strcpy (a.model, models[i].model);
		a.status = models[i].status;
		a.port = GP_PORT_USB;
		a.usb_vendor = models[i].vendor;
		a.usb_product = models[i].product;
		a.operations = GP_OPERATION_CAPTURE_IMAGE;
		a.file_operations = GP_FILE_OPERATION_PREVIEW |
				    GP_FILE_OPERATION_EXIF;
		a.folder_operations = GP_FOLDER_OPERATION_NONE;
		CHECK (gp_abilities_list_append (list, a));
	}
	return GP_OK;
}

int
camera_init (Camera *camera, GPContext *context)
{
	camera->functions->exit = camera_exit;
	camera->functions->capture = camera_capture;
	camera->functions->summary = camera_summary;
	camera->functions->about = camera_about;
	CHECK (gp_filesystem_set_funcs (camera->fs, &fsfuncs, camera));

	return coach_set_mode (camera->port, MODE_IDLE);
}
