/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* One production executable; tests exercise each command independently. */
#ifndef FTE3600_TOOL_PROBE_ONLY
/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include <fprint.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Public libfprint API only. Opening performs the driver's normal startup;
 * this program never requests acquisition, enrollment or print storage. */
struct timing { double wall_ms, cpu_ms; };
static double milliseconds(clockid_t clock)
{
    struct timespec value;
    if (clock_gettime(clock,&value)) { perror("clock_gettime"); exit(2); }
    return (double)value.tv_sec*1000.0+(double)value.tv_nsec/1000000.0;
}
static struct timing now(void)
{
    return (struct timing){milliseconds(CLOCK_MONOTONIC),milliseconds(CLOCK_PROCESS_CPUTIME_ID)};
}
static void json_string(const char *value)
{
    if (!value) { fputs("null",stdout); return; }
    putchar('"');
    for (const unsigned char *p=(const unsigned char *)value;*p;++p) {
        if (*p=='"' || *p=='\\') { putchar('\\');putchar(*p); }
        else if (*p<32) printf("\\u%04x",(unsigned)*p);
        else putchar(*p);
    }
    putchar('"');
}
static void report(unsigned cycle,const char *operation,gboolean ok,
                   struct timing start,struct timing stop,const GError *error)
{
    printf("{\"cycle\":%u,\"operation\":",cycle);json_string(operation);
    printf(",\"ok\":%s,\"wall_ms\":%.3f,\"cpu_ms\":%.3f,\"error_domain\":",
           ok?"true":"false",stop.wall_ms-start.wall_ms,stop.cpu_ms-start.cpu_ms);
    json_string(error?g_quark_to_string(error->domain):NULL);
    printf(",\"error_code\":%d,\"error_message\":",error?error->code:0);
    json_string(error?error->message:NULL);puts("}");fflush(stdout);
}
static int bounded_number(const char *text,unsigned maximum,unsigned *value)
{
    char *end=NULL;errno=0;unsigned long parsed=strtoul(text,&end,10);
    if (errno || !text[0] || text[0]<'0' || text[0]>'9' || *end || parsed<1 || parsed>maximum) return 0;
    *value=(unsigned)parsed;return 1;
}
struct cancellation { GCancellable *token;guint source;gboolean fired; };
static gboolean cancel_open(gpointer data)
{
    struct cancellation *cancel=data;
    cancel->source=0;cancel->fired=TRUE;g_cancellable_cancel(cancel->token);
    return G_SOURCE_REMOVE;
}
static int cancelled_open_case(FpDevice *device,unsigned delay)
{
    GError *error=NULL;struct cancellation cancel={g_cancellable_new(),0,FALSE};
    struct timing start=now();
    cancel.source=g_timeout_add(delay,cancel_open,&cancel);
    gboolean opened=fp_device_open_sync(device,cancel.token,&error);
    struct timing stop=now();
    /* A successful or failed open may beat the timer. Never leave a callback
     * pointing to this stack frame or carrying over into the normal cycles. */
    if (cancel.source) g_source_remove(cancel.source);
    report(0,"cancel_open",opened,start,stop,error);
    gboolean still_open=fp_device_is_open(device);
    gboolean passed=cancel.fired && !opened && !still_open &&
        g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);
    printf("{\"operation\":\"cancel_open_check\",\"ok\":%s,\"delay_ms\":%u,\"timer_fired\":%s,\"device_open\":%s,\"reason\":",
           passed?"true":"false",delay,cancel.fired?"true":"false",still_open?"true":"false");
    json_string(passed?NULL:opened?"open_won_cancellation_race":"expected_cancellation_not_observed");
    puts("}");fflush(stdout);g_clear_error(&error);g_object_unref(cancel.token);
    if (still_open) {
        start=now();gboolean closed=fp_device_close_sync(device,NULL,&error);stop=now();
        report(0,"cancel_open_cleanup_close",closed,start,stop,error);g_clear_error(&error);
        if (!closed) return 1;
    }
    return passed?0:1;
}
static int bench_main(int argc,char **argv)
{
    unsigned cycles=3,cancel_delay=0;int supplied_cycles=0;
    for (int i=1;i<argc;++i) {
        if (g_str_has_prefix(argv[i],"--cancel-open-ms=")) {
            if (cancel_delay || !bounded_number(argv[i]+17,1000,&cancel_delay)) {
                fputs("--cancel-open-ms must be supplied once with an integer from 1 to 1000\n",stderr);return 2;
            }
        } else {
            if (supplied_cycles || !bounded_number(argv[i],20,&cycles)) {
                fputs("Usage: fte3600-tool bench [cycles: 1..20; default 3] [--cancel-open-ms=1..1000]\n",stderr);return 2;
            }
            supplied_cycles=1;
        }
    }
    /* Restrict discovery before constructing the context, then also require
     * one exact driver match rather than choosing among multiple sensors. */
    if (!g_setenv("FP_DRIVERS_ALLOWLIST","fte3600",TRUE)) return 2;
    struct timing start=now();FpContext *context=fp_context_new();
    if (!context) { fputs("Cannot create libfprint context\n",stderr);return 2; }
    GPtrArray *devices=fp_context_get_devices(context);FpDevice *device=NULL;unsigned matches=0;
    for (guint i=0;i<devices->len;++i) {
        FpDevice *candidate=g_ptr_array_index(devices,i);
        if (!g_strcmp0(fp_device_get_driver(candidate),"fte3600")) { device=candidate;++matches; }
    }
    struct timing stop=now();
    printf("{\"operation\":\"discover\",\"driver\":\"fte3600\",\"matches\":%u,\"wall_ms\":%.3f,\"cpu_ms\":%.3f}\n",
           matches,stop.wall_ms-start.wall_ms,stop.cpu_ms-start.cpu_ms);fflush(stdout);
    if (matches!=1) { g_object_unref(context);return 2; }
    if (cancel_delay && cancelled_open_case(device,cancel_delay)) { g_object_unref(context);return 1; }
    int result=0;
    for (unsigned cycle=1;cycle<=cycles;++cycle) {
        GError *error=NULL;start=now();
        gboolean ok=fp_device_open_sync(device,NULL,&error);stop=now();
        report(cycle,"open",ok,start,stop,error);g_clear_error(&error);
        if (!ok) { result=1;break; }
        start=now();ok=fp_device_close_sync(device,NULL,&error);stop=now();
        report(cycle,"close",ok,start,stop,error);g_clear_error(&error);
        if (!ok) { result=1;break; }
    }
    g_object_unref(context);return result;
}

#endif
#ifndef FTE3600_TOOL_BENCH_ONLY
/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fte3600_linux_runtime.h"
#include <stdio.h>
#include <string.h>

static const char *
model_name (enum fte3600_factory_model model)
{
  switch (model)
    {
    case FTE3600_MODEL_FT9338: return "FT9338";
    case FTE3600_MODEL_FT9348: return "FT9348";
    case FTE3600_MODEL_FT9361: return "FT9361";
    case FTE3600_MODEL_FT9365: return "FT9365";
    case FTE3600_MODEL_FT9368: return "FT9368";
    case FTE3600_MODEL_FT9536: return "FT9536";
    case FTE3600_MODEL_FW9369: return "FW9369";
    case FTE3600_MODEL_FT9769: return "FT9769";
    case FTE3600_MODEL_UNKNOWN: return "unknown";
    default: return "unknown";
    }
}

static void
identity (enum fte3600_factory_model model, unsigned raw, unsigned chip)
{
  printf ("Driver profile: %s\nRaw ID: 0x%04x\nChip ID: 0x%04x\n",
          model_name (model), raw, chip);
}

static void
print_readiness_retries (const struct fte3600_ft93xx_startup_diagnostics *startup)
{
  if (startup->oem_image_profile)
    printf ("FTE6600 OEM image mode: %u, calibrated median: %u\n",
            (unsigned) startup->oem_image_profile - 1, (unsigned) startup->image.oem_median);
  if (startup->fdt.extra_readiness_polls || startup->image.capture_retries)
    printf ("Extra readiness work: finger-detection-polls=%u image-retries=%u\n",
            startup->fdt.extra_readiness_polls, startup->image.capture_retries);
}

static void
diagnostic (const struct fte3600_linux_runtime_diagnostic *d)
{
  printf ("Runtime: %s\nDevice: %s\nSystem errno: %d\n",
          fte3600_linux_runtime_error_string (d->code),
          fte3600_device_error_string (d->device_error), d->system_error);
  if (d->has_session_status)
    {
      identity (d->model, d->raw_id, d->chip_id);
      printf ("Component error: %u\n", d->component_error);
      if (d->component_error == FTE3600_FACTORY_INTEGRATION_UNCONFIRMED_IDENTITY)
        puts ("Identity unconfirmed; the profile above is not a confirmed chip identification.");
    }
  if (d->modern_startup_ran)
    {
      const struct fte3600_ft93xx_startup_diagnostics *s = &d->modern_startup;
      const struct fte3600_ft93xx_diagnostics *t = &s->transport;
      printf ("Calibration: status=%u complete=%u\n"
              "Finger detection: baseline-valid=%u search-failures=%u readiness-timeouts=%u\n"
              "Image calibration: captures=%u search-failures=%u mode-timeouts=%u readiness-timeouts=%u\n"
              "Calibration transport: exhausted=%u unacknowledged idle=%u mode=%u ready=%u voltage=%u spi-mode=%u\n",
              d->modern_startup_status, s->completed,
              s->fdt.baseline_valid, s->fdt.search_failures, s->fdt.readiness_timeouts,
              s->image.captures, s->image.search_failures, s->image.mode_timeouts, s->image.readiness_timeouts,
              t->exhausted_transactions, t->idle_unacknowledged, t->mode_unacknowledged,
              t->ready_unacknowledged, t->voltage_unacknowledged, t->spi_mode_unacknowledged);
      if (s->fdt.readiness_timeouts)
        printf ("Last finger-detection timeout: DAC=%u subtract-baseline=%u threshold-mode=%u"
                " status=0x%04x status-or=0x%04x\n",
                (unsigned) s->fdt.timeout_dac, (unsigned) s->fdt.timeout_subtract_baseline,
                (unsigned) s->fdt.timeout_threshold_mode, (unsigned) s->fdt.timeout_status,
                (unsigned) s->fdt.timeout_status_or);
      if (s->image.mode_timeouts)
        printf ("First image-mode timeout: last reply=0x%02x expected=0x%02x\n",
                (unsigned) s->image.first_mode_timeout_reply, s->oem_image_profile ? 0x54u : 0x58u);
      if (s->image.readiness_timeouts)
        printf ("First image-readiness timeout: last reply=0x%04x expected bit=0x0020\n",
                (unsigned) s->image.first_readiness_timeout_reply);
      if (s->image.low10_format_mismatch)
        puts ("Low-10-bit trial received a pixel word with bit 10 or 11 set.");
      print_readiness_retries (s);
    }
  if (d->firmware_file[0])
    printf ("Firmware file: %s\n", d->firmware_file);
  printf ("SPI mode: ACPI=%u last=%u CS-control=%u CS-retry=%u\n",
          d->acpi_mode, d->last_configured_mode, d->cs_control, d->cs_retry_attempted);
}

static void
print_calibration_trace (const struct fte3600_ft93xx_image_diagnostics *image)
{
  printf ("Image calibration search trace (%u steps, target median bin 868)\n",
          (unsigned) image->trace_count);
  puts ("search,step,dac,median_bin,mode_reply,readiness_reply,"
        "fifo_words,fifo_min,fifo_max,fifo_or,fifo_words_bits_10_11,fifo_words_bits_0_1");
  for (unsigned i = 0; i < image->trace_count; i++)
    {
      const struct fte3600_ft93xx_image_trace_entry *entry = &image->trace[i];
      printf ("%u,%u,%u,%u,0x%02x,0x%04x,%u,0x%04x,0x%04x,0x%04x,%u,%u\n", (unsigned) entry->search,
              (unsigned) entry->step, (unsigned) entry->dac,
              (unsigned) entry->median_bin, (unsigned) entry->mode_reply,
              (unsigned) entry->readiness_reply, (unsigned) entry->fifo.words,
              (unsigned) entry->fifo.minimum, (unsigned) entry->fifo.maximum,
              (unsigned) entry->fifo.or_mask, (unsigned) entry->fifo.words_with_bits_10_11,
              (unsigned) entry->fifo.words_with_bits_0_1);
    }
}

static int
probe_main (int argc, char **argv)
{
  struct fte3600_linux_runtime_config config = {0};
  struct fte3600_linux_runtime_diagnostic d = {0};
  struct fte3600_linux_runtime *runtime = NULL;
  struct fte3600_device_status status = {0};
  enum fte3600_linux_runtime_error rc, closed;

  if (argc == 2 && (!strcmp (argv[1], "--help") || !strcmp (argv[1], "-h")))
    {
      puts ("Usage: fte3600-tool probe /dev/spidevB.C [firmware-directory]\n"
            "Uses the production driver's identification and full startup sequence.\n"
            "Requires root and the ABI 2 ACPI bridge. Stop other sensor clients first.\n"
            "Keep the sensor untouched: startup may upload firmware and calibrate.\n"
            "Set FTE3600_CALIBRATION_TRACE=1 for image search statistics.\n"
            "Set FTE3600_LEBOOK_LOW10=1 only for the LeBook II calibration trial.\n"
            "Does not request enrollment, verification or save fingerprint images.");
      return 0;
    }
  if (argc < 2 || argc > 3 ||
      !g_regex_match_simple ("^/dev/spidev[0-9]+\\.[0-9]+$", argv[1], 0, 0))
    {
      fputs ("Usage: fte3600-tool probe /dev/spidevB.C [firmware-directory]\n", stderr);
      return 2;
    }
  config.spidev_path = argv[1];
  config.firmware_dir = argc == 3 ? argv[2] : NULL;
  config.fte6600_oem_image = g_strcmp0 (g_getenv ("FTE6600_OEM_IMAGE"), "1") == 0;
  config.fte6600_oem_fdt = config.fte6600_oem_image || g_strcmp0 (g_getenv ("FTE6600_OEM_FDT"), "1") == 0;
  config.probe_ft9769_low10 = g_strcmp0 (g_getenv ("FTE3600_LEBOOK_LOW10"), "1") == 0;
  gboolean trace = g_strcmp0 (g_getenv ("FTE3600_CALIBRATION_TRACE"), "1") == 0;
  printf ("SPI device: %s\nFirmware directory: %s\n",
          config.spidev_path, config.firmware_dir ? config.firmware_dir : FTE3600_FIRMWARE_DIR);
  puts ("Running driver startup; keep the sensor untouched.");
  if (config.fte6600_oem_fdt)
    puts ("Experimental FTE6600 calibration: OEM-derived finger detection for chip 0x9391.");
  if (config.fte6600_oem_image)
    puts ("Experimental FTE6600 calibration: OEM-derived full-frame image search for OTP image mode 0.");
  if (config.probe_ft9769_low10)
    puts ("Experimental LeBook II calibration: decode right-aligned 10-bit FT9769 samples.");
  fflush (stdout);
  rc = fte3600_linux_runtime_open (&config, NULL, &runtime, &d);
  if (rc)
    {
      puts ("Startup: FAILED (this alone does not establish that the chip is unsupported)");
      diagnostic (&d);
      if (trace && d.modern_startup_ran)
        print_calibration_trace (&d.modern_startup.image);
      return 1;
    }
  rc = fte3600_linux_runtime_get_status (runtime, &status);
  if (!rc)
    {
      identity (status.model, status.raw_id, status.chip_id);
      printf ("Geometry: %ux%u (+%u rows)\nStartup complete: %u\nCalibration complete: %u\n",
              status.width, status.height, status.extra_rows,
              status.startup_complete, status.calibration_complete);
      puts ("Startup: OK (enrollment and verification have not been tested)");
      if (status.modern_startup_ran)
        print_readiness_retries (&status.modern_startup);
      if (trace && status.modern_startup_ran)
        print_calibration_trace (&status.modern_startup.image);
    }
  else
    fprintf (stderr, "Status: %s\n", fte3600_linux_runtime_error_string (rc));
  closed = fte3600_linux_runtime_close (runtime, &d);
  if (closed)
    {
      puts ("Cleanup: FAILED");
      diagnostic (&d);
    }
  return rc || closed ? 1 : 0;
}

#endif
#ifndef FTE3600_TOOL_EMBEDDED
int
main (int argc, char **argv)
{
  if (argc > 1 && !strcmp (argv[1], "probe"))
    return probe_main (argc - 1, argv + 1);
  if (argc > 1 && !strcmp (argv[1], "bench"))
    return bench_main (argc - 1, argv + 1);
  if (argc == 1 || (argc == 2 && (!strcmp (argv[1], "--help") || !strcmp (argv[1], "-h"))))
    {
      puts ("Usage: fte3600-tool probe /dev/spidevB.C [firmware-directory]\n"
            "       fte3600-tool bench [cycles] [--cancel-open-ms=1..1000]");
      return 0;
    }
  fputs ("Unknown command. See --help.\n", stderr);
  return 2;
}
#endif
