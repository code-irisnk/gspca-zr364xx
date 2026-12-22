/*
 * A fake COACH camera as a libgphoto2 port driver, so that the real gphoto2
 * program can test coach.so without a camera.
 *
 * COACH_CARD   directory with the photos on the card
 * COACH_NAMES  names to report, separated by commas (default: file names)
 * COACH_FAULT  "short": the download ends early, "badcard": no usable card,
 *              "full": no space, "garbage": the photo is not a JPEG
 *
 * It aborts on a command that the driver must not send.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gphoto2/gphoto2-result.h>
#include "gphoto2-port-library.h"

#define MAX_PHOTOS 100

static struct { unsigned char *data; unsigned int size; char name[15]; } photo[MAX_PHOTOS];
static int photos, selected, mode, not_ready = 2, saving, polls, shots;
static const unsigned char *bulk;
static unsigned int bulk_left;
static int sequence[8], sequence_length, sequence_pos;

static int fault (const char *name)
{
	const char *f = getenv ("COACH_FAULT");
	return f && !strcmp (f, name);
}

static int visible (const struct dirent *d) { return d->d_name[0] != '.'; }

static void load_card (void)
{
	const char *dir = getenv ("COACH_CARD");
	char *names = getenv ("COACH_NAMES") ? strdup (getenv ("COACH_NAMES")) : NULL;
	struct dirent **e;
	int i, n;

	if (photos)
		return;
	assert (dir);
	n = scandir (dir, &e, visible, alphasort);
	assert (n > 0 && n < MAX_PHOTOS);
	for (i = 0; i < n; i++) {
		char *path, *name = names ? strsep (&names, ",") : e[i]->d_name;
		FILE *f;

		assert (asprintf (&path, "%s/%s", dir, e[i]->d_name) > 0);
		f = fopen (path, "rb");
		assert (f);
		fseek (f, 0, SEEK_END);
		photo[i].size = ftell (f);
		rewind (f);
		photo[i].data = malloc (photo[i].size + 1);
		assert (fread (photo[i].data, 1, photo[i].size, f) == photo[i].size);
		fclose (f);
		if (fault ("garbage"))
			photo[i].data[0] = 0;
		snprintf (photo[i].name, sizeof (photo[i].name), "%.14s", name ? name : "");
	}
	photos = n;
}

static void put16 (char *p, unsigned int v) { p[0] = v; p[1] = v >> 8; }

static int msg_write (GPPort *port, int request, int value, int index, char *b, int size)
{
	int op = value >> 8, arg = value & 0xff;

	assert (request == 1 && index == 0);
	fprintf (stderr, "FAKE > %02x %02x\n", op, arg);
	switch (op) {
	case 0x1f:
		assert (size == 0);
		if (arg == 0x50) {
			static const int s[] = { 0x40, 0x50, 0x50, 0x80, 0x80, 0x40 };

			assert (mode == 0x40 && ++shots == 1);
			memcpy (sequence, s, sizeof (s));
			sequence_length = 6;
			sequence_pos = 0;
			saving = 3;
			photo[photos] = photo[0];
			strcpy (photo[photos++].name, "NEW00001.JPG");
			arg = 0x40;
		} else {
			assert (arg == 0x30 || arg == 0x40);
		}
		mode = arg;
		break;
	case 0xae: assert (size == 2 && b[0] == 1 && b[1] == 0); break;
	case 0xb2:
		assert (size == 2);
		selected = (unsigned char)b[0] | (unsigned char)b[1] << 8;
		assert (selected >= 1 && selected <= photos);
		break;
	case 0x93:
		assert (size == 0 && selected && not_ready == 0);
		bulk = photo[selected - 1].data;
		bulk_left = photo[selected - 1].size;
		if (fault ("short"))
			bulk_left /= 2;
		break;
	case 0x02: assert (size == 0); bulk_left = 0; break;
	case 0xe1: assert (arg == 7); break;
	case 0x20: assert (arg == 0); break;
	default: abort ();
	}
	return size;
}

static int msg_read (GPPort *port, int request, int value, int index, char *b, int size)
{
	int op = value >> 8, i;

	assert (request == 1 && index == 0);
	memset (b, 0, size);
	switch (op) {
	case 0xd0:
		assert (size == 4);
		if (polls++ % 3 == 0)
			return 0;	/* like the camera during a mode change */
		b[1] = sequence_pos < sequence_length ? sequence[sequence_pos++] : mode;
		return 4;
	case 0xbf:
		assert (size == 2 && (value & 0xff) <= 1);
		if (not_ready)
			not_ready--;
		put16 (b, not_ready);
		return 2;
	case 0xb6:
		assert (size == 10);
		put16 (b, fault ("badcard") ? 3 : 0);
		put16 (b + 2, photos);
		put16 (b + 4, fault ("full") ? 0 : 9);
		return 10;
	case 0xb9:
		assert (size == 26 && selected);
		for (i = 0; i < 14; i++)
			b[2 + (i ^ 1)] = photo[selected - 1].name[i];
		put16 (b + 18, photo[selected - 1].size);
		put16 (b + 20, photo[selected - 1].size >> 16);
		return 26;
	case 0xee:
		assert (size == 4);
		put16 (b + 2, saving ? saving-- : 0);
		return 4;
	case 0xf8:
		assert (size == 10);
		return 10;
	default:
		abort ();
	}
}

static int bulk_read (GPPort *port, char *b, int size)
{
	int n = (unsigned int)size < bulk_left ? size : (int)bulk_left;

	assert (size == 0x1000);
	memcpy (b, bulk, n);
	bulk += n;
	bulk_left -= n;
	return n;
}

static int find_device (GPPort *port, int vendor, int product)
{
	if (vendor != 0x0461 || product != 0x0827)
		return GP_ERROR_IO_USB_FIND;
	port->settings.usb.config = 1;
	port->settings.usb.interface = 0;
	port->settings.usb.altsetting = 0;
	port->settings.usb.inep = 0x81;
	port->settings.usb.outep = 0x01;
	return GP_OK;
}

static int find_class (GPPort *port, int c, int s, int p) { return GP_ERROR_IO_USB_FIND; }
static int ok (GPPort *port) { return GP_OK; }
static int open_port (GPPort *port) { load_card (); return GP_OK; }

GPPortType gp_port_library_type (void) { return GP_PORT_USB; }

int gp_port_library_list (GPPortInfoList *list)
{
	GPPortInfo info;

	gp_port_info_new (&info);
	gp_port_info_set_type (info, GP_PORT_USB);
	gp_port_info_set_name (info, "Fake USB");
	gp_port_info_set_path (info, "usb:001,001");
	return gp_port_info_list_append (list, info) < 0 ? GP_ERROR : GP_OK;
}

GPPortOperations *gp_port_library_operations (void)
{
	GPPortOperations *ops = calloc (1, sizeof (*ops));

	ops->init = ops->exit = ops->close = ops->update = ok;
	ops->open = open_port;
	ops->read = bulk_read;
	ops->msg_write = msg_write;
	ops->msg_read = msg_read;
	ops->find_device = find_device;
	ops->find_device_by_class = find_class;
	return ops;
}
