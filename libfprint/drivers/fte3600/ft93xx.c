/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fte3600_ft93xx.h"
#include "ft93xx_registers.h"

#include <string.h>

static void
apply_area (uint16_t chip_id, uint16_t raw_id, uint8_t byte,
            struct fte3600_ft93xx_geometry *geometry, uint8_t *version)
{
  const struct ft93xx_profile *p = ft93xx_lookup_profile (chip_id);

  if (p != NULL)
    {
      geometry->width = p->width;
      geometry->height = p->height;
      if (chip_id == 0x9391 || chip_id == 0x9392)
        geometry->extra_rows = 4;
    }
  *version = byte == 255 && raw_id == 0x9391 ? 5 : (uint8_t) (byte & 15);
}

enum fte3600_ft93xx_status
fte3600_ft93xx_area (
  uint16_t chip_id, uint16_t raw_id, uint8_t foundry,
  struct fte3600_ft93xx_geometry *geometry, uint8_t *version,
  fte3600_ft93xx_efuse_fn efuse, void *context)
{
  uint8_t byte = 0;

  if (geometry == NULL || version == NULL || efuse == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (efuse (context, foundry, 19, &byte) != 0)
    return FTE3600_FT93XX_EFUSE_ERROR;
  apply_area (chip_id, raw_id, byte, geometry, version);
  return FTE3600_FT93XX_OK;
}

uint8_t
fte3600_ft93xx_features (uint16_t chip_id, uint16_t raw_id,
                         uint8_t version, uint8_t foundry)
{
  switch (raw_id)
    {
    case 0x9365:
    case 0x9396:
    case 0x9397:
    case 0x9398:
      return 3;

    case 0x9392:
      return 2;

    case 0x9395:
      return foundry == 3 ? 3 : 2;

    case 0x9391:
      return version > 4 && chip_id == 0x9395 ? 3 : 0;

    default:
      return 0;
    }
}

enum fte3600_ft93xx_status
fte3600_ft93xx_configuration (
  uint16_t chip_id, uint8_t version, struct fte3600_ft93xx_state *state)
{
  const struct ft93xx_profile *p = ft93xx_lookup_profile (chip_id);

  if (p == NULL || state == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  state->dac = chip_id == 0x9397 && version == 0 ? 110 : p->dac;
  state->gain = chip_id == 0x9397 && version == 0 ? 12 : p->gain;
  state->dac_polarity = p->polarity;
  state->integration = 128;
  state->sample_time = 15;
  state->sample_mode = 2;
  state->subtract_baseline = 1;
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_raw_image_state (uint16_t raw_id, struct fte3600_ft93xx_state *state)
{
  if (state == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  /* Keyed on the silicon id read from 0x1a8b: a 0x1816 remap to 0x9395 only
   * changes the active window, not the analog array. */
  if (raw_id != 0x9391 && raw_id != 0x9392)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  /* Raw-array regime measured on a OneMix 4 (FTE6600, 0x9391): with register
   * 0x1815 at its power-on value the array responds roughly linearly to the
   * DAC (about 440 counts per step at integration 256) and shows ridge
   * contrast of about +/-100 counts once a no-finger reference frame is
   * subtracted on the host. Finger-detect configuration writes 0x1815=0,
   * which flattens the array and can only be undone by a hardware reset. */
  *state = (struct fte3600_ft93xx_state){
    .dac = 184, .gain = 0, .dac_polarity = 3, .integration = 256,
    .sample_time = 15, .sample_mode = 2, .subtract_baseline = 0, .mode = 0xa0
  };
  return FTE3600_FT93XX_OK;
}

size_t
fte3600_ft93xx_frame_count (uint8_t count)
{
  return count == 0 ? 1 : count > 5 ? 5 : count;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_payload_size (
  const struct fte3600_ft93xx_geometry *geometry, uint8_t count,
  size_t *length)
{
  size_t rows, bytes, frames = fte3600_ft93xx_frame_count (count);

  if (geometry == NULL || length == NULL || geometry->width == 0 ||
      geometry->height == 0)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  rows = (size_t) geometry->height + geometry->extra_rows;
  if (rows > SIZE_MAX / geometry->width)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  bytes = rows * geometry->width;
  if (bytes > SIZE_MAX / 2 || bytes * 2 > SIZE_MAX / frames)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  *length = bytes * 2 * frames;
  return FTE3600_FT93XX_OK;
}

static int
valid_output (const struct fte3600_ft93xx_geometry *geometry,
              uint8_t count, const uint8_t *payload, size_t capacity,
              const struct fte3600_ft93xx_io *io, size_t *length)
{
  return payload != NULL && io != NULL && io->spi != NULL && io->wait_ms != NULL &&
         fte3600_ft93xx_payload_size (geometry, count, length) == FTE3600_FT93XX_OK &&
         capacity >= *length;
}

static int
valid_retained_state (const struct fte3600_ft93xx_state *s)
{
  return s != NULL && s->gain <= 15 && s->dac_polarity <= 3 &&
         s->sample_time <= 15 && s->sample_mode <= 3 && s->subtract_baseline <= 1 &&
         s->configured <= 1 && s->check_registers <= 2;
}

static int
valid_state (const struct fte3600_ft93xx_state *s)
{
  return valid_retained_state (s) && s->integration >= 1 && s->integration <= 512;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_image_read (
  const struct fte3600_ft93xx_geometry *geometry, uint8_t count,
  uint8_t *payload, size_t capacity, const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};
  size_t length;

  if (!valid_output (geometry, count, payload, capacity, io, &length))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (diagnostics != NULL)
    memset (diagnostics, 0, sizeof (*diagnostics));
  return ft93xx_read_fifo (&op, payload, length) ? FTE3600_FT93XX_OK : error;
}

static int
decode_samples (uint8_t *payload, size_t samples, uint16_t raw_id, uint16_t mask, unsigned low10)
{
  for (size_t i = 0; i < samples; i += 4)
    {
      uint16_t group[4];
      for (size_t j = 0; j < 4; ++j)
        {
          unsigned word = ((unsigned int) payload[2 * (i + j)] << 8) | payload[2 * (i + j) + 1];
          if (low10 && (word & 0x0c00))
            return 0;
          group[j] = (uint16_t) (low10 ? (word & 0x03ff) << 2 : word & mask);
        }
      for (size_t j = 0; j < 4; ++j)
        {
          uint16_t value = group[raw_id == 0x9392 ? 3 - j : j];
          memcpy (payload + 2 * (i + j), &value, sizeof (value));
        }
    }
  return 1;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_capture (
  uint16_t chip_id, uint16_t raw_id,
  const struct fte3600_ft93xx_geometry *geometry,
  struct fte3600_ft93xx_state *state, uint8_t count,
  uint8_t *payload, size_t capacity, const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  if (!valid_state (state))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  return fte3600_ft93xx_capture_retained (chip_id, raw_id, geometry, state,
                                          count, payload, capacity, io, diagnostics);
}

static enum fte3600_ft93xx_status
capture_image (
  uint16_t chip_id, uint16_t raw_id,
  const struct fte3600_ft93xx_geometry *geometry,
  struct fte3600_ft93xx_state *state, uint8_t count,
  uint8_t *payload, size_t capacity, const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics, uint16_t mask, unsigned oem_setup)
{
  const struct ft93xx_profile *p = ft93xx_lookup_profile (chip_id);
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};
  size_t length, samples;
  uint8_t byte = 0;
  uint16_t word = 0;

  if (p == NULL || !valid_retained_state (state) ||
      !valid_output (geometry, count, payload, capacity, io, &length) ||
      (oem_setup && (chip_id != 0x9391 || raw_id != 0x9391 ||
                                   fte3600_ft93xx_frame_count (count) != 1)) ||
      geometry->width != p->width || geometry->height != p->height ||
      ((chip_id == 0x9391 || chip_id == 0x9392) && geometry->extra_rows != 4))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (diagnostics != NULL)
    memset (diagnostics, 0, sizeof (*diagnostics));
  if (oem_setup)
    {
      if (!ft93xx_configure_fte6600_image (&op, state) || !ft93xx_write_word (&op, 0x1a84, 0x20))
        return error;
    }
  else if (!ft93xx_configure_image (&op, p, state, 0xa3))
    return error;
  if (!ft93xx_command (&op, 0xc4))
    return error;
  ft93xx_wait_ms (&op, 1);
  for (unsigned int i = 0; i < 10; ++i)
    {
      if (!ft93xx_read_byte (&op, 0x80, &byte))
        return error;
      if (byte == 0x54)
        break;
    }
  if (diagnostics != NULL)
    {
      diagnostics->mode_unacknowledged = byte != 0x54;
      diagnostics->image_mode_reply = byte;
    }
  if (oem_setup && byte != 0x54)
    return error;
  if (!ft93xx_write_word (&op, 0x1800, (uint16_t) (p->window | 1)))
    return error;
  for (unsigned int i = 0; i < 5; ++i)
    {
      if (!ft93xx_read_word (&op, 0x1a82, &word))
        return error;
      if ((word & 0x20) != 0)
        {
          if (!oem_setup && !ft93xx_write_word (&op, 0x1a84, word))
            return error;
          break;
        }
      ft93xx_wait_ms (&op, 1);
    }
  if (diagnostics != NULL)
    {
      diagnostics->ready_unacknowledged = (word & 0x20) == 0;
      diagnostics->image_ready_reply = word;
    }
  if (oem_setup && !(word & 0x20))
    return error;
  if (!ft93xx_read_fifo (&op, payload, length) || !ft93xx_write_word (&op, 0x1a84, 0x20))
    return error;
  samples = (size_t) geometry->width * geometry->height;
  decode_samples (payload, samples, raw_id, mask, 0);
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_capture_retained (
  uint16_t chip_id, uint16_t raw_id,
  const struct fte3600_ft93xx_geometry *geometry,
  struct fte3600_ft93xx_state *state, uint8_t count,
  uint8_t *payload, size_t capacity, const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  return capture_image (chip_id, raw_id, geometry, state, count, payload, capacity, io, diagnostics, 0x0ffc, 0);
}

enum fte3600_ft93xx_status
fte3600_ft93xx_capture_fte6600 (
  const struct fte3600_ft93xx_geometry *geometry, struct fte3600_ft93xx_state *state,
  uint8_t *payload, size_t capacity, const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  /* The FTE6600 OEM 0x9391 full-image path retains bits 0–11 before scaling. */
  return capture_image (0x9391, 0x9391, geometry, state, 1, payload, capacity, io, diagnostics, 0x0fff, state != NULL && state->fte6600_oem_image);
}

static int
probe_inner (const struct ft93xx_operation  *op,
             struct fte3600_ft93xx_identity *identity)
{
  uint8_t byte = 0;
  uint16_t word;

  for (unsigned int attempt = 0; attempt < 5; ++attempt)
    {
      if (!ft93xx_write_byte (op, 0xfd, 0x0a) || !ft93xx_write_byte (op, 0xfe, 0x7f))
        return 0;
      ft93xx_wait_ms (op, 1);
      if (!ft93xx_read_byte (op, 0xfe, &byte))
        return 0;
      if (byte == 0x7f)
        break;
    }
  if (op->diagnostics != NULL)
    op->diagnostics->voltage_unacknowledged = byte != 0x7f;
  if (!ft93xx_spi_mode (op))
    return 0;
  for (unsigned int attempt = 0; attempt < 3; ++attempt)
    {
      if (!ft93xx_read_word (op, 0x1a8b, &word))
        return 0;
      identity->chip_id = word;
      identity->raw_id = word;
      if (!ft93xx_write_word (op, 0x1a84, 0xffff))
        return 0;
      if (ft93xx_lookup_profile (word) != NULL)
        {
          if (word == 0x9391)
            {
              if (!ft93xx_read_word (op, 0x1816, &word))
                return 0;
              if (word == 0x0fff)
                identity->chip_id = 0x9395;
            }
          return 1;
        }
      if (!ft93xx_idle (op, 0))
        return 0;
      identity->chip_id = 0;
    }
  return 1;
}

static int
valid_io (const struct fte3600_ft93xx_io *io)
{
  return io != NULL && io->spi != NULL && io->wait_ms != NULL;
}

static void
clear_diagnostics (struct fte3600_ft93xx_diagnostics *diagnostics)
{
  if (diagnostics != NULL)
    memset (diagnostics, 0, sizeof (*diagnostics));
}

enum fte3600_ft93xx_status
fte3600_ft93xx_probe (
  struct fte3600_ft93xx_identity    *identity,
  const struct fte3600_ft93xx_io    *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};

  if (identity == NULL || !valid_io (io))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  memset (identity, 0, sizeof (*identity));
  clear_diagnostics (diagnostics);
  return probe_inner (&op, identity) ? FTE3600_FT93XX_OK : error;
}

static int
efuse_byte (const struct ft93xx_operation *op, uint16_t chip_id,
            uint8_t foundry, uint8_t address, uint8_t *value)
{
  if (foundry == 1)
    return ft93xx_write_byte (op, 0xf6, (uint8_t) (address + 0x20u)) &&
           ft93xx_read_byte (op, 0xf7, value);
  if (foundry == 2)
    {
      static const uint8_t control[] = {0xc0, 0xc1, 0xc0, 0x80};
      if (!ft93xx_write_byte (op, 0xf1, address))
        return 0;
      for (size_t i = 0; i < sizeof (control); ++i)
        if (!ft93xx_write_byte (op, 0xf4, control[i]))
          return 0;
      return ft93xx_read_byte (op, 0xf3, value);
    }
  if (foundry == 3)
    {
      if (chip_id < 0x9398)
        return ft93xx_write_byte (op, 0xf1, address) &&
               ft93xx_write_byte (op, 0xf4, 0x81) &&
               ft93xx_write_byte (op, 0xf4, 0x80) && ft93xx_read_byte (op, 0xf3, value);
      uint8_t encoded = (uint8_t) (0x20u | (address & 0x1fu) |
                                   ((address & 0x20u) << 2));
      if (!ft93xx_write_byte (op, 0xf6, encoded))
        return 0;
      ft93xx_wait_ms (op, 1);
      return ft93xx_read_byte (op, 0xf7, value);
    }
  *value = 0;
  return 1;
}

static int
select_foundry (const struct ft93xx_operation *op, uint16_t chip_id,
                uint16_t raw_id, uint8_t *foundry)
{
  uint16_t word;
  uint8_t selected = 0;

  if (!ft93xx_read_word (op, 0x1a8d, &word))
    return 0;
  unsigned int marker = (word >> 2) & 0x3f;
  switch (chip_id)
    {
    case 0x9391: selected = 1;
      break;

    case 0x9392:
    case 0x9363:
      if (marker == 0x13)
        selected = 2;
      break;

    case 0x9395:
      if (raw_id != 0x9395)
        selected = 1;
      else if (marker == 0)
        selected = 2;
      else if (marker == 0x17)
        selected = 3;
      break;

    case 0x9372:
      if (marker == 0x13)
        selected = 2;
      else if (marker == 0x17)
        selected = 3;
      break;

    case 0x9365:
    case 0x9396:
    case 0x9398:
      if (marker == 0x17)
        selected = 3;
      break;

    case 0x9349:
    case 0x9397:
      if (marker == 0x13)
        selected = 1;
      break;

    default: break;
    }
  *foundry = selected;
  if (selected != 0)
    return 1;
  for (uint8_t trial = 1; trial <= 3; ++trial)
    {
      uint8_t value;
      if (!efuse_byte (op, chip_id, trial, 2, &value))
        return 0;
      if (value != 0)
        {
          *foundry = trial;
          break;
        }
    }
  return 1;
}

static int
serial_bytes (const struct ft93xx_operation *op, uint16_t chip_id,
              uint8_t foundry, uint8_t *serial)
{
  static const uint8_t addresses[17] = {
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
    0x02, 0x03, 0x04, 0x05, 0x06, 0x08, 0x09
  };

  for (size_t i = 0; i < sizeof (addresses); ++i)
    if (!efuse_byte (op, chip_id, foundry, addresses[i], serial + i))
      return 0;
  return 1;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_efuse_read (
  uint16_t chip_id, uint8_t foundry, uint8_t address, uint8_t *value,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};

  if (value == NULL || !valid_io (io))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  clear_diagnostics (diagnostics);
  return efuse_byte (&op, chip_id, foundry, address, value) ? FTE3600_FT93XX_OK : error;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_foundry (
  uint16_t chip_id, uint16_t raw_id, uint8_t *foundry,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};

  if (foundry == NULL || !valid_io (io))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  clear_diagnostics (diagnostics);
  return select_foundry (&op, chip_id, raw_id, foundry) ? FTE3600_FT93XX_OK : error;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_serial_read (
  uint16_t chip_id, uint8_t foundry, uint8_t *serial, size_t capacity,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};

  if (serial == NULL || capacity < FTE3600_FT93XX_SERIAL_SIZE || !valid_io (io))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  clear_diagnostics (diagnostics);
  return serial_bytes (&op, chip_id, foundry, serial) ? FTE3600_FT93XX_OK : error;
}

static enum fte3600_ft93xx_status
prepare_startup (
  struct fte3600_ft93xx_preparation *output,
  const struct fte3600_ft93xx_io    *io,
  struct fte3600_ft93xx_diagnostics *diagnostics,
  struct fte3600_ft93xx_device      *device)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};
  uint8_t version_byte;
  uint16_t word;

  unsigned probe_wait_ready = device != NULL && device->image.probe_ft9769_low10;
  if (!ft93xx_idle (&op, probe_wait_ready) || !probe_inner (&op, &output->identity))
    return error;
  uint16_t chip = output->identity.chip_id, raw = output->identity.raw_id;
  if (ft93xx_lookup_profile (chip) == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  if (device != NULL && device->fte6600_oem_fdt && (chip != 0x9391 || raw != 0x9391))
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  output->state.fte6600_oem_fdt = device != NULL && device->fte6600_oem_fdt;
  output->state.probe_wait_ready = probe_wait_ready && chip == 0x9391 && raw == 0x9391;
  if (!ft93xx_spi_mode (&op) || !select_foundry (&op, chip, raw, &output->foundry) ||
      !efuse_byte (&op, chip, output->foundry, 0x13, &version_byte))
    return error;
  if (device != NULL && device->fte6600_oem_image)
    {
      /* The OEM selects its alternate image setup only for OTP 0x13[7:4] == 1. */
      output->oem_image_profile = (version_byte >> 4) == 1 ? 2 : 1;
      if (output->oem_image_profile == 2)
        return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
      output->state.fte6600_oem_image = 1;
    }
  else
    output->state.fte6600_oem_image = 0;
  apply_area (chip, raw, version_byte, &output->geometry, &output->version);
  output->features = fte3600_ft93xx_features (chip, raw, output->version, output->foundry);
  if ((output->features & 1) != 0)
    {
      if (!ft93xx_read_word (&op, 0x1a8e, &word) ||
          !ft93xx_write_word (&op, 0x1a8e, (uint16_t) ((word & 0xfff8) | 2)))
        return error;
    }
  if (!serial_bytes (&op, chip, output->foundry, output->serial))
    return error;
  output->state.mode = 0xa0;
  output->state.configured = 0;
  if (device != NULL)
    {
      device->fdt.analog.fdt_configured = 0;
      device->fdt.armed_direction = 0;
      device->image.nav_ready = 0;
    }
  if (!ft93xx_write_word (&op, 0x1a84, 0xffff))
    return error;
  (void) fte3600_ft93xx_configuration (chip, output->version, &output->state);
  output->calibration_pending = 1;
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_startup (
  struct fte3600_ft93xx_preparation *output,
  const struct fte3600_ft93xx_io    *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  if (output == NULL || !valid_io (io))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  memset (output, 0, sizeof (*output));
  clear_diagnostics (diagnostics);
  return prepare_startup (output, io, diagnostics, NULL);
}

enum fte3600_ft93xx_status
fte3600_ft93xx_fdt_defaults (
  uint16_t chip_id, uint8_t foundry, uint8_t version,
  struct fte3600_ft93xx_fdt_state *fdt)
{
  uint8_t dac;

  if (fdt == NULL || foundry > 3)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  switch (chip_id)
    {
    case 0x9349: dac = 110;
      break;

    case 0x9363:
    case 0x9365: dac = 68;
      break;

    case 0x9372: dac = 65;
      break;

    case 0x9391:
    case 0x9392: dac = 122;
      break;

    case 0x9395: dac = foundry == 3 ? 120 : 112;
      break;

    case 0x9396: dac = 102;
      break;

    case 0x9397: dac = version == 0 ? 107 : 125;
      break;

    case 0x9398: dac = 106;
      break;

    default: return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
    }
  *fdt = (struct fte3600_ft93xx_fdt_state){dac, 0, 0, 0xaa};
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_fdt_configure (
  uint16_t chip_id, uint8_t foundry,
  struct fte3600_ft93xx_state *state,
  struct fte3600_ft93xx_fdt_state *fdt,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_diagnostics *diagnostics)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, diagnostics, &error};

  if (state == NULL || fdt == NULL || !valid_io (io) || foundry > 3 ||
      state->dac_polarity > 3 || state->subtract_baseline > 1 ||
      state->check_registers > 2 || fdt->fdt_configured > 1 || fdt->threshold_mode > 1)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (ft93xx_lookup_profile (chip_id) == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  clear_diagnostics (diagnostics);
  return ft93xx_configure_fdt (&op, chip_id, foundry, state, fdt, 700) ? FTE3600_FT93XX_OK : error;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_fdt_controller_defaults (
  uint16_t chip_id, uint8_t foundry, uint8_t version,
  struct fte3600_ft93xx_fdt_controller *controller)
{
  struct fte3600_ft93xx_fdt_controller next = {0};

  if (controller == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  enum fte3600_ft93xx_status status =
    fte3600_ft93xx_fdt_defaults (chip_id, foundry, version, &next.analog);
  if (status != FTE3600_FT93XX_OK)
    return status;
  next.default_dac = next.analog.fdt_dac;
  next.replacement = 700;
  next.max_dac = chip_id == 0x9363 || chip_id == 0x9365 || chip_id == 0x9372 ? 127 : 255;
  next.step = 6;
  next.margin = 20;
  *controller = next;
  return FTE3600_FT93XX_OK;
}

struct fdt_operation
{
  struct ft93xx_operation                wire;
  uint16_t                               chip;
  uint8_t                                foundry;
  struct fte3600_ft93xx_state           *state;
  struct fte3600_ft93xx_fdt_controller  *control;
  struct fte3600_ft93xx_fdt_diagnostics *diagnostics;
};

static int
fdt_prepare (const struct fdt_operation *op)
{
  uint8_t previous_idle_timeout = op->diagnostics == NULL ? 0 :
                                  op->diagnostics->transport.idle_unacknowledged;
  int result = ft93xx_configure_fdt (&op->wire, op->chip, op->foundry, op->state,
                                     &op->control->analog, op->control->replacement);

  if (op->diagnostics != NULL)
    op->diagnostics->transport.idle_unacknowledged |= previous_idle_timeout;
  return result;
}

static int
fdt_measure (const struct fdt_operation *op)
{
  uint16_t word;
  uint16_t status_or = 0;
  const unsigned attempts = op->state->fte6600_oem_fdt ? 1 : op->state->probe_wait_ready ? 3 : 5;
  const unsigned polls = !op->state->fte6600_oem_fdt && op->state->probe_wait_ready ? 80 : 5;

  if (!fdt_prepare (op))
    return 0;
  if (op->diagnostics != NULL)
    ++op->diagnostics->measurements;
  for (unsigned int attempt = 0; attempt < attempts; ++attempt)
    {
      if (!ft93xx_read_word (&op->wire, 0x1881, &word) ||
          (!(word & 2) && !ft93xx_write_word (&op->wire, 0x1881, (uint16_t) (word | 2))) ||
          !ft93xx_command (&op->wire, 0xc2))
        return 0;
      ft93xx_wait_ms (&op->wire, 1);
      if (!ft93xx_write_word (&op->wire, 0x1885, 1))
        return 0;
      for (unsigned int poll = 0; poll < polls; ++poll)
        {
          if (poll >= 5 && op->diagnostics != NULL)
            ++op->diagnostics->extra_readiness_polls;
          if (!ft93xx_read_word (&op->wire, 0x1a82, &word))
            return 0;
          status_or |= word;
          if (word & 8)
            return ft93xx_write_word (&op->wire, 0x1a84, 8);
          ft93xx_wait_ms (&op->wire, 1);
        }
    }
  if (op->diagnostics != NULL)
    {
      ++op->diagnostics->readiness_timeouts;
      op->diagnostics->transport.ready_unacknowledged = 1;
      op->diagnostics->timeout_status = word;
      op->diagnostics->timeout_status_or = status_or;
      op->diagnostics->timeout_dac = op->control->analog.fdt_dac;
      op->diagnostics->timeout_subtract_baseline = op->state->subtract_baseline;
      op->diagnostics->timeout_threshold_mode = op->control->analog.threshold_mode;
    }
  return !op->state->probe_wait_ready && !op->state->fte6600_oem_fdt;
}

static int
fdt_read (const struct fdt_operation *op, uint16_t values[4])
{
  return ft93xx_read_fdt_values (&op->wire, op->chip == 0x9363 ? 0xe8 : 0xb8, values);
}

static int
fdt_sample (const struct fdt_operation *op, uint16_t values[4])
{
  return fdt_measure (op) && fdt_read (op, values);
}

static int
fdt_valid_base (const uint16_t values[4])
{
  for (size_t i = 0; i < 4; ++i)
    if (values[i] < 500 || values[i] > 900)
      return 0;
  return 1;
}

/* Returns 1 for a crossing, 0 for a completed search failure, -1 for I/O. */
static int
fdt_search (const struct fdt_operation *op)
{
  struct fte3600_ft93xx_fdt_controller *c = op->control;
  uint16_t values[4], previous_average = 0;
  unsigned int lower = 0, upper = c->max_dac, previous_dac = 0;

  c->analog.threshold_mode = 1;
  c->damaged = 0;
  if (!c->dac_calibrated)
    c->analog.fdt_dac = c->default_dac;
  if (op->diagnostics != NULL)
    ++op->diagnostics->search_attempts;
  for (unsigned int iteration = 0; iteration < 51; ++iteration)
    {
      if (!fdt_sample (op, values))
        goto io_error;
      uint16_t sum = 0;
      for (size_t i = 0; i < 4; ++i)
        sum = (uint16_t) (sum + values[i]);
      unsigned int average = sum >> 2, current = c->analog.fdt_dac;
      if ((average <= 700 && previous_average > 700 && current + 1 == previous_dac) ||
          (average > 700 && previous_average <= 700 && current == previous_dac + 1))
        {
          c->analog.fdt_dac = (uint8_t) (average <= 700 ? previous_dac : current);
          c->dac_calibrated = 1;
          c->replacement = 0;
          if (!fdt_sample (op, values))
            goto io_error;
          sum = 0;
          int valid = 1;
          for (size_t i = 0; i < 4; ++i)
            {
              if (values[i] <= c->margin || values[i] > 1022)
                valid = 0;
              sum = (uint16_t) (sum + (uint16_t) (values[i] - c->margin));
            }
          c->replacement = valid ? (uint16_t) (sum >> 2) : 700;
          int difference = (int) c->analog.fdt_dac - c->default_dac;
          if (!op->state->subtract_baseline && (difference > 40 || difference < -40))
            c->damaged = 1;
          c->analog.threshold_mode = 0;
          return 1;
        }
      if (current == 0 || current > (unsigned int) c->max_dac - 1)
        break;
      previous_average = (uint16_t) average;
      previous_dac = current;
      if (average < 500)
        {
          if (current == upper)
            break;
          lower = current;
          c->analog.fdt_dac = (uint8_t) ((upper + current) / 2);
        }
      else if (average >= 901)
        {
          if (current == lower)
            break;
          upper = current;
          c->analog.fdt_dac = (uint8_t) ((lower + current) / 2);
        }
      else if (average > 700u + 2u * c->step)
        {
          c->analog.fdt_dac = (uint8_t) (current - (average - 700) / c->step);
        }
      else if (average + 2u * c->step < 700)
        {
          unsigned int next = current + (700 - average) / c->step;
          if (next >= c->max_dac)
            {
              c->analog.fdt_dac = (uint8_t) (c->max_dac - 1);
              if (!fdt_sample (op, values))
                goto io_error;
              break;
            }
          c->analog.fdt_dac = (uint8_t) next;
        }
      else if (average <= 700)
        {
          if (current + 1 >= c->max_dac)
            break;
          c->analog.fdt_dac = (uint8_t) (current + 1);
        }
      else
        {
          c->analog.fdt_dac = (uint8_t) (current - 1);
        }
    }
  c->analog.fdt_dac = c->default_dac;
  c->replacement = 700;
  if (!op->state->subtract_baseline)
    c->damaged = 1;
  c->analog.threshold_mode = 0;
  if (op->diagnostics != NULL)
    ++op->diagnostics->search_failures;
  return 0;
io_error:
  c->analog.threshold_mode = 0;
  return -1;
}

static void
store_fdt_baseline (struct fte3600_ft93xx_fdt_controller *controller,
                    const uint16_t values[4], unsigned int correction)
{
  uint8_t bytes[8];
  for (size_t i = 0; i < 4; ++i)
    {
      uint16_t value = (uint16_t) (values[i] - correction);
      controller->base_up[i] = controller->base_down[i] = value;
      bytes[2 * i] = (uint8_t) value;
      bytes[2 * i + 1] = (uint8_t) (value >> 8);
    }
  controller->base_up_checksum = controller->base_down_checksum = ft93xx_crc16 (bytes, 8);
}

/* Independent bounded search using the FTE6600 OEM thresholds and scan modes.
 * The vendor firmware uses two different search heuristics; this trial uses
 * a bracketed search and accepts only acknowledged manual FDT readings. */
static int
fte6600_fdt_find_dac (const struct fdt_operation *op)
{
  unsigned int lower = 1, upper = 250, dac = 92, selected = 0;
  int below_target = 0;
  struct fte3600_ft93xx_fdt_controller *control = op->control;

  control->analog.threshold_mode = 1;
  if (op->diagnostics != NULL)
    ++op->diagnostics->search_attempts;
  while (lower <= upper)
    {
      uint16_t samples[4];
      control->analog.fdt_dac = (uint8_t) dac;
      if (!fdt_sample (op, samples))
        return -1;
      unsigned int average = ((unsigned int) samples[0] + samples[1] + samples[2] + samples[3]) / 4;
      if (average == 512)
        return 1;
      if (average < 512)
        {
          below_target = 1;
          lower = dac + 1;
        }
      else
        {
          selected = dac;
          upper = dac - 1;
        }
      dac = lower + (upper >= lower ? (upper - lower) / 2 : 0);
    }
  if (!selected || !below_target)
    {
      if (op->diagnostics != NULL)
        ++op->diagnostics->search_failures;
      return 0;
    }
  control->analog.fdt_dac = (uint8_t) selected;
  return 1;
}

static enum fte3600_ft93xx_status
fte6600_fdt_baseline (const struct fdt_operation *op, unsigned int count)
{
  struct fte3600_ft93xx_fdt_controller *control = op->control;
  int found_dac = 0;

  op->state->subtract_baseline = 0;
  control->dac_calibrated = 0;
  for (unsigned int round = 0; round < 3; ++round)
    {
      if (op->diagnostics != NULL)
        ++op->diagnostics->baseline_rounds;
      int search = fte6600_fdt_find_dac (op);
      if (search < 0)
        return *op->wire.error;
      if (!search)
        continue;

      found_dac = 1;
      control->analog.threshold_mode = 0;
      uint16_t minima[4] = {1023, 1023, 1023, 1023};
      uint16_t previous[4] = {0};
      unsigned int stable = 0;
      for (unsigned int sample = 0; sample < count && stable < 3; ++sample)
        {
          uint16_t values[4];
          if (!fdt_sample (op, values))
            return *op->wire.error;
          int changed = 0;
          for (size_t i = 0; i < 4; ++i)
            {
              if (values[i] < minima[i])
                minima[i] = values[i];
              int delta = (int) values[i] - previous[i];
              changed |= delta < -5 || delta > 5;
              previous[i] = values[i];
            }
          stable = changed ? 1 : stable + 1;
        }
      int valid = 1;
      for (size_t i = 0; i < 4; ++i)
        valid &= minima[i] >= 300 && minima[i] <= 700;
      if (valid)
        {
          store_fdt_baseline (control, minima, 30);
          control->dac_calibrated = 1;
          if (op->diagnostics != NULL)
            op->diagnostics->baseline_valid = 1;
          return FTE3600_FT93XX_OK;
        }
    }
  return found_dac ? FTE3600_FT93XX_FDT_INVALID_BASE : FTE3600_FT93XX_FDT_SEARCH_FAILED;
}

static int
fdt_adjust (const struct fdt_operation *op, uint16_t values[4])
{
  uint16_t off[4], on[4];
  unsigned int correction = 0;

  op->state->subtract_baseline = 0;
  if (!fdt_sample (op, off))
    return 0;
  op->state->subtract_baseline = 1;
  if (!fdt_sample (op, on))
    return 0;
  for (size_t i = 0; i < 4; ++i)
    {
      uint16_t wrapped = (uint16_t) (off[i] - on[i]);
      int difference = wrapped > 32767 ? (int) wrapped - 65536 : wrapped;
      if ((int) values[i] <= difference + op->control->margin)
        {
          if (!fdt_sample (op, values))
            return 0;
          correction = 30;
          if (op->diagnostics != NULL)
            op->diagnostics->adjustment_fallback = 1;
          break;
        }
      values[i] = (uint16_t) ((int) values[i] - op->control->margin - difference);
    }
  store_fdt_baseline (op->control, values, correction);
  return 1;
}

static int
fdt_baseline (const struct fdt_operation *op, unsigned int count)
{
  uint16_t minima[4] = {0}, previous[4] = {0}, values[4];
  uint8_t stable = 0;

  for (unsigned int round = 0; round < 5; ++round)
    {
      if (op->diagnostics != NULL)
        ++op->diagnostics->baseline_rounds;
      op->state->subtract_baseline = 0;
      int result = fdt_search (op);
      if (result < 0)
        return 0;
      if (!result)
        continue;
      for (size_t i = 0; i < 4; ++i)
        minima[i] = 1023;
      for (unsigned int sample = 0; sample < count; ++sample)
        {
          if (!fdt_sample (op, values))
            return 0;
          stable = (uint8_t) (stable + 1);
          for (size_t i = 0; i < 4; ++i)
            {
              if (values[i] < minima[i])
                minima[i] = values[i];
              int difference = (int) values[i] - previous[i];
              if (sample != 0 && (difference > 5 || difference < -5))
                stable = 1;
              previous[i] = values[i];
            }
          if (stable > 2)
            break;
        }
      if (fdt_valid_base (minima))
        {
          if (op->diagnostics != NULL)
            op->diagnostics->baseline_valid = 1;
          break;
        }
    }
  return fdt_adjust (op, minima);
}

static int
fdt_write_base (const struct fdt_operation *op, const uint16_t values[8])
{
  /* Snapshot before the first callback, as the original frame construction did. */
  uint16_t baseline[8];

  memcpy (baseline, values, sizeof (baseline));
  return ft93xx_write_byte (&op->wire, 0x9a, 0x5a) &&
         ft93xx_write_fdt_baseline (&op->wire, op->chip == 0x9363 ? 0xe0 : 0xb0, baseline) &&
         ft93xx_write_byte (&op->wire, 0x9a, 0);
}

static int
fdt_arm (const struct fdt_operation *op, uint32_t features, unsigned int direction)
{
  uint16_t word;

  if (!fdt_prepare (op))
    return 0;
  if (op->state->fte6600_oem_fdt)
    {
      /* KUU 2.0.4.72 dispatches automatic Down/Up on status bits 1/2.
       * The shared FDT setup only enables bit 3 for manual scan completion. */
      const uint16_t contact_event = direction ? 0x0002 : 0x0004;
      if (!fdt_write_base (op, direction ? op->control->base_down : op->control->base_up) ||
          !ft93xx_read_word (&op->wire, 0x1881, &word) ||
          !ft93xx_write_word (&op->wire, 0x1881, (uint16_t) ((word & 0xff7c) | (direction ? 0x81 : 0))) ||
          !ft93xx_read_word (&op->wire, 0x1a83, &word) ||
          (!(word & contact_event) && !ft93xx_write_word (&op->wire, 0x1a83, (uint16_t) (word | contact_event))) ||
          !ft93xx_write_word (&op->wire, 0x1a84, 0x002f) ||
          !ft93xx_command (&op->wire, 0xc2))
        return 0;
      op->control->armed_direction = (uint8_t) direction;
      return 1;
    }
  if ((features & 2) && (!ft93xx_read_word (&op->wire, 0x1817, &word) ||
                         !ft93xx_write_word (&op->wire, 0x1817, (uint16_t) (word & 0xfffc)) ||
                         !ft93xx_write_word (&op->wire, 0x1889, 4)))
    return 0;
  if (!ft93xx_write_word (&op->wire, 0x1a84, 0x002f))
    return 0;
  op->control->armed_direction = (uint8_t) direction;
  if (!fdt_write_base (op, direction ? op->control->base_down : op->control->base_up) ||
      !ft93xx_read_word (&op->wire, 0x1881, &word) ||
      !ft93xx_write_word (&op->wire, 0x1881, (uint16_t) ((word & 0xff7c) | (direction ? 0x81 : 0))) ||
      !ft93xx_command (&op->wire, 0xc2))
    return 0;
  ft93xx_wait_ms (&op->wire, 1);
  return 1;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_fdt_run (
  uint16_t chip_id, uint8_t foundry, uint32_t features,
  struct fte3600_ft93xx_state *state,
  struct fte3600_ft93xx_fdt_controller *controller,
  enum fte3600_ft93xx_fdt_action action, unsigned int argument,
  uint16_t *values, size_t value_count,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_fdt_diagnostics *diagnostics)
{
  if (state == NULL || controller == NULL || !valid_io (io) || foundry > 3 ||
      action < FTE3600_FT93XX_FDT_MEASURE || action > FTE3600_FT93XX_FDT_STOP ||
      state->dac_polarity > 3 || state->subtract_baseline > 1 || state->configured > 1 ||
      state->check_registers > 2 || state->fte6600_oem_fdt > 1 ||
      (state->fte6600_oem_fdt && chip_id != 0x9391) || controller->analog.fdt_configured > 1 ||
      controller->analog.threshold_mode > 1 || controller->dac_calibrated > 1 ||
      controller->damaged > 1 || controller->armed_direction > 1 ||
      controller->step == 0 || controller->max_dac < 2 ||
      argument > (action == FTE3600_FT93XX_FDT_BASELINE ? 255u :
                  action == FTE3600_FT93XX_FDT_ARM ? 1u : 0u))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  size_t required = action == FTE3600_FT93XX_FDT_WRITE_BASE ? 8 :
                    action == FTE3600_FT93XX_FDT_READ || action == FTE3600_FT93XX_FDT_SAMPLE ||
                    action == FTE3600_FT93XX_FDT_VALIDATE_BASE || action == FTE3600_FT93XX_FDT_ADJUST_BASE ? 4 : 0;
  if (required != 0 && (values == NULL || value_count < required))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (ft93xx_lookup_profile (chip_id) == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  if (diagnostics != NULL)
    memset (diagnostics, 0, sizeof (*diagnostics));
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct fdt_operation op = {{io, diagnostics == NULL ? NULL : &diagnostics->transport, &error},
                             chip_id, foundry, state, controller, diagnostics};
  int result = 0;
  switch (action)
    {
    case FTE3600_FT93XX_FDT_MEASURE: result = fdt_measure (&op);
      break;

    case FTE3600_FT93XX_FDT_READ: result = fdt_read (&op, values);
      break;

    case FTE3600_FT93XX_FDT_SAMPLE: result = fdt_sample (&op, values);
      break;

    case FTE3600_FT93XX_FDT_SEARCH:
      result = fdt_search (&op);
      return result > 0 ? FTE3600_FT93XX_OK : result == 0 ? FTE3600_FT93XX_FDT_SEARCH_FAILED : error;

    case FTE3600_FT93XX_FDT_VALIDATE_BASE:
      return fdt_valid_base (values) ? FTE3600_FT93XX_OK : FTE3600_FT93XX_FDT_INVALID_BASE;

    case FTE3600_FT93XX_FDT_ADJUST_BASE: result = fdt_adjust (&op, values);
      break;

    case FTE3600_FT93XX_FDT_BASELINE:
      if (state->fte6600_oem_fdt)
        return fte6600_fdt_baseline (&op, argument);
      result = fdt_baseline (&op, argument);
      break;

    case FTE3600_FT93XX_FDT_WRITE_BASE: result = fdt_write_base (&op, values);
      break;

    case FTE3600_FT93XX_FDT_ARM: result = fdt_arm (&op, features, argument);
      break;

    case FTE3600_FT93XX_FDT_STOP: result = fdt_prepare (&op) && ft93xx_write_word (&op.wire, 0x1a84, 0x002f);
      break;
    }
  return result ? FTE3600_FT93XX_OK : error;
}

static uint16_t
navigation_rows (uint16_t chip)
{
  switch (chip)
    {
    case 0x9349: return 16;

    case 0x9363:
    case 0x9365: return 10;

    case 0x9372: return 7;

    case 0x9391:
    case 0x9392: return 25;

    case 0x9395:
    case 0x9397: return 22;

    case 0x9396: return 12;

    case 0x9398: return 18;

    default: return 0;
    }
}

enum fte3600_ft93xx_status
fte3600_ft93xx_navigation_geometry (
  uint16_t chip_id, struct fte3600_ft93xx_geometry *geometry)
{
  const struct ft93xx_profile *p = ft93xx_lookup_profile (chip_id);

  if (geometry == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (p == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  *geometry = (struct fte3600_ft93xx_geometry){p->width, navigation_rows (chip_id), 0};
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_image_controller_defaults (
  uint16_t chip_id, uint8_t version,
  struct fte3600_ft93xx_image_controller *controller)
{
  struct fte3600_ft93xx_state initial = {0};

  if (controller == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (ft93xx_lookup_profile (chip_id) == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  (void) fte3600_ft93xx_configuration (chip_id, version, &initial);
  *controller = (struct fte3600_ft93xx_image_controller){
    0, initial.dac, 0, 868,
    chip_id == 0x9363 || chip_id == 0x9365 || chip_id == 0x9372 ? 127 : 255,
    chip_id == 0x9363 || chip_id == 0x9372 ? 15 : 6, 0
  };
  return FTE3600_FT93XX_OK;
}

struct navigation_operation
{
  struct ft93xx_operation                  wire;
  const struct ft93xx_profile             *profile;
  uint16_t                                 raw, rows;
  size_t                                   samples;
  struct fte3600_ft93xx_state             *state;
  struct fte3600_ft93xx_image_controller  *control;
  uint16_t                                *pixels;
  struct fte3600_ft93xx_image_diagnostics *diagnostics;
};

static int
navigation_prepare (const struct navigation_operation *op, int configure_image)
{
  uint8_t previous_idle_timeout = op->diagnostics == NULL ? 0 :
                                  op->diagnostics->transport.idle_unacknowledged;
  int result = configure_image ? ft93xx_configure_image (&op->wire, op->profile, op->state, 0xa4) :
                                 ft93xx_idle (&op->wire, op->state->probe_wait_ready);

  if (op->diagnostics != NULL)
    op->diagnostics->transport.idle_unacknowledged |= previous_idle_timeout;
  return result;
}

static void
summarize_fifo_words (const uint8_t *payload, size_t samples,
                      struct fte3600_ft93xx_fifo_summary *summary)
{
  struct fte3600_ft93xx_fifo_summary result = {
    .words = (uint16_t) samples,
    .minimum = UINT16_MAX,
  };
  for (size_t i = 0; i < samples; i++)
    {
      uint16_t word = (uint16_t) (((unsigned int) payload[2 * i] << 8) | payload[2 * i + 1]);
      if (word < result.minimum)
        result.minimum = word;
      if (word > result.maximum)
        result.maximum = word;
      result.or_mask |= word;
      result.words_with_bits_10_11 += (word & 0x0c00) != 0;
      result.words_with_bits_0_1 += (word & 0x0003) != 0;
    }
  *summary = result;
}

static int
navigation_wait_image (const struct navigation_operation *op, uint8_t *mode, uint16_t *ready)
{
  *ready = 0;
  if (!navigation_prepare (op, 1) || !ft93xx_command (&op->wire, 0xc8))
    return 0;
  ft93xx_wait_ms (&op->wire, 1);
  const unsigned mode_polls = op->state->probe_wait_ready ? 15 : 10;
  for (unsigned int attempt = 0; attempt < mode_polls; ++attempt)
    {
      if (!ft93xx_read_byte (&op->wire, 0x80, mode))
        return 0;
      if (*mode == 0x58)
        break;
      if (op->state->probe_wait_ready && attempt >= 9)
        ft93xx_wait_ms (&op->wire, 1);
    }
  if (op->state->probe_wait_ready && *mode != 0x58)
    return 1;
  if (!ft93xx_write_word (&op->wire, 0x1800, (uint16_t) (op->profile->window | 1)))
    return 0;
  for (unsigned int poll = 0; poll < 5; ++poll)
    {
      if (!ft93xx_read_word (&op->wire, 0x1a82, ready))
        return 0;
      if (*ready & 0x20)
        return ft93xx_write_word (&op->wire, 0x1a84, *ready);
      ft93xx_wait_ms (&op->wire, 1);
    }
  return 1;
}

static int
navigation_capture (const struct navigation_operation *op,
                    struct fte3600_ft93xx_fifo_summary  *summary,
                    int                                *acknowledged)
{
  uint16_t word;
  uint8_t byte = 0;

  if (op->diagnostics != NULL)
    {
      ++op->diagnostics->captures;
      op->diagnostics->transport.raw_bytes_completed = 0;
    }
  if (!op->control->nav_ready)
    {
      if (!navigation_prepare (op, 0) || !ft93xx_read_word (&op->wire, 0x1808, &word) ||
          !ft93xx_write_word (&op->wire, 0x1808, (uint16_t) ((word & 0xc7ff) | 0x0800)) ||
          !ft93xx_write_byte (&op->wire, 0x9a, 0x5a))
        return 0;
      for (unsigned int row = 0; row < op->rows; ++row)
        {
          int narrow = op->profile->id == 0x9363 || op->profile->id == 0x9365;
          uint16_t address = (uint16_t) (narrow ? 0xc2 + 3 * row : 0xc1 + 2 * row);
          uint16_t bits = row == 0 ? 7 : op->profile->id > 0x9390 ? 3 : 4;
          if (!ft93xx_read_word (&op->wire, address, &word) ||
              !ft93xx_write_word (&op->wire, address, (uint16_t) ((word & 0xffc0) | bits)))
            return 0;
        }
      op->control->nav_ready = 1;
      if (!ft93xx_write_byte (&op->wire, 0x9a, 0))
        return 0;
    }
  for (unsigned int attempt = 0; ; ++attempt)
    {
      if (!navigation_wait_image (op, &byte, &word))
        return 0;
      if (!op->state->probe_wait_ready || (byte == 0x58 && (word & 0x20)) || attempt == 31)
        break;
      if (op->diagnostics != NULL)
        ++op->diagnostics->capture_retries;
      ft93xx_wait_ms (&op->wire, 10);
    }
  if (byte != 0x58 && op->diagnostics != NULL)
    {
      if (op->diagnostics->mode_timeouts == 0)
        op->diagnostics->first_mode_timeout_reply = byte;
      ++op->diagnostics->mode_timeouts;
      op->diagnostics->transport.mode_unacknowledged = 1;
    }
  if (!(word & 0x20) && op->diagnostics != NULL &&
      (!op->state->probe_wait_ready || byte == 0x58))
    {
      if (op->diagnostics->readiness_timeouts == 0)
        op->diagnostics->first_readiness_timeout_reply = word;
      ++op->diagnostics->readiness_timeouts;
      op->diagnostics->transport.ready_unacknowledged = 1;
    }
  if (op->diagnostics != NULL)
    {
      op->diagnostics->last_mode_reply = byte;
      op->diagnostics->last_readiness_reply = word;
    }
  if (acknowledged != NULL)
    *acknowledged = byte == 0x58 && (word & 0x20) != 0;
  if (op->state->probe_wait_ready && (byte != 0x58 || !(word & 0x20)))
    return 0;
  if (!ft93xx_read_fifo (&op->wire, (uint8_t *) op->pixels, 2 * op->samples))
    return 0;
  if (summary != NULL)
    summarize_fifo_words ((const uint8_t *) op->pixels, op->samples, summary);
  if (!decode_samples ((uint8_t *) op->pixels, op->samples, op->raw, 0x0ffc, op->control->probe_ft9769_low10))
    {
      if (op->diagnostics != NULL)
        op->diagnostics->low10_format_mismatch = 1;
      return 0;
    }
  return ft93xx_write_word (&op->wire, 0x1a84, 0x20);
}

static uint16_t
navigation_statistic (const struct navigation_operation *op, unsigned int mode)
{
  uint16_t histogram[1024] = {0};
  size_t count = 0;
  unsigned int border = op->profile->id == 0x9349 ? 2 : 1;
  size_t rows = mode ? op->rows : op->profile->height;
  size_t begin = mode ? 0 : border;

  for (size_t row = begin; row < rows - begin; ++row)
    {
      for (size_t column = begin; column < op->profile->width - begin; ++column)
        {
          unsigned int bin = op->pixels[row * op->profile->width + column] >> 2;
          if (bin > 1023)
            bin = 1023;
          ++histogram[bin];
          ++count;
        }
    }
  size_t cumulative = 0;
  for (unsigned int bin = 0; bin < 1024; ++bin)
    {
      cumulative += histogram[bin];
      if (cumulative > count / 2)
        return (uint16_t) bin;
    }
  return 1023;
}

static void
navigation_tails (const struct navigation_operation *op, uint16_t *left, uint16_t *right)
{
  *left = *right = 0;
  for (size_t i = 0; i < op->samples; ++i)
    {
      if (op->pixels[i] < 1200)
        ++*left;
      if (op->pixels[i] > 4012)
        ++*right;
    }
}

static int
navigation_refine (const struct navigation_operation *op)
{
  uint16_t left, right;

  navigation_tails (op, &left, &right);
  if (!((left < 20 && right > 20) || (left > 20 && right < 20)))
    return 1;
  unsigned int previous_total = (unsigned int) left + right;
  uint8_t previous_dac = op->state->dac;
  op->state->dac = (uint8_t) (previous_dac + (left > 20 ? 1 : -1));
  if (op->diagnostics != NULL)
    ++op->diagnostics->refinement_captures;
  if (!navigation_capture (op, NULL, NULL))
    return 0;
  navigation_tails (op, &left, &right);
  if ((unsigned int) left + right < previous_total)
    op->control->statistic = navigation_statistic (op, 1);
  else
    op->state->dac = previous_dac;
  return 1;
}

/* Return 1 crossing success, 0 completed failure, -1 local transport/CRC error. */
static int
navigation_search (const struct navigation_operation *op)
{
  struct fte3600_ft93xx_image_controller *c = op->control;

  if (op->diagnostics != NULL)
    ++op->diagnostics->search_attempts;
  if (!c->initialized)
    {
      c->initialized = 1;
      op->state->dac = c->default_dac;
    }
  unsigned int previous_dac = op->state->dac, previous_statistic = 0;
  unsigned int lower = 0, upper = c->max_dac;
  int below_target = -1, above_target = c->max_dac + 1;
  int previous_acknowledged = !c->probe_ft9769_low10;
  if (op->state->dac < 5 || op->state->dac > c->max_dac - 5)
    op->state->dac = c->default_dac;
  for (unsigned int iteration = 0; iteration < 50; ++iteration)
    {
      struct fte3600_ft93xx_image_diagnostics *d = op->diagnostics;
      struct fte3600_ft93xx_image_trace_entry *entry = NULL;
      if (d != NULL && d->trace_count < FTE3600_FT93XX_IMAGE_TRACE_CAPACITY)
        entry = &d->trace[d->trace_count];
      int acknowledged;
      if (!navigation_capture (op, entry == NULL ? NULL : &entry->fifo, &acknowledged))
        return -1;
      unsigned int median = navigation_statistic (op, 1), current = op->state->dac;
      if (entry != NULL)
        {
          entry->median_bin = (uint16_t) median;
          entry->readiness_reply = d->last_readiness_reply;
          entry->search = (uint8_t) d->search_attempts;
          entry->step = (uint8_t) (iteration + 1);
          entry->dac = (uint8_t) current;
          entry->mode_reply = d->last_mode_reply;
          d->trace_count++;
        }
      if (c->probe_ft9769_low10 && !acknowledged)
        {
          previous_acknowledged = 0;
          continue;
        }
      if (previous_acknowledged && median <= 868 && previous_statistic > 868 &&
          current + 1 == previous_dac)
        {
          op->state->dac = (uint8_t) previous_dac;
          c->statistic = (uint16_t) previous_statistic;
          if (!navigation_capture (op, NULL, NULL) || !navigation_refine (op))
            return -1;
          return 1;
        }
      if (previous_acknowledged && median > 868 && previous_statistic <= 868 &&
          current == previous_dac + 1)
        {
          c->statistic = (uint16_t) median;
          return navigation_refine (op) ? 1 : -1;
        }
      if (iteration == 49)
        break;
      previous_dac = current;
      previous_statistic = median;
      previous_acknowledged = 1;
      if (c->probe_ft9769_low10)
        {
          int dac = (int) current;
          if (median <= 868)
            {
              if (dac > below_target)
                below_target = dac;
              if (dac >= above_target)
                above_target = c->max_dac + 1;
            }
          else
            {
              if (dac < above_target)
                above_target = dac;
              if (dac <= below_target)
                below_target = -1;
            }
          /* Keep acknowledged bounds across non-adjacent samples. Confirm the
           * crossing on consecutive captures once the bounds are adjacent. */
          if (below_target >= 0 && above_target <= c->max_dac)
            {
              op->state->dac = (uint8_t) (above_target - below_target == 1 ?
                                        (dac == below_target ? above_target : below_target) :
                                        (below_target + above_target) / 2);
              continue;
            }
        }
      uint8_t next;
      int increasing = 0;
      if (median < 500)
        {
          if (current == upper)
            break;
          lower = current;
          next = (uint8_t) ((upper + current) / 2);
        }
      else if (median > 1000)
        {
          if (current == lower)
            break;
          upper = current;
          next = (uint8_t) ((lower + current) / 2);
        }
      else if (median > 868u + 2u * c->step)
        {
          next = (uint8_t) (current - (median - 868) / c->step);
        }
      else if (median + 2u * c->step < 868)
        {
          next = (uint8_t) (current + (868 - median) / c->step);
          increasing = 1;
        }
      else if (median <= 868)
        {
          next = (uint8_t) (current + 1);
          increasing = 1;
        }
      else
        {
          next = (uint8_t) (current - 1);
        }
      if (increasing && next >= c->max_dac)
        {
          op->state->dac = (uint8_t) (c->max_dac - 5);
          if (!navigation_capture (op, NULL, NULL))
            return -1;
          c->statistic = navigation_statistic (op, 1);
          if (!navigation_refine (op))
            return -1;
          break;
        }
      op->state->dac = next;
    }
  op->state->dac = c->default_dac;
  if (op->diagnostics != NULL)
    ++op->diagnostics->search_failures;
  return 0;
}

static void
accumulate_transport (struct fte3600_ft93xx_diagnostics *,
                      const struct fte3600_ft93xx_diagnostics *);

/* The OEM uses the inner 38x194 pixels of its 40x196 visible frame. */
static uint16_t
fte6600_image_median (const uint16_t *pixels)
{
  uint16_t histogram[1024] = {0};
  for (size_t row = 1; row < 195; ++row)
    for (size_t column = 1; column < 39; ++column)
      ++histogram[pixels[row * 40 + column] >> 2];

  unsigned int cumulative = 0;
  for (uint16_t bin = 0; bin < 1024; ++bin)
    {
      cumulative += histogram[bin];
      if (cumulative > 3686)
        return bin;
    }
  return 1023;
}

/* Reproduce the image mode, sample scaling, and target of the OEM type-0
 * path with an independent bounded search. Keep the C8 and fixed +5 DAC
 * behavior of the FTE3600 reference in its existing path. */
static enum fte3600_ft93xx_status
fte6600_image_baseline (struct fte3600_ft93xx_state *state,
                        struct fte3600_ft93xx_image_controller *controller,
                        uint16_t *pixels, size_t capacity,
                        const struct fte3600_ft93xx_io *io,
                        struct fte3600_ft93xx_image_diagnostics *diagnostics)
{
  const struct fte3600_ft93xx_geometry geometry = {40, 196, 4};
  const size_t frame_bytes = 40 * 200 * sizeof (*pixels);
  if (capacity < frame_bytes / sizeof (*pixels))
    return FTE3600_FT93XX_INVALID_ARGUMENT;

  unsigned int lower = 1, upper = 254, dac = 92, selected = 0, selected_median = 0;
  int at_or_below_target = 0;
  if (diagnostics != NULL)
    ++diagnostics->search_attempts;
  while (lower <= upper)
    {
      struct fte3600_ft93xx_diagnostics capture = {0};
      state->dac = (uint8_t) dac;
      enum fte3600_ft93xx_status status =
        fte3600_ft93xx_capture_fte6600 (&geometry, state, (uint8_t *) pixels, frame_bytes, io, &capture);
      if (diagnostics != NULL)
        {
          ++diagnostics->captures;
          diagnostics->last_mode_reply = capture.image_mode_reply;
          diagnostics->last_readiness_reply = capture.image_ready_reply;
          if (capture.mode_unacknowledged && !diagnostics->mode_timeouts)
            diagnostics->first_mode_timeout_reply = capture.image_mode_reply;
          if (capture.ready_unacknowledged && !diagnostics->readiness_timeouts)
            diagnostics->first_readiness_timeout_reply = capture.image_ready_reply;
          diagnostics->mode_timeouts += capture.mode_unacknowledged;
          diagnostics->readiness_timeouts += capture.ready_unacknowledged;
          diagnostics->transport.raw_bytes_completed = capture.raw_bytes_completed;
          accumulate_transport (&diagnostics->transport, &capture);
        }
      if (status != FTE3600_FT93XX_OK)
        return status;
      unsigned int median = fte6600_image_median (pixels);
      if (median <= 512)
        {
          lower = dac + 1;
          at_or_below_target = 1;
        }
      else
        {
          upper = dac - 1;
          selected = dac;
          selected_median = median;
        }
      dac = lower + (upper >= lower ? (upper - lower) / 2 : 0);
    }
  if (!at_or_below_target || !selected || selected_median >= 1000)
    {
      if (diagnostics != NULL)
        ++diagnostics->search_failures;
      return FTE3600_FT93XX_IMAGE_SEARCH_FAILED;
    }
  state->dac = (uint8_t) selected;
  controller->statistic = (uint16_t) selected_median;
  if (diagnostics != NULL)
    diagnostics->oem_median = (uint16_t) selected_median;
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_image_cal_run (
  uint16_t chip_id, uint16_t raw_id,
  struct fte3600_ft93xx_state *state,
  struct fte3600_ft93xx_image_controller *controller,
  enum fte3600_ft93xx_image_action action, unsigned int mode,
  uint16_t *pixels, size_t capacity,
  struct fte3600_ft93xx_image_result *result,
  const struct fte3600_ft93xx_io *io,
  struct fte3600_ft93xx_image_diagnostics *diagnostics)
{
  const struct ft93xx_profile *p = ft93xx_lookup_profile (chip_id);

  if (!valid_state (state) || controller == NULL || !valid_io (io) || pixels == NULL || result == NULL ||
      controller->nav_ready > 1 || controller->initialized > 1 || controller->max_dac < 5 ||
      controller->step == 0 || action < FTE3600_FT93XX_IMAGE_CAPTURE || action > FTE3600_FT93XX_IMAGE_BASELINE ||
      mode > 1 || (action != FTE3600_FT93XX_IMAGE_STATISTIC && mode != 1))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (p == NULL)
    return FTE3600_FT93XX_UNSUPPORTED_DEVICE;
  if (controller->probe_ft9769_low10 &&
      (controller->probe_ft9769_low10 != 1 || chip_id != 0x9391 || raw_id != 0x9391))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  uint16_t rows = navigation_rows (chip_id);
  size_t samples = (size_t) p->width * rows;
  size_t needed = action == FTE3600_FT93XX_IMAGE_STATISTIC && mode == 0 ? (size_t) p->width * p->height : samples;
  if (capacity < needed)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  if (diagnostics != NULL)
    memset (diagnostics, 0, sizeof (*diagnostics));
  if (state->fte6600_oem_image)
    {
      if (chip_id != 0x9391 || raw_id != 0x9391 || action != FTE3600_FT93XX_IMAGE_BASELINE)
        return FTE3600_FT93XX_INVALID_ARGUMENT;
      return fte6600_image_baseline (state, controller, pixels, capacity, io, diagnostics);
    }
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct navigation_operation op = {{io, diagnostics == NULL ? NULL : &diagnostics->transport, &error},
                                    p, raw_id, rows, samples, state, controller, pixels, diagnostics};
  int completed;
  switch (action)
    {
    case FTE3600_FT93XX_IMAGE_CAPTURE:
      return navigation_capture (&op, NULL, NULL) ? FTE3600_FT93XX_OK : error;

    case FTE3600_FT93XX_IMAGE_STATISTIC:
      result->statistic = navigation_statistic (&op, mode);
      return FTE3600_FT93XX_OK;

    case FTE3600_FT93XX_IMAGE_TAILS:
      navigation_tails (&op, &result->left, &result->right);
      return FTE3600_FT93XX_OK;

    case FTE3600_FT93XX_IMAGE_REFINE:
      return navigation_refine (&op) ? FTE3600_FT93XX_OK : error;

    case FTE3600_FT93XX_IMAGE_SEARCH:
      completed = navigation_search (&op);
      return completed < 0 ? error : completed ? FTE3600_FT93XX_OK : FTE3600_FT93XX_IMAGE_SEARCH_FAILED;

    case FTE3600_FT93XX_IMAGE_BASELINE:
      for (unsigned int attempt = 0; attempt < 5; ++attempt)
        {
          state->subtract_baseline = 0;
          completed = navigation_search (&op);
          if (completed < 0)
            return error;
          if (completed)
            {
              state->dac = (uint8_t) (state->dac + 5);
              break;
            }
        }
      state->subtract_baseline = 1;
      return FTE3600_FT93XX_OK;
    }
  return FTE3600_FT93XX_INVALID_ARGUMENT;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_device_defaults (
  struct fte3600_ft93xx_device *device)
{
  if (device == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  memset (device, 0, sizeof (*device));
  device->fdt.analog.threshold_cached = 0xaa;
  return FTE3600_FT93XX_OK;
}

static void
accumulate_transport (struct fte3600_ft93xx_diagnostics       *total,
                      const struct fte3600_ft93xx_diagnostics *part)
{
  total->failed_attempts += part->failed_attempts;
  total->exhausted_transactions += part->exhausted_transactions;
  if (part->failed_attempts)
    total->last_failure = part->last_failure;
  total->idle_unacknowledged |= part->idle_unacknowledged;
  total->mode_unacknowledged |= part->mode_unacknowledged;
  total->ready_unacknowledged |= part->ready_unacknowledged;
  total->voltage_unacknowledged |= part->voltage_unacknowledged;
  total->spi_mode_unacknowledged |= part->spi_mode_unacknowledged;
}

static void
startup_checkpoint (const struct fte3600_ft93xx_startup_observer *observer,
                    enum fte3600_ft93xx_startup_phase phase, const struct fte3600_ft93xx_device *device)
{
  if (observer != NULL && observer->phase != NULL)
    observer->phase (observer->context, phase, device);
}

enum fte3600_ft93xx_status
fte3600_ft93xx_full_startup (
  struct fte3600_ft93xx_device *device, uint16_t *pixels, size_t capacity,
  const struct fte3600_ft93xx_io *io,
  const struct fte3600_ft93xx_startup_observer *observer,
  struct fte3600_ft93xx_startup_diagnostics *diagnostics)
{
  if (device == NULL || pixels == NULL || capacity < FTE3600_FT93XX_STARTUP_SAMPLES ||
      !valid_io (io) || device->preparation.state.check_registers > 2 ||
      device->fdt.analog.threshold_mode > 1 || device->fdt.dac_calibrated > 1 ||
      device->fdt.damaged > 1 || device->image.initialized > 1 ||
      device->fte6600_oem_fdt > 1 || device->fte6600_oem_image > 1 ||
      (device->fte6600_oem_image && (!device->fte6600_oem_fdt || device->image.probe_ft9769_low10)))
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  struct fte3600_ft93xx_startup_diagnostics local = {0};
  struct fte3600_ft93xx_startup_diagnostics *d = diagnostics == NULL ? &local : diagnostics;
  memset (d, 0, sizeof (*d));
  struct fte3600_ft93xx_preparation *p = &device->preparation;
  struct fte3600_ft93xx_state retained = p->state;
  memset (p, 0, sizeof (*p));
  p->state = retained;
  enum fte3600_ft93xx_status status = prepare_startup (p, io, &d->preparation, device);
  d->oem_image_profile = p->oem_image_profile;
  accumulate_transport (&d->transport, &d->preparation);
  if (status != FTE3600_FT93XX_OK)
    return status;

  /* Assign only fields owned by the per-profile defaults. In particular,
   * preserve threshold cache, calibration flags and complete baseline arrays. */
  struct fte3600_ft93xx_fdt_controller fdt_defaults;
  struct fte3600_ft93xx_image_controller image_defaults;
  uint16_t chip = p->identity.chip_id, raw = p->identity.raw_id;
  (void) fte3600_ft93xx_fdt_controller_defaults (chip, p->foundry, p->version, &fdt_defaults);
  (void) fte3600_ft93xx_image_controller_defaults (chip, p->version, &image_defaults);
  device->fdt.analog.fdt_dac = fdt_defaults.analog.fdt_dac;
  device->fdt.default_dac = fdt_defaults.default_dac;
  device->fdt.replacement = fdt_defaults.replacement;
  device->fdt.max_dac = fdt_defaults.max_dac;
  device->fdt.step = fdt_defaults.step;
  device->fdt.margin = fdt_defaults.margin;
  device->image.default_dac = image_defaults.default_dac;
  device->image.statistic = image_defaults.statistic;
  device->image.max_dac = image_defaults.max_dac;
  device->image.step = image_defaults.step;

  startup_checkpoint (observer, FTE3600_FT93XX_STARTUP_FDT_BASELINE, device);
  status = fte3600_ft93xx_fdt_run (chip, p->foundry, p->features, &p->state, &device->fdt,
                                   FTE3600_FT93XX_FDT_BASELINE, 10, NULL, 0, io, &d->fdt);
  accumulate_transport (&d->transport, &d->fdt.transport);
  if (status != FTE3600_FT93XX_OK)
    return status;

  startup_checkpoint (observer, FTE3600_FT93XX_STARTUP_IMAGE_BASELINE, device);
  struct fte3600_ft93xx_image_result result = {0};
  status = fte3600_ft93xx_image_cal_run (chip, raw, &p->state, &device->image,
                                         FTE3600_FT93XX_IMAGE_BASELINE, 1, pixels, capacity, &result, io, &d->image);
  accumulate_transport (&d->transport, &d->image.transport);
  d->transport.raw_bytes_completed = d->image.transport.raw_bytes_completed;
  if (status != FTE3600_FT93XX_OK)
    return status;

  startup_checkpoint (observer, FTE3600_FT93XX_STARTUP_AUTOMATIC_ARM, device);
  status = fte3600_ft93xx_fdt_run (chip, p->foundry, p->features, &p->state, &device->fdt,
                                   FTE3600_FT93XX_FDT_ARM, 1, NULL, 0, io, &d->arm);
  accumulate_transport (&d->transport, &d->arm.transport);
  if (status != FTE3600_FT93XX_OK)
    return status;
  device->final.startup_fdt_dac = device->fdt.analog.fdt_dac;
  device->final.saved_chip_id = chip;
  device->final.saved_width = p->geometry.width;
  device->final.saved_height = p->geometry.height;
  device->image.initialized = 0;
  device->fdt.dac_calibrated = 0;
  p->calibration_pending = 0;
  d->completed = 1;
  startup_checkpoint (observer, FTE3600_FT93XX_STARTUP_FINALIZE, device);
  return FTE3600_FT93XX_OK;
}

static uint32_t
recovery_spi (void *context, uint8_t *buffer, size_t length)
{
  const struct fte3600_recovery_io *io = context;
  uint8_t tx[FTE3600_FT93XX_MAX_TRANSFER];

  if (length > sizeof (tx))
    return UINT32_C (0x80000000);
  memcpy (tx, buffer, length);
  return io->spi (io->context, tx, buffer, length) == 0 ? 0 : UINT32_C (0x80000000);
}

static void
recovery_wait (void *context, uint32_t milliseconds)
{
  const struct fte3600_recovery_io *io = context;

  io->wait_ms (io->context, milliseconds);
}

enum fte3600_ft93xx_status
fte3600_ft93xx_io_from_recovery (
  const struct fte3600_recovery_io *recovery,
  struct fte3600_ft93xx_io         *output)
{
  if (recovery == NULL || recovery->spi == NULL || recovery->wait_ms == NULL ||
      output == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  output->context = (void *) recovery;
  output->spi = recovery_spi;
  output->wait_ms = recovery_wait;
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_fdt_pending (const struct fte3600_ft93xx_io *io, unsigned fte6600_oem, int *pending)
{
  uint16_t word;

  if (pending == NULL)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  const enum fte3600_ft93xx_status status = fte3600_ft93xx_event_status (io, &word);
  if (status != FTE3600_FT93XX_OK)
    return status;
  /* The OEM arm waits for automatic Down. Preserve the legacy FT9769
   * pending check, which treats bit 3 as a hint for raw-array capture. */
  *pending = (word & (fte6600_oem ? 0x0002 : 0x0008)) != 0;
  return FTE3600_FT93XX_OK;
}

enum fte3600_ft93xx_status
fte3600_ft93xx_event_status (const struct fte3600_ft93xx_io *io, uint16_t *value)
{
  enum fte3600_ft93xx_status error = FTE3600_FT93XX_TRANSPORT_ERROR;
  struct ft93xx_operation op = {io, NULL, &error};
  if (!valid_io (io) || !value)
    return FTE3600_FT93XX_INVALID_ARGUMENT;
  return ft93xx_read_word (&op, 0x1a82, value) ? FTE3600_FT93XX_OK : error;
}
