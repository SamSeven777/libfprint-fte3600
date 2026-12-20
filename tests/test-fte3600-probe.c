/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Test CLI reporting against runtime outcomes; no hardware I/O. */
/* Bind the embedded CLI directly to these mocks. Linker --wrap can be
 * bypassed when LTO resolves calls inside the production runtime archive. */
#define fte3600_linux_runtime_open probe_runtime_open
#define fte3600_linux_runtime_get_status probe_runtime_get_status
#define fte3600_linux_runtime_close probe_runtime_close
#define FTE3600_TOOL_EMBEDDED
#define FTE3600_TOOL_PROBE_ONLY
#include "../tools/fte3600-tool.c"

static enum { READY, FIRMWARE, UNCONFIRMED, CLOSE_ERROR, STATUS_ERROR, CALIBRATION_TRACE } outcome;
static unsigned opened, closed;

enum fte3600_linux_runtime_error
probe_runtime_open (const struct fte3600_linux_runtime_config *c,
                                 GCancellable *cancel,
                                 struct fte3600_linux_runtime **out,
                                 struct fte3600_linux_runtime_diagnostic *d)
{
  (void) cancel;
  g_assert_cmpstr (c->spidev_path, ==, "/dev/spidev2.0");
  ++opened;
  if (outcome == CALIBRATION_TRACE)
    {
      d->modern_startup_ran = 1;
      d->modern_startup.image.trace_count = 1;
      d->modern_startup.image.trace[0] = (struct fte3600_ft93xx_image_trace_entry) {
        .fifo = { .words = 8000, .minimum = 0, .maximum = 0x03ff, .or_mask = 0x03ff,
                  .words_with_bits_10_11 = 0, .words_with_bits_0_1 = 7999 },
        .search = 1, .step = 2, .dac = 124, .median_bin = 812,
        .mode_reply = 0x58, .readiness_reply = 0x0020,
      };
      d->device_error = FTE3600_DEVICE_CALIBRATION_ERROR;
      return d->code = FTE3600_RUNTIME_SESSION;
    }
  if (outcome == FIRMWARE || outcome == UNCONFIRMED)
    {
      d->has_session_status = 1;
      d->model = FTE3600_MODEL_FT9361;
      d->code = FTE3600_RUNTIME_SESSION;
      d->device_error = FTE3600_DEVICE_UNSUPPORTED;
      if (outcome == FIRMWARE)
        {
          d->code = FTE3600_RUNTIME_FIRMWARE;
          d->device_error = FTE3600_DEVICE_MISSING_FIRMWARE;
          strcpy (d->firmware_file, "ft9361.bin");
        }
      else
        d->component_error = FTE3600_FACTORY_INTEGRATION_UNCONFIRMED_IDENTITY;
      return d->code;
    }
  *out = (struct fte3600_linux_runtime *) &opened;
  return FTE3600_RUNTIME_OK;
}

enum fte3600_linux_runtime_error
probe_runtime_get_status (const struct fte3600_linux_runtime *r,
                                       struct fte3600_device_status *s)
{
  g_assert_nonnull (r);
  if (outcome == STATUS_ERROR)
    return FTE3600_RUNTIME_SESSION;
  s->model = FTE3600_MODEL_FW9369;
  s->raw_id = 0x9362;
  s->chip_id = 0x9369;
  s->startup_complete = s->calibration_complete = 1;
  return FTE3600_RUNTIME_OK;
}

enum fte3600_linux_runtime_error
probe_runtime_close (struct fte3600_linux_runtime *r,
                                  struct fte3600_linux_runtime_diagnostic *d)
{
  g_assert_nonnull (r);
  ++closed;
  d->code = outcome == CLOSE_ERROR ? FTE3600_RUNTIME_IO : FTE3600_RUNTIME_OK;
  return d->code;
}

static void
run_probe (void)
{
  char program[] = "fte3600-probe", path[] = "/dev/spidev2.0";
  char *args[] = {program, path, NULL};
  int result = probe_main (2, args);
  g_assert_cmpint (result, ==, outcome == READY ? 0 : 1);
  g_assert_cmpuint (opened, ==, 1);
  g_assert_cmpuint (closed, ==, outcome == FIRMWARE || outcome == UNCONFIRMED ||
                    outcome == CALIBRATION_TRACE ? 0 : 1);
}

static void
reporting (gconstpointer data)
{
  outcome = GPOINTER_TO_UINT (data);
  if (g_test_subprocess ())
    {
      if (outcome == CALIBRATION_TRACE)
        g_setenv ("FTE3600_CALIBRATION_TRACE", "1", TRUE);
      run_probe ();
      return;
    }
  const char *patterns[] = {
    "*Driver profile: FW9369*Raw ID: 0x9362*Chip ID: 0x9369*Startup: OK*",
    "*Startup: FAILED*Driver profile: FT9361*Firmware file: ft9361.bin*",
    "*Startup: FAILED*Identity unconfirmed*",
    "*Startup: OK*Cleanup: FAILED*",
    "*Running driver startup*",
    "*Startup: FAILED*readiness_reply,fifo_words,fifo_min,fifo_max,fifo_or,"
    "fifo_words_bits_10_11,fifo_words_bits_0_1*1,2,124,812,0x58,0x0020,8000,0x0000,0x03ff,0x03ff,0,7999*"
  };
  g_test_trap_subprocess (NULL, 0, 0);
  g_test_trap_assert_passed ();
  g_test_trap_assert_stdout (patterns[outcome]);
  if (outcome == FIRMWARE || outcome == UNCONFIRMED || outcome == STATUS_ERROR)
    g_test_trap_assert_stdout_unmatched ("*Startup: OK*");
}

static void
arguments (void)
{
  char program[] = "fte3600-probe", option[] = "--help", path[] = "spi-FTE3600:01";
  char *help[] = {program, option, NULL};
  char *bad[] = {program, path, NULL};
  g_assert_cmpint (probe_main (2, help), ==, 0);
  g_assert_cmpint (probe_main (2, bad), ==, 2);
  g_assert_cmpuint (opened, ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/probe/ready", GUINT_TO_POINTER (READY), reporting);
  g_test_add_data_func ("/probe/firmware", GUINT_TO_POINTER (FIRMWARE), reporting);
  g_test_add_data_func ("/probe/unconfirmed", GUINT_TO_POINTER (UNCONFIRMED), reporting);
  g_test_add_data_func ("/probe/close-error", GUINT_TO_POINTER (CLOSE_ERROR), reporting);
  g_test_add_data_func ("/probe/status-error", GUINT_TO_POINTER (STATUS_ERROR), reporting);
  g_test_add_data_func ("/probe/calibration-trace", GUINT_TO_POINTER (CALIBRATION_TRACE), reporting);
  g_test_add_func ("/probe/arguments", arguments);
  return g_test_run ();
}
