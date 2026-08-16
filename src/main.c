/* SPDX-License-Identifier: BSD-3-Clause */

/*
 * Writes "Hello World!" to a bdev, reads it back, and exits. Adapted from
 * SPDK's own examples/bdev/hello_world/hello_bdev.c - see that file for the
 * canonical upstream version and more commentary on the bdev API.
 *
 * The bdev itself isn't defined here - it comes from whatever JSON config
 * is passed via -c at startup (spdk_app_start's built-in support), so the
 * same binary works against a file-backed AIO bdev for local testing or a
 * real NVMe bdev, just by pointing -c at a different config. See README.md.
 */

#include "spdk/stdinc.h"
#include "spdk/thread.h"
#include "spdk/bdev.h"
#include "spdk/env.h"
#include "spdk/event.h"
#include "spdk/log.h"
#include "spdk/string.h"
#include "spdk/bdev_zone.h"

static char *g_bdev_name = "aio0";

struct app_context_t {
	struct spdk_bdev *bdev;
	struct spdk_bdev_desc *bdev_desc;
	struct spdk_io_channel *bdev_io_channel;
	char *buff;
	uint32_t buff_size;
	char *bdev_name;
	struct spdk_bdev_io_wait_entry bdev_io_wait;
};

static void
app_usage(void)
{
	printf(" -b <bdev>                 name of the bdev to use\n");
}

static int
app_parse_arg(int ch, char *arg)
{
	switch (ch) {
	case 'b':
		g_bdev_name = arg;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static void
read_complete(struct spdk_bdev_io *bdev_io, bool success, void *cb_arg)
{
	struct app_context_t *ctx = cb_arg;

	if (success) {
		SPDK_NOTICELOG("Read string from bdev : %s\n", ctx->buff);
	} else {
		SPDK_ERRLOG("bdev io read error\n");
	}

	spdk_bdev_free_io(bdev_io);
	spdk_put_io_channel(ctx->bdev_io_channel);
	spdk_bdev_close(ctx->bdev_desc);
	SPDK_NOTICELOG("Stopping app\n");
	spdk_app_stop(success ? 0 : -1);
}

static void
app_read(void *arg)
{
	struct app_context_t *ctx = arg;
	int rc;

	SPDK_NOTICELOG("Reading io\n");
	rc = spdk_bdev_read(ctx->bdev_desc, ctx->bdev_io_channel,
			    ctx->buff, 0, ctx->buff_size, read_complete, ctx);

	if (rc == -ENOMEM) {
		SPDK_NOTICELOG("Queueing io\n");
		ctx->bdev_io_wait.bdev = ctx->bdev;
		ctx->bdev_io_wait.cb_fn = app_read;
		ctx->bdev_io_wait.cb_arg = ctx;
		spdk_bdev_queue_io_wait(ctx->bdev, ctx->bdev_io_channel, &ctx->bdev_io_wait);
	} else if (rc) {
		SPDK_ERRLOG("%s error while reading from bdev: %d\n", spdk_strerror(-rc), rc);
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
	}
}

static void
write_complete(struct spdk_bdev_io *bdev_io, bool success, void *cb_arg)
{
	struct app_context_t *ctx = cb_arg;

	spdk_bdev_free_io(bdev_io);

	if (success) {
		SPDK_NOTICELOG("bdev io write completed successfully\n");
	} else {
		SPDK_ERRLOG("bdev io write error: %d\n", EIO);
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
		return;
	}

	/* Zero the buffer so we can tell a real read happened, not a stale buffer */
	memset(ctx->buff, 0, ctx->buff_size);

	app_read(ctx);
}

static void
app_write(void *arg)
{
	struct app_context_t *ctx = arg;
	int rc;

	SPDK_NOTICELOG("Writing to the bdev\n");
	rc = spdk_bdev_write(ctx->bdev_desc, ctx->bdev_io_channel,
			     ctx->buff, 0, ctx->buff_size, write_complete, ctx);

	if (rc == -ENOMEM) {
		SPDK_NOTICELOG("Queueing io\n");
		ctx->bdev_io_wait.bdev = ctx->bdev;
		ctx->bdev_io_wait.cb_fn = app_write;
		ctx->bdev_io_wait.cb_arg = ctx;
		spdk_bdev_queue_io_wait(ctx->bdev, ctx->bdev_io_channel, &ctx->bdev_io_wait);
	} else if (rc) {
		SPDK_ERRLOG("%s error while writing to bdev: %d\n", spdk_strerror(-rc), rc);
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
	}
}

static void
app_bdev_event_cb(enum spdk_bdev_event_type type, struct spdk_bdev *bdev, void *event_ctx)
{
	SPDK_NOTICELOG("Unsupported bdev event: type %d\n", type);
}

static void
reset_zone_complete(struct spdk_bdev_io *bdev_io, bool success, void *cb_arg)
{
	struct app_context_t *ctx = cb_arg;

	spdk_bdev_free_io(bdev_io);

	if (!success) {
		SPDK_ERRLOG("bdev io reset zone error: %d\n", EIO);
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
		return;
	}

	app_write(ctx);
}

static void
app_reset_zone(void *arg)
{
	struct app_context_t *ctx = arg;
	int rc;

	rc = spdk_bdev_zone_management(ctx->bdev_desc, ctx->bdev_io_channel,
				       0, SPDK_BDEV_ZONE_RESET, reset_zone_complete, ctx);

	if (rc == -ENOMEM) {
		SPDK_NOTICELOG("Queueing io\n");
		ctx->bdev_io_wait.bdev = ctx->bdev;
		ctx->bdev_io_wait.cb_fn = app_reset_zone;
		ctx->bdev_io_wait.cb_arg = ctx;
		spdk_bdev_queue_io_wait(ctx->bdev, ctx->bdev_io_channel, &ctx->bdev_io_wait);
	} else if (rc) {
		SPDK_ERRLOG("%s error while resetting zone: %d\n", spdk_strerror(-rc), rc);
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
	}
}

static void
app_started(void *arg1)
{
	struct app_context_t *ctx = arg1;
	uint32_t buf_align;
	int rc;

	ctx->bdev = NULL;
	ctx->bdev_desc = NULL;

	SPDK_NOTICELOG("Successfully started the application\n");

	SPDK_NOTICELOG("Opening the bdev %s\n", ctx->bdev_name);
	rc = spdk_bdev_open_ext(ctx->bdev_name, true, app_bdev_event_cb, NULL, &ctx->bdev_desc);
	if (rc) {
		SPDK_ERRLOG("Could not open bdev: %s\n", ctx->bdev_name);
		spdk_app_stop(-1);
		return;
	}

	ctx->bdev = spdk_bdev_desc_get_bdev(ctx->bdev_desc);

	SPDK_NOTICELOG("Opening io channel\n");
	ctx->bdev_io_channel = spdk_bdev_get_io_channel(ctx->bdev_desc);
	if (ctx->bdev_io_channel == NULL) {
		SPDK_ERRLOG("Could not create bdev I/O channel!!\n");
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
		return;
	}

	ctx->buff_size = spdk_bdev_get_block_size(ctx->bdev) *
			 spdk_bdev_get_write_unit_size(ctx->bdev);
	buf_align = spdk_bdev_get_buf_align(ctx->bdev);
	ctx->buff = spdk_dma_zmalloc(ctx->buff_size, buf_align, NULL);
	if (!ctx->buff) {
		SPDK_ERRLOG("Failed to allocate buffer\n");
		spdk_put_io_channel(ctx->bdev_io_channel);
		spdk_bdev_close(ctx->bdev_desc);
		spdk_app_stop(-1);
		return;
	}
	snprintf(ctx->buff, ctx->buff_size, "%s", "Hello World!\n");

	if (spdk_bdev_is_zoned(ctx->bdev)) {
		app_reset_zone(ctx);
		return;
	}

	app_write(ctx);
}

int
main(int argc, char **argv)
{
	struct spdk_app_opts opts = {};
	struct app_context_t ctx = {};
	int rc;

	spdk_app_opts_init(&opts, sizeof(opts));
	opts.name = "spdk-app-example";

	rc = spdk_app_parse_args(argc, argv, &opts, "b:", NULL, app_parse_arg, app_usage);
	if (rc != SPDK_APP_PARSE_ARGS_SUCCESS) {
		exit(rc);
	}
	ctx.bdev_name = g_bdev_name;

	rc = spdk_app_start(&opts, app_started, &ctx);
	if (rc) {
		SPDK_ERRLOG("ERROR starting application\n");
	}

	spdk_dma_free(ctx.buff);
	spdk_app_fini();

	return rc;
}
