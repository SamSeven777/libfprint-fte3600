/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#include "fte3600_linux_runtime.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/spi/spidev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct fte3600_linux_runtime
{
  struct fte3600_linux_board    *board;
  struct fte3600_device_session *session;
  struct fte3600_device_config   device;
  uint8_t                       *firmware[2];
  char                          *firmware_dir;
  GCancellable                  *cancellable;
  gint64                         deadline;
  int                            timed_out;
  int                            needs_reopen;
  int                            ft9365_release_pending;
  int                            cs_retried;
  int                            fte6600_settle_touch;
  unsigned                       recoveries;
};
static enum fte3600_linux_runtime_error
result (struct fte3600_linux_runtime_diagnostic *d,
        enum fte3600_linux_runtime_error code, int system, enum fte3600_device_error device)
{
  if(d)
    {
      d->code = code;
      d->system_error = system;
      d->device_error = device;
    }
  return code;
}
static void
diagnostic_clear (struct fte3600_linux_runtime_diagnostic *d)
{
  if(d)
    memset (d, 0, sizeof (*d));
}
static int
path_join (char out[PATH_MAX], const char *a, const char *b)
{
  int n = snprintf (out, PATH_MAX, "%s/%s", a, b);

  if(n < 0 || n >= PATH_MAX)
    {
      errno = ENAMETOOLONG;
      return -1;
    }
  return 0;
}
static int
numbered (const char *p, const char *prefix, int dot)
{
  size_t n = strlen (prefix);
  int seen = 0, digits = 0;

  if(strncmp (p, prefix, n) || strlen (p) >= 64)
    return 0;
  for(p += n; *p; ++p)
    {
      if(*p >= '0' && *p <= '9')
        {
          ++digits;
          continue;
        }
      if(*p == '.' && dot && !seen && digits)
        {
          seen = 1;
          digits = 0;
          continue;
        }
      return 0;
    }
  return digits && seen == dot;
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_discover (
  const struct fte3600_linux_runtime_config *c, struct fte3600_linux_runtime_pair *out,
  struct fte3600_linux_runtime_diagnostic *d)
{
  char sys[PATH_MAX], dev[PATH_MAX], path[PATH_MAX], expected[PATH_MAX];
  const char *name;

  DIR *gp = NULL, *up = NULL;
  struct dirent *g, *u;
  struct fte3600_linux_runtime_pair found = {0};
  int matches = 0, saved = ENODEV;
  diagnostic_clear (d);
  if(!c || !out || !c->spidev_path || c->spidev_path[0] != '/')
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  name = strrchr (c->spidev_path, '/');
  ++name;
  if(!numbered (name, "spidev", 1))
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if(!realpath (c->sys_root ? c->sys_root : "/sys", sys) ||
     !realpath (c->dev_root ? c->dev_root : "/dev", dev) || path_join (expected, dev, name))
    goto failed;
  if(strcmp (expected, c->spidev_path))
    {
      errno = EINVAL;
      goto failed;
    }
  if(path_join (path, sys, "bus/gpio/devices") || !(gp = opendir (path)))
    goto failed;
  if(path_join (path, sys, "class/uio") || !(up = opendir (path)))
    goto failed;
  while((g = readdir (gp)))
    {
      if(!numbered (g->d_name, "gpiochip", 0))
        continue;
      rewinddir (up);
      while((u = readdir (up)))
        {
          struct fte3600_linux_board_info info;
          struct fte3600_linux_board_config board = {.sys_root = sys, .dev_root = dev, .spi = name,
                                                     .gpio = g->d_name, .uio = u->d_name, .transfer_capacity = 65535};
          if(!numbered (u->d_name, "uio", 0))
            continue;
          if(fte3600_linux_board_validate (&board, &info))
            continue;
          if(++matches > 1)
            {
              errno = EEXIST;
              goto failed;
            }
          strcpy (found.spi, name);
          strcpy (found.gpio, g->d_name);
          strcpy (found.uio, u->d_name);
          found.board = info;
        }
    }
  if(!matches)
    {
      errno = ENODEV;
      goto failed;
    }
  if(closedir (gp))
    {
      gp = NULL;
      goto failed;
    }
  gp = NULL;
  if(closedir (up))
    {
      up = NULL;
      goto failed;
    }
  up = NULL;
  *out = found;
  return FTE3600_RUNTIME_OK;
failed:
  saved = errno ? errno : saved;
  if(gp)
    closedir (gp);
  if(up)
    closedir (up);
  return result (d, FTE3600_RUNTIME_PAIRING, saved, FTE3600_DEVICE_OK);
}
static int
cancelled (void *context)
{
  struct fte3600_linux_runtime *r = context;

  if(r->cancellable && g_cancellable_is_cancelled (r->cancellable))
    return 1;
  if(r->deadline && g_get_monotonic_time () >= r->deadline)
    {
      r->timed_out = 1;
      return 1;
    }
  return 0;
}
static void
begin (struct fte3600_linux_runtime *r, GCancellable *cancel, uint32_t timeout)
{
  r->cancellable = cancel ? g_object_ref (cancel) : NULL;
  r->timed_out = 0;
  r->recoveries = 0;
  r->deadline = timeout ? g_get_monotonic_time () + (gint64) timeout * 1000 : 0;
}
static void
end (struct fte3600_linux_runtime *r)
{
  g_clear_object (&r->cancellable);
  r->deadline = 0;
}
static void
diagnostic_context (struct fte3600_linux_runtime            *r,
                    struct fte3600_linux_runtime_diagnostic *d)
{
  struct fte3600_device_status s;
  struct fte3600_linux_board_info info;

  if(!d)
    return;
  if(r->session && !fte3600_device_get_status (r->session, &s))
    {
      d->has_session_status = 1;
      d->component_error = s.component_error;
      d->model = s.model;
      d->raw_id = s.raw_id;
      d->chip_id = s.chip_id;
      d->modern_startup_ran = s.modern_startup_ran;
      if (s.modern_startup_ran)
        {
          d->modern_startup = s.modern_startup;
          d->modern_startup_status = s.modern_startup_status;
        }
    }
  if(r->board && !fte3600_linux_board_get_info (r->board, &info))
    {
      d->acpi_mode = info.acpi_mode;
      d->cs_control = info.cs_control;
      (void) fte3600_linux_board_get_mode (r->board, &d->last_configured_mode);
    }
  d->cs_retry_attempted = (unsigned) r->cs_retried;
}
static enum fte3600_linux_runtime_error
session_error (struct fte3600_linux_runtime *r,
               enum fte3600_device_error e, struct fte3600_linux_runtime_diagnostic *d)
{
  struct fte3600_device_status s = {0};
  int error = 0;

  diagnostic_context (r, d);
  if(r->session)
    {
      fte3600_device_get_status (r->session, &s);
      error = s.platform_error;
    }
  if(!error && r->board)
    error = fte3600_linux_board_callbacks (r->board)->error (r->device.io.context);
  int stopped = cancelled (r);
  if(r->timed_out)
    return result (d, FTE3600_RUNTIME_TIMEOUT, ETIMEDOUT, e);
  if(stopped || error == ECANCELED)
    return result (d, FTE3600_RUNTIME_CANCELLED, ECANCELED, e);
  if(error)
    return result (d, FTE3600_RUNTIME_IO, error, e);
  return result (d, e == FTE3600_DEVICE_NO_MEMORY ? FTE3600_RUNTIME_NO_MEMORY : FTE3600_RUNTIME_SESSION, 0, e);
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_start (struct fte3600_linux_runtime *r,
                             GCancellable *cancel, struct fte3600_linux_runtime_diagnostic *d)
{
  enum fte3600_device_error e;
  enum fte3600_linux_runtime_error rc;
  struct fte3600_device_status s;

  diagnostic_clear (d);
  if(!r || !r->board)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if(r->needs_reopen)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  begin (r, cancel, 0);
  if(cancelled (r))
    {
      rc = session_error (r, FTE3600_DEVICE_CANCELLED, d);
      goto done;
    }
  if(!r->session)
    e = fte3600_device_create (&r->device, &r->session);
  else
    e = FTE3600_DEVICE_OK;
  if(!e)
    e = fte3600_device_start (r->session);
  if(e == FTE3600_DEVICE_UNSUPPORTED && !r->cs_retried)
    {
      struct fte3600_linux_board_info info;
      uint32_t mode;
      fte3600_device_get_status (r->session, &s);
      if(s.component_error == FTE3600_FACTORY_INTEGRATION_UNCONFIRMED_IDENTITY &&
         !s.platform_error && !s.failed_spi_calls &&
         !r->device.io.error (r->device.io.context) && !cancelled (r) &&
         !fte3600_linux_board_get_info (r->board, &info) && info.cs_control &&
         !fte3600_linux_board_get_mode (r->board, &mode))
        {
          /* Completed SPI transfers with an unidentified response may be a
           * polarity mismatch. One new cold session at the other permitted
           * polarity; never reuse the failed factory/session state. */
          r->cs_retried = 1;
          r->device.prefer_fw9369 = r->device.prefer_running_application = 0;
          diagnostic_context (r, d);
          fte3600_device_close (r->session);
          r->session = NULL;
          if(fte3600_linux_board_set_cs (r->board, !(mode & SPI_CS_HIGH)))
            {
              rc = session_error (r, FTE3600_DEVICE_PLATFORM_ERROR, d);
              goto done;
            }
          e = fte3600_device_create (&r->device, &r->session);
          if(!e)
            e = fte3600_device_start (r->session);
        }
    }
  if(e == FTE3600_DEVICE_MISSING_FIRMWARE)
    {
      fte3600_device_get_status (r->session, &s);
      rc = fte3600_linux_firmware_load (r->firmware_dir, s.model, &r->device, r->firmware, d);
      if(rc)
        goto done;
      fte3600_device_close (r->session);
      r->session = NULL;
      e = fte3600_device_create (&r->device, &r->session);
      if(!e)
        e = fte3600_device_start (r->session);
    }
  rc = e ? session_error (r, e, d) : FTE3600_RUNTIME_OK;
done:
  if(rc)
    diagnostic_context (r, d);
  else
    diagnostic_clear (d);
  end (r);
  return rc;
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_open (
  const struct fte3600_linux_runtime_config *c, GCancellable *cancel,
  struct fte3600_linux_runtime **out, struct fte3600_linux_runtime_diagnostic *d)
{
  struct fte3600_linux_runtime_pair pair;
  struct fte3600_linux_runtime *r;
  enum fte3600_linux_runtime_error rc;
  struct fte3600_linux_board_config board = {0};
  struct fte3600_linux_runtime_hint previous = {0};

  if(c && c->fw9369_hint)
    {
      previous = *c->fw9369_hint;
      memset (c->fw9369_hint, 0, sizeof (*c->fw9369_hint));
    }
  diagnostic_clear (d);
  if(out)
    *out = NULL;
  if(!out || !c || c->fast_open > 1 || c->probe_ft9769_low10 > 1 ||
     c->fte6600_image_low12 > 1 || c->fte6600_oem_fdt > 1 || c->fte6600_oem_image > 1 ||
     c->prefer_fte6600_oem_image > 1 || c->fte6600_settle_touch > 1 ||
     (c->fte6600_oem_image && (!c->fte6600_oem_fdt || c->probe_ft9769_low10)))
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if(cancel && g_cancellable_is_cancelled (cancel))
    return result (d, FTE3600_RUNTIME_CANCELLED, ECANCELED, FTE3600_DEVICE_CANCELLED);
  rc = fte3600_linux_runtime_discover (c, &pair, d);
  if(rc)
    return rc;
  if((c->probe_ft9769_low10 || c->fte6600_oem_fdt) && !pair.board.fte6600)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_UNSUPPORTED);
  r = calloc (1, sizeof (*r));
  if(!r)
    return result (d, FTE3600_RUNTIME_NO_MEMORY, ENOMEM, FTE3600_DEVICE_NO_MEMORY);
  r->firmware_dir = strdup (c->firmware_dir ? c->firmware_dir : FTE3600_FIRMWARE_DIR);
  if(!r->firmware_dir)
    {
      free (r);
      return result (d, FTE3600_RUNTIME_NO_MEMORY, ENOMEM, FTE3600_DEVICE_NO_MEMORY);
    }
  board.sys_root = c->sys_root;
  board.dev_root = c->dev_root;
  board.spi = pair.spi;
  board.gpio = pair.gpio;
  board.uio = pair.uio;
  board.transfer_capacity = 65535;
  board.is_cancelled = cancelled;
  board.cancel_context = r;
  begin (r, cancel, 0);
  if(fte3600_linux_board_open (&board, &r->board))
    {
      int saved = errno;
      rc = result (d, saved == ECANCELED ? FTE3600_RUNTIME_CANCELLED : FTE3600_RUNTIME_IO, saved, FTE3600_DEVICE_PLATFORM_ERROR);
      end (r);
      goto fail;
    }
  if(fte3600_linux_board_get_info (r->board, &pair.board))
    {
      rc = result (d, FTE3600_RUNTIME_IO, EIO, FTE3600_DEVICE_PLATFORM_ERROR);
      goto fail;
    }
  if((c->probe_ft9769_low10 || c->fte6600_oem_fdt) && !pair.board.fte6600)
    {
      rc = result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_UNSUPPORTED);
      goto fail;
    }
  r->device.io = *fte3600_linux_board_callbacks (r->board);
  r->device.fte6600_image_low12 = pair.board.fte6600 && c->fte6600_image_low12;
  r->device.startup.probe_ft9769_low10 = c->probe_ft9769_low10;
  unsigned fte6600_service_trial = c->prefer_fte6600_oem_image && pair.board.fte6600;
  r->device.startup.fte6600_oem_fdt = c->fte6600_oem_fdt || fte6600_service_trial;
  r->device.startup.fte6600_oem_image = c->fte6600_oem_image || fte6600_service_trial;
  r->fte6600_settle_touch = r->device.startup.fte6600_oem_image && c->fte6600_settle_touch;
  r->device.prefer_running_application = c->fast_open && !r->device.startup.fte6600_oem_fdt;
  if(r->device.prefer_running_application && previous.valid == 1 && previous.cs_high <= 1 &&
     previous.generation == pair.board.generation && previous.acpi_mode == pair.board.acpi_mode &&
     previous.cs_control == pair.board.cs_control &&
     !strncmp (previous.spi, pair.spi, sizeof previous.spi) &&
     !strncmp (previous.gpio, pair.gpio, sizeof previous.gpio) &&
     !strncmp (previous.uio, pair.uio, sizeof previous.uio))
    {
      if(pair.board.cs_control && fte3600_linux_board_set_cs (r->board, previous.cs_high))
        {
          rc = session_error (r, FTE3600_DEVICE_PLATFORM_ERROR, d);
          goto fail;
        }
      r->device.prefer_fw9369 = 1;
    }
  end (r);
  rc = fte3600_linux_runtime_start (r, cancel, d);
  if(rc)
    goto fail;
  if(c->fw9369_hint)
    {
      struct fte3600_device_status status;
      uint32_t mode;
      if(!fte3600_device_get_status (r->session, &status) && status.model == FTE3600_MODEL_FW9369 &&
         !fte3600_linux_board_get_mode (r->board, &mode))
        {
          struct fte3600_linux_runtime_hint *hint = c->fw9369_hint;
          memcpy (hint->spi, pair.spi, sizeof hint->spi);
          memcpy (hint->gpio, pair.gpio, sizeof hint->gpio);
          memcpy (hint->uio, pair.uio, sizeof hint->uio);
          hint->generation = pair.board.generation;
          hint->acpi_mode = pair.board.acpi_mode;
          hint->cs_control = pair.board.cs_control;
          hint->cs_high = !!(mode & SPI_CS_HIGH);
          hint->valid = 1;
        }
    }
  *out = r;
  return FTE3600_RUNTIME_OK;
fail:
  {
    struct fte3600_linux_runtime_diagnostic closed;
    enum fte3600_linux_runtime_error close_rc = fte3600_linux_runtime_close (r, &closed);
    /* Keep the operation's identity/CS snapshot, including when a mode
     * change failed between sessions, while reporting cleanup failure. */
    if(close_rc)
      return result (d, close_rc, closed.system_error, closed.device_error);
    return rc;
  }
}
static enum fte3600_linux_runtime_error
wait_error (struct fte3600_linux_runtime *r, int error,
            struct fte3600_linux_runtime_diagnostic *d)
{
  int stopped = cancelled (r);

  diagnostic_context (r, d);
  if(r->timed_out || error == ETIMEDOUT)
    return result (d, FTE3600_RUNTIME_TIMEOUT, ETIMEDOUT, FTE3600_DEVICE_OK);
  if(error == ECANCELED || stopped)
    return result (d, FTE3600_RUNTIME_CANCELLED, ECANCELED, FTE3600_DEVICE_CANCELLED);
  return result (d, FTE3600_RUNTIME_IO, error, FTE3600_DEVICE_PLATFORM_ERROR);
}
static uint32_t
remaining (struct fte3600_linux_runtime *r)
{
  gint64 us = r->deadline - g_get_monotonic_time ();

  return us <= 0 ? 0 : (uint32_t) ((us + 999) / 1000);
}
/* Bounded drain excludes already pending notifications before a new arm. */
/* Opt-in stderr trace (FTE3600_DEBUG=1) of the session's decisions, for
 * bring-up on real hardware where fprintd's journal is the only output. */
static void
trace (struct fte3600_linux_runtime *r, const char *what, int e)
{
  struct fte3600_device_status st;

  if (!getenv ("FTE3600_DEBUG") || fte3600_device_get_status (r->session, &st))
    return;
  fprintf (stderr, "fte3600: %s e=%d state=%d seq=%llu dac=%u level=%d shift=%d contact=%d\n",
           what, e, (int) st.state, (unsigned long long) st.image_sequence,
           st.calibrated_image_dac, st.raw_level, st.raw_shift, st.raw_contact);
}
static int
drain (struct fte3600_linux_runtime *r)
{
  uint32_t counter;

  for(unsigned i = 0; i < 64; ++i)
    {
      int rc = fte3600_linux_board_wait_irq (r->board, 0, &counter);
      if(rc <= 0)
        return rc;
    }
  errno = EOVERFLOW;
  return -1;
}
/* FT9769 arming resets the part, which raises the interrupt line, so those
 * edges are drained. Finger detection is one-shot until the next arm, so a
 * touch that landed meanwhile is only visible in the part's latched status. */
static enum fte3600_linux_runtime_error
settle_ft9769 (struct fte3600_linux_runtime *r, int *pending, struct fte3600_linux_runtime_diagnostic *d)
{
  if(drain (r) < 0)
    return wait_error (r, errno, d);
  enum fte3600_device_error e = fte3600_device_pending (r->session, pending);
  trace (r, *pending ? "touch during arm" : "armed", e);
  return e ? session_error (r, e, d) : FTE3600_RUNTIME_OK;
}
static int
contact (struct fte3600_linux_runtime *r)
{
  uint8_t info[32];
  const struct fte3600_device_io *io = &r->device.io;
  const struct fte3600_ft9368_io byte = {io->context, io->spi, io->wait_ms};
  uint32_t status = fte3600_ft9368_info (sizeof (info), info, sizeof (info), &byte);
  int error = io->error (io->context);

  if(error || (status >> 31))
    {
      errno = error ? error : EIO;
      return -1;
    }
  /* Only a healthy information response can establish contact/absence.
   * The legacy detect operation also returns zero after reset/recovery;
   * that zero cannot be used as finger-up evidence. */
  if(info[19] != 0x93 || info[20] != 0x68 || info[2] == 0x22 ||
     (info[0] == 0xff && info[1] == 0xff))
    {
      errno = EPROTO;
      return -1;
    }
  return info[1] == 0x11 && info[2] == 0x11;
}
static enum fte3600_linux_runtime_error
wait_fw_release (struct fte3600_linux_runtime            *r,
                 struct fte3600_linux_runtime_diagnostic *d, int retain_ft9365_timeout, gint64 prompt_deadline)
{
  enum fte3600_linux_runtime_error rc;

  for (;;)
    {
      if (r->cancellable && g_cancellable_is_cancelled (r->cancellable))
        {
          rc = result (d, FTE3600_RUNTIME_CANCELLED, ECANCELED, FTE3600_DEVICE_CANCELLED);
          break;
        }
      /* Only an elapsed deadline between completed polling steps is safe to
       * resume. Errors from a step, including timeouts, retire the owner. */
      if (g_get_monotonic_time () >= prompt_deadline)
        {
          rc = result (d, FTE3600_RUNTIME_TIMEOUT, ETIMEDOUT, FTE3600_DEVICE_OK);
          if (retain_ft9365_timeout && r->ft9365_release_pending)
            return rc;
          break;
        }
      int released = 0;
      enum fte3600_device_error e = fte3600_device_release_step (r->session, &released);
      trace (r, released ? "released" : "held", e);
      if (e == FTE3600_DEVICE_RECOVERY_REQUIRED && r->recoveries < 3)
        {
          ++r->recoveries;
          e = fte3600_device_recover_fw9369 (r->session, 1);
          if (!e)
            continue;
        }
      if (e)
        {
          rc = session_error (r, e, d);
          break;
        }
      if (r->cancellable && g_cancellable_is_cancelled (r->cancellable))
        {
          rc = result (d, FTE3600_RUNTIME_CANCELLED, ECANCELED, FTE3600_DEVICE_CANCELLED);
          break;
        }
      /* A completed Up is authoritative even if its step crossed deadline. */
      if (released)
        return FTE3600_RUNTIME_OK;
      gint64 us = prompt_deadline - g_get_monotonic_time ();
      uint32_t ms = us <= 0 ? 0 : (uint32_t) ((us + 999) / 1000);
      if (!ms)
        {
          rc = result (d, FTE3600_RUNTIME_TIMEOUT, ETIMEDOUT, FTE3600_DEVICE_OK);
          if (retain_ft9365_timeout && r->ft9365_release_pending)
            return rc;
          break;
        }
      r->device.io.wait_ms (r->device.io.context, ms < 20 ? ms : 20);
      if (r->device.io.error (r->device.io.context))
        {
          rc = session_error (r, FTE3600_DEVICE_PLATFORM_ERROR, d);
          break;
        }
    }
  /* Partial maintenance or cancellation cannot be followed by capture on
  * this owner. Closing and reopening performs explicit cold recovery. */
  r->needs_reopen = 1;
  return rc;
}
static enum fte3600_linux_runtime_error
capture (struct fte3600_linux_runtime *r,
         GCancellable *cancel, uint32_t timeout, struct fte3600_linux_runtime_frame *frame,
         struct fte3600_linux_runtime_diagnostic *d, int enrollment)
{
  struct fte3600_linux_runtime_frame next = {0};
  enum fte3600_linux_runtime_error rc;
  enum fte3600_device_error e;
  uint32_t counter;

  diagnostic_clear (d);
  if(!r || !r->session || !frame || frame->pixels || !timeout)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if(r->needs_reopen || r->ft9365_release_pending)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  begin (r, cancel, timeout);
  fte3600_device_get_status (r->session, &next.status);
  if(next.status.model == FTE3600_MODEL_FW9369)
    {
      rc = wait_fw_release (r, d, 0, r->deadline);
      if(rc)
        goto done;
      /* Startup/release already armed Down. Draining or rearming here can
       * lose a touch arriving while the previous result was processed. */
    }
  else if(drain (r) < 0)
    {
      rc = wait_error (r, errno, d);
      goto done;
    }
  e = fte3600_device_arm (r->session);
  trace (r, "arm", e);
  if(e)
    {
      rc = session_error (r, e, d);
      goto done;
    }
  int pending = 0;
  const int poll_oem_contact = next.status.model == FTE3600_MODEL_FT9769 && r->device.startup.fte6600_oem_image;
  if(next.status.model == FTE3600_MODEL_FT9769 && (rc = settle_ft9769 (r, &pending, d)) != FTE3600_RUNTIME_OK)
    goto done;
  for(;;)
    {
      uint32_t ms = remaining (r);
      int n;
      if(!ms)
        {
          trace (r, "capture wait timed out", 0);
          rc = wait_error (r, ETIMEDOUT, d);
          goto done;
        }
      if(next.status.model == FTE3600_MODEL_FW9369)
        {
          if(cancelled (r))
            {
              rc = wait_error (r, ECANCELED, d);
              goto done;
            }
          e = fte3600_device_irq (r->session);
          if(e == FTE3600_DEVICE_RECOVERY_REQUIRED && r->recoveries < 3)
            {
              ++r->recoveries;
              e = fte3600_device_recover_fw9369 (r->session, 0);
              if(!e)
                continue;
            }
          if(e != FTE3600_DEVICE_NO_FRAME)
            {
              if(e)
                {
                  rc = session_error (r, e, d);
                  goto done;
                }
              break;
            }
          /* IRQ is a wake hint; physical status remains the authority and
           * bounded polling also sees flags latched before this wait. */
          n = fte3600_linux_board_wait_irq (r->board, ms < 20 ? ms : 20, &counter);
          if(n < 0)
            {
              rc = wait_error (r, errno, d);
              goto done;
            }
          continue;
        }
      if(!pending)
        {
          /* Down stays latched until acknowledgement or rearm. A short
           * wait also lets the trial capture it if UIO misses the edge. */
          const uint32_t wait_ms = poll_oem_contact && ms > 20 ? 20 : ms;
          n = fte3600_linux_board_wait_irq (r->board, wait_ms, &counter);
          if(n == 0 && poll_oem_contact)
            {
              e = fte3600_device_pending (r->session, &pending);
              if(e)
                {
                  rc = session_error (r, e, d);
                  goto done;
                }
              if(!pending)
                continue;
              trace (r, "touch without UIO wake", e);
            }
          else if(n <= 0)
            {
              if(n == 0)
                trace (r, "capture wait timed out", 0);
              rc = wait_error (r, n < 0 ? errno : ETIMEDOUT, d);
              goto done;
            }
        }
      pending = 0;
      fte3600_device_get_status (r->session, &next.status);
      if(next.status.model == FTE3600_MODEL_FT9368)
        {
          n = contact (r);
          if(n < 0)
            {
              rc = wait_error (r, errno, d);
              goto done;
            }
          if(!n)
            continue;
        }
      if(poll_oem_contact && r->fte6600_settle_touch)
        {
          /* Trial of a fixed contact-settling window before C4 capture.
           * Apply the same delay to either source of the Down notification. */
          trace (r, "touch settle 150 ms", 0);
          r->device.io.wait_ms (r->device.io.context, 150);
          int error = r->device.io.error (r->device.io.context);
          if(error)
            {
              rc = wait_error (r, error, d);
              goto done;
            }
        }
      e = fte3600_device_irq (r->session);
      trace (r, "irq", e);
      if(e == FTE3600_DEVICE_NO_FRAME)
        {
          if(next.status.model == FTE3600_MODEL_FT9769 && (rc = settle_ft9769 (r, &pending, d)) != FTE3600_RUNTIME_OK)
            goto done;
          continue;
        }
      if(e)
        {
          rc = session_error (r, e, d);
          goto done;
        }
      break;
    }
  fte3600_device_get_status (r->session, &next.status);
  if(enrollment && next.status.model == FTE3600_MODEL_FT9365 && next.status.chip_id == 0x9365)
    {
      e = fte3600_device_ft9365_arm_up (r->session);
      if(e)
        {
          rc = session_error (r, e, d);
          goto done;
        }
      r->ft9365_release_pending = 1;
    }
  next.stride = next.status.width;
  next.length = next.stride * next.status.height;
  next.pixels = malloc (next.length);
  if(!next.pixels)
    {
      rc = result (d, FTE3600_RUNTIME_NO_MEMORY, ENOMEM, FTE3600_DEVICE_NO_MEMORY);
      goto done;
    }
  e = fte3600_device_copy_image (r->session, next.status.image_sequence, next.pixels, next.length);
  if(e)
    {
      rc = session_error (r, e, d);
      goto done;
    }
  if(cancelled (r))
    {
      rc = wait_error (r, ECANCELED, d);
      goto done;
    }
  *frame = next;
  memset (&next, 0, sizeof (next));
  rc = FTE3600_RUNTIME_OK;
done:
  if(rc)
    {
      if(next.status.model == FTE3600_MODEL_FW9369 || r->ft9365_release_pending)
        r->needs_reopen = 1;
      fte3600_device_cancel (r->session);
    }
  fte3600_linux_runtime_frame_clear (&next);
  end (r);
  return rc;
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_capture (struct fte3600_linux_runtime *r, GCancellable *cancel, uint32_t timeout,
                               struct fte3600_linux_runtime_frame *frame, struct fte3600_linux_runtime_diagnostic *d)
{
  return capture (r, cancel, timeout, frame, d, 0);
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_capture_enroll (struct fte3600_linux_runtime *r, GCancellable *cancel, uint32_t timeout,
                                      struct fte3600_linux_runtime_frame *frame, struct fte3600_linux_runtime_diagnostic *d)
{
  return capture (r, cancel, timeout, frame, d, 1);
}
static enum fte3600_linux_runtime_error
wait_release (struct fte3600_linux_runtime *r,
              GCancellable *cancel, uint32_t timeout, struct fte3600_linux_runtime_diagnostic *d, int enrollment)
{
  struct fte3600_device_status status;
  enum fte3600_linux_runtime_error rc;

  diagnostic_clear (d);
  if(!r || !r->session || !timeout)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if(r->needs_reopen)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  fte3600_device_get_status (r->session, &status);
  if(status.model != FTE3600_MODEL_FT9368 && status.model != FTE3600_MODEL_FW9369 &&
     status.model != FTE3600_MODEL_FT9769 && !r->ft9365_release_pending)
    return result (d, FTE3600_RUNTIME_RELEASE_UNSUPPORTED, ENOTSUP, FTE3600_DEVICE_UNSUPPORTED);
  if(status.state != FTE3600_DEVICE_IDLE)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  int retain_up = enrollment && r->ft9365_release_pending;
  /* A prompt deadline is not a board cancellation: board wait callbacks latch
   * cancellation as an I/O failure. Keep the already-armed detector live. */
  begin (r, cancel, retain_up ? 0 : timeout);
  gint64 prompt_deadline = retain_up ? g_get_monotonic_time () + (gint64) timeout * 1000 : r->deadline;
  if(status.model == FTE3600_MODEL_FW9369 || status.model == FTE3600_MODEL_FT9769 || r->ft9365_release_pending)
    {
      /* Poll the session's release step; only FW9369 can ask for recovery. */
      rc = wait_fw_release (r, d, retain_up, prompt_deadline);
      if (!rc && r->ft9365_release_pending)
        r->ft9365_release_pending = 0;
      end (r);
      return rc;
    }
  for(;;)
    {
      int state = contact (r);
      if(state < 0)
        {
          rc = wait_error (r, errno, d);
          break;
        }
      if(!state)
        {
          rc = FTE3600_RUNTIME_OK;
          break;
        }
      if(!remaining (r))
        {
          rc = wait_error (r, ETIMEDOUT, d);
          break;
        }
      r->device.io.wait_ms (r->device.io.context, 20);
    }
  end (r);
  return rc;
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_wait_release (struct fte3600_linux_runtime *r, GCancellable *cancel,
                                    uint32_t timeout, struct fte3600_linux_runtime_diagnostic *d)
{
  return wait_release (r, cancel, timeout, d, 0);
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_wait_enroll_release (struct fte3600_linux_runtime *r, GCancellable *cancel,
                                          uint32_t timeout, struct fte3600_linux_runtime_diagnostic *d)
{
  struct fte3600_device_status status;
  if (!r || !r->session || !timeout)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if (r->needs_reopen)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  fte3600_device_get_status (r->session, &status);
  if (status.model == FTE3600_MODEL_FT9365 && status.chip_id == 0x9365)
    timeout = MIN (timeout, 8000u);
  if (status.model == FTE3600_MODEL_FT9365 && status.chip_id == 0x9365 && !r->ft9365_release_pending)
    {
      begin (r, cancel, timeout);
      enum fte3600_device_error e = fte3600_device_ft9365_arm_up (r->session);
      end (r);
      if (e)
        {
          r->needs_reopen = 1;
          return session_error (r, e, d);
        }
      r->ft9365_release_pending = 1;
    }
  return wait_release (r, cancel, timeout, d, 1);
}
/* Kept for callers of the previous API: a rejected sample still requires Up. */
enum fte3600_linux_runtime_error
fte3600_linux_runtime_discard_enroll_retry (struct fte3600_linux_runtime *r, GCancellable *cancel,
                                          uint32_t timeout, struct fte3600_linux_runtime_diagnostic *d)
{
  diagnostic_clear (d);
  if (!r || !r->session || !timeout)
    return result (d, FTE3600_RUNTIME_INVALID_ARGUMENT, EINVAL, FTE3600_DEVICE_OK);
  if (r->needs_reopen || !r->ft9365_release_pending)
    return result (d, FTE3600_RUNTIME_NOT_READY, 0, FTE3600_DEVICE_NOT_READY);
  return fte3600_linux_runtime_wait_enroll_release (r, cancel, timeout, d);
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_get_status (const struct fte3600_linux_runtime *r,
                                  struct fte3600_device_status       *status)
{
  if(!r || !r->session || !status)
    return FTE3600_RUNTIME_INVALID_ARGUMENT;
  return fte3600_device_get_status (r->session, status) == FTE3600_DEVICE_OK ? FTE3600_RUNTIME_OK : FTE3600_RUNTIME_SESSION;
}
void
fte3600_linux_runtime_frame_clear (struct fte3600_linux_runtime_frame *frame)
{
  if(frame)
    {
      free (frame->pixels);
      memset (frame, 0, sizeof (*frame));
    }
}
enum fte3600_linux_runtime_error
fte3600_linux_runtime_close (struct fte3600_linux_runtime            *r,
                             struct fte3600_linux_runtime_diagnostic *d)
{
  int saved = 0;

  diagnostic_clear (d);
  if(!r)
    return FTE3600_RUNTIME_OK;
  diagnostic_context (r, d);
  fte3600_device_close (r->session);
  if(fte3600_linux_board_close (r->board))
    saved = errno;
  free (r->firmware[0]);
  free (r->firmware[1]);
  free (r->firmware_dir);
  end (r);
  free (r);
  return saved ? result (d, FTE3600_RUNTIME_IO, saved, FTE3600_DEVICE_PLATFORM_ERROR) : FTE3600_RUNTIME_OK;
}
const char *
fte3600_linux_runtime_error_string (enum fte3600_linux_runtime_error e)
{
  static const char *const names[] = {"ok", "invalid argument", "out of memory", "device pairing failed",
                                      "platform I/O failed", "firmware validation failed", "device session failed", "cancelled", "timed out",
                                      "finger release detection unavailable", "device not ready"};

  return (unsigned) e < G_N_ELEMENTS (names) ? names[e] : "unknown runtime error";
}
