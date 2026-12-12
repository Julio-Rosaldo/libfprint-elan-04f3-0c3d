/*
 * Driver for ELAN press-type (touch) fingerprint sensors
 * Copyright (C) 2026 Filip Spanne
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
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#define FP_COMPONENT "elanpress"

#include "drivers_api.h"
#include "elanpress.h"
#include "elanpress-match.h"

static const guint8 cmd_led_on[ELANPRESS_CMD_LEN] = {0x40, 0x31};
static const guint8 cmd_get_image[ELANPRESS_CMD_LEN] = {0x00, 0x09};
static const guint8 cmd_stop[ELANPRESS_CMD_LEN] = {0x00, 0x0b};
static const guint8 cmd_get_sensor_dim[ELANPRESS_CMD_LEN] = {0x00, 0x0c};

struct _FpiDeviceElanPress
{
  FpDevice        parent;

  unsigned short  frame_width;
  unsigned short  frame_height;

  /* raw background frame (no finger), rotated to row-major */
  unsigned short *background;

  /* most recent frame polled from the sensor, not yet classified as a
   * touch or a clear reading */
  unsigned short *last_frame;

  /* rotated raw frames of the touch being captured */
  GSList         *frames;
  int             num_frames;

  /* hold capture off until the sensor has read clear for a while, so that
   * one finger left resting cannot stand in for several separate presses.
   * It carries over from one action to the next: a touch is imaged as soon
   * as it settles, well before the finger lifts, so without it a verify
   * retried after a no-match would image the same resting finger again
   * rather than wait for the next press. */
  gboolean        wait_for_finger_off;
  guint           finger_off_frames;
  /* monotonic microseconds when the lift wait started, or 0 if it has not */
  gint64          finger_off_since;

  /* consecutive clear polls while waiting for a press, used to decide when
   * the background frame is worth retaking, and the request to do so */
  guint           idle_frames;
  gboolean        bg_refresh;

  /* covering frames in a row, and when the current full press began.
   * The picture kept is the best one seen during that press, not
   * whichever frame happens to be last. */
  guint           good_frames;
  gint64          good_since;
  unsigned short *best_raw;
  gint            best_score;

  /* fullest frame of the press in progress, including one that has not
   * covered the whole pad yet. touch_since is the first poll of this press. */
  gint64          touch_since;
  unsigned short *partial_raw;
  double          partial_coverage;
  double          scored_coverage;

  /* the frame just read is a finger that was already down at open, so the
   * next poll must classify it instead of asking the sensor again */
  gboolean        replay_frame;

  /* running totals for the current verify/identify: one accumulated score
   * per gallery print (a single entry when verifying), summed over the
   * presses sampled so far and averaged when the decision is reported */
  int             match_sample;
  int             match_retries;
  gdouble        *score_sums;
  guint           num_score_sums;

  /* processed images collected during enrollment */
  GPtrArray      *enroll_images;
  int             enroll_stage;

  /* how far above the background a pixel must sit to count as covered;
   * from the id table's driver_data, set when the device is opened */
  unsigned int    touch_pixel_delta;
};

G_DEFINE_TYPE (FpiDeviceElanPress, fpi_device_elanpress, FP_TYPE_DEVICE);

/* === image processing === */

static unsigned int
elanpress_frame_size (FpiDeviceElanPress *self)
{
  return (unsigned int) self->frame_width * self->frame_height;
}

static gdouble
elanpress_frame_mean (const unsigned short *frame, unsigned int size)
{
  gint64 sum = 0;

  for (unsigned int i = 0; i < size; i++)
    sum += frame[i];

  return (gdouble) sum / size;
}

/* Darkest empty frame seen by this process. A later open, such as the lock
 * screen retrying while the finger is still down, uses it instead of
 * photographing the finger and calling that the background. */
static unsigned short *elanpress_empty = NULL;
static unsigned int elanpress_empty_n = 0;

static void
elanpress_remember_empty (const unsigned short *frame, unsigned int size)
{
  gsize bytes = (gsize) size * sizeof (unsigned short);

  if (elanpress_empty_n != size)
    {
      g_free (elanpress_empty);
      elanpress_empty = g_malloc (bytes);
      elanpress_empty_n = size;
    }

  memcpy (elanpress_empty, frame, bytes);
}

static guint8 *
elanpress_process_touch (FpiDeviceElanPress *self)
{
  return elanpress_process_frames (self->frames, self->num_frames,
                                   self->background,
                                   elanpress_frame_size (self));
}

/* === print (de)serialization === */

static void
elanpress_print_set_data (FpiDeviceElanPress *self, FpPrint *print,
                          GPtrArray *images)
{
  GVariantBuilder images_builder = G_VARIANT_BUILDER_INIT (G_VARIANT_TYPE ("aay"));
  GVariant *fpi_data;

  for (guint i = 0; i < images->len; i++)
    g_variant_builder_add_value (
      &images_builder,
      g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE,
                                 g_ptr_array_index (images, i),
                                 elanpress_frame_size (self),
                                 sizeof (guint8)));

  fpi_data = g_variant_new ("(qqqaay)",
                            (guint16) ELANPRESS_PRINT_VERSION,
                            (guint16) self->frame_width,
                            (guint16) self->frame_height,
                            &images_builder);

  fpi_print_set_type (print, FPI_PRINT_RAW);
  g_object_set (print, "fpi-data", fpi_data, NULL);
}

/* returns the stored images or NULL if the print is not usable */
static GPtrArray *
elanpress_print_get_images (FpiDeviceElanPress *self, FpPrint *print)
{
  g_autoptr(GVariant) fpi_data = NULL;
  g_autoptr(GVariant) images_v = NULL;
  GPtrArray *images;
  guint16 version = 0, width = 0, height = 0;
  gsize n_images;

  g_object_get (print, "fpi-data", &fpi_data, NULL);
  if (!fpi_data || !g_variant_check_format_string (fpi_data, "(qqq@aay)", FALSE))
    return NULL;

  g_variant_get (fpi_data, "(qqq@aay)", &version, &width, &height, &images_v);
  if (version != ELANPRESS_PRINT_VERSION ||
      width != self->frame_width || height != self->frame_height)
    return NULL;

  n_images = g_variant_n_children (images_v);
  if (n_images == 0)
    return NULL;

  images = g_ptr_array_new_full (n_images, g_free);
  for (gsize i = 0; i < n_images; i++)
    {
      g_autoptr(GVariant) img_v = g_variant_get_child_value (images_v, i);
      gsize len = 0;
      gconstpointer data = g_variant_get_fixed_array (img_v, &len, sizeof (guint8));

      if (len != elanpress_frame_size (self))
        {
          g_ptr_array_unref (images);
          return NULL;
        }
      g_ptr_array_add (images, g_memdup2 (data, len));
    }

  return images;
}

/* the most keypoint pairs the probe shares with any one image of the print,
 * or -1 if the print is unusable */
static gint
elanpress_match_print (FpiDeviceElanPress *self, const ElanpressFeatures *probe,
                       FpPrint *print)
{
  g_autoptr(GPtrArray) images = elanpress_print_get_images (self, print);
  gint best = -1;

  if (!images)
    return -1;

  for (guint i = 0; i < images->len; i++)
    {
      g_autoptr(ElanpressFeatures) enrolled =
        elanpress_image_features (g_ptr_array_index (images, i),
                                  self->frame_width, self->frame_height);
      guint pairs = elanpress_match_features (probe, enrolled);

      fp_dbg ("  enrolled image %u/%u: %u pairs", i + 1, images->len, pairs);
      best = MAX (best, (gint) pairs);
      /* one confident hit is enough; spare the remaining comparisons */
      if (best >= ELANPRESS_MATCH_MIN_PAIRS)
        break;
    }

  return best;
}

/* === USB helpers === */

static void
elanpress_reset_capture (FpiDeviceElanPress *self)
{
  g_slist_free_full (g_steal_pointer (&self->frames), g_free);
  self->num_frames = 0;
  self->idle_frames = 0;
  self->good_frames = 0;
  self->good_since = 0;
  self->best_score = -1;
  g_clear_pointer (&self->best_raw, g_free);
  self->touch_since = 0;
  self->partial_coverage = 0;
  self->scored_coverage = -1;
  g_clear_pointer (&self->partial_raw, g_free);
  self->replay_frame = FALSE;
  self->bg_refresh = FALSE;
  g_clear_pointer (&self->last_frame, g_free);
}

static void
elanpress_send_cmd (FpiSsm *ssm, FpDevice *dev, const guint8 *cmd)
{
  FpiUsbTransfer *transfer = fpi_usb_transfer_new (dev);

  transfer->ssm = ssm;
  transfer->short_is_error = TRUE;
  fpi_usb_transfer_fill_bulk_full (transfer, ELANPRESS_EP_CMD_OUT,
                                   (guint8 *) cmd, ELANPRESS_CMD_LEN, NULL);
  fpi_usb_transfer_submit (transfer, ELANPRESS_CMD_TIMEOUT,
                           fpi_device_get_cancellable (dev),
                           fpi_ssm_usb_transfer_cb, NULL);
}

static void
elanpress_read (FpiSsm *ssm, FpDevice *dev, guint8 ep, gsize len,
                guint timeout, FpiUsbTransferCallback callback)
{
  FpiUsbTransfer *transfer = fpi_usb_transfer_new (dev);

  transfer->ssm = ssm;
  transfer->short_is_error = TRUE;
  fpi_usb_transfer_fill_bulk (transfer, ep, len);
  fpi_usb_transfer_submit (transfer, timeout,
                           fpi_device_get_cancellable (dev),
                           callback, NULL);
}

/* Score one raw frame against the prints already stored for this action.
 * Verify and identify use the enrolled finger. Enrollment, after the first
 * press, uses the presses kept so far. Returns -1 when the frame is not
 * worth scoring. */
static gint
elanpress_score_raw (FpiDeviceElanPress *self, FpDevice *dev,
                     unsigned short *raw)
{
  unsigned int size = elanpress_frame_size (self);
  GSList *one = g_slist_prepend (NULL, raw);
  guint8 *img = elanpress_process_frames (one, 1, self->background, size);
  g_autoptr(ElanpressFeatures) features = NULL;
  FpiDeviceAction action;
  gint best = -1;
  gdouble quality;

  g_slist_free (one);
  if (!img)
    {
      fp_dbg ("score: frame processing returned no image");
      return -1;
    }
  quality = elanpress_image_quality (img, size);
  if (quality < ELANPRESS_MIN_QUALITY_STDDEV)
    {
      fp_dbg ("score: image quality %.1f below minimum %.1f",
              quality, ELANPRESS_MIN_QUALITY_STDDEV);
      g_free (img);
      return -1;
    }

  features = elanpress_image_features (img, self->frame_width, self->frame_height);
  g_free (img);
  if (!features)
    return -1;

  action = fpi_device_get_current_action (dev);
  fp_dbg ("score: action %d, %u keypoints, %u enrolled image(s)",
          action, features ? features->n : 0,
          self->enroll_images ? self->enroll_images->len : 0);
  if (action == FPI_DEVICE_ACTION_VERIFY)
    {
      FpPrint *print = NULL;

      fpi_device_get_verify_data (dev, &print);
      best = elanpress_match_print (self, features, print);
    }
  else if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      GPtrArray *gallery = NULL;

      fpi_device_get_identify_data (dev, &gallery);
      if (gallery)
        {
          for (guint i = 0; i < gallery->len; i++)
            {
              gint c = elanpress_match_print (self, features,
                                              g_ptr_array_index (gallery, i));

              best = MAX (best, c);
            }
        }
    }
  else if (self->enroll_images)
    {
      for (guint i = 0; i < self->enroll_images->len; i++)
        {
          g_autoptr(ElanpressFeatures) saved =
            elanpress_image_features (g_ptr_array_index (self->enroll_images, i),
                                      self->frame_width, self->frame_height);
          guint pairs = elanpress_match_features (features, saved);

          best = MAX (best, (gint) pairs);
        }
    }

  return best;
}

/* === touch capture state machine === */

/* Finger presence is inferred from the image rather than polled with
 * cmd_pre_scan: that command's status byte reports correctly once per
 * power-up and then answers "finger present" forever, which left capture
 * spinning in its wait-for-lift loop until the operation timed out, with
 * only a full power cycle to clear it. Comparing each frame against a
 * background taken with the sensor clear tells presence apart without it. */

enum capture_states {
  CAPTURE_LED_ON,
  CAPTURE_BG_REQUEST,
  CAPTURE_BG_READ,
  CAPTURE_POLL_REQUEST,
  CAPTURE_POLL_READ,
  CAPTURE_NUM_STATES,
};

static void
elanpress_frame_cb (FpiUsbTransfer *transfer, FpDevice *dev,
                    gpointer user_data, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  unsigned short *frame;

  if (error)
    {
      fpi_ssm_mark_failed (transfer->ssm, error);
      return;
    }

  frame = g_malloc (elanpress_frame_size (self) * sizeof (short));
  elanpress_rotate_frame (transfer->buffer, frame,
                          self->frame_width, self->frame_height);

  if (fpi_ssm_get_cur_state (transfer->ssm) == CAPTURE_BG_READ)
    {
      unsigned int size = elanpress_frame_size (self);

      self->bg_refresh = FALSE;

      if (!self->background)
        {
          if (elanpress_empty && elanpress_empty_n == size &&
              elanpress_frame_mean (frame, size) >=
              elanpress_frame_mean (elanpress_empty, size) + ELANPRESS_BG_DARKER_THAN)
            {
              /* The reader was opened again while the finger was still down.
               * Keep the saved empty frame so the contact stays visible,
               * then let the poll below take a settled frame of it. A single
               * raw frame from this moment is often the finger landing. */
              self->background = g_memdup2 (elanpress_empty,
                                            size * sizeof (unsigned short));
              g_free (frame);
              fp_dbg ("finger already down, reading a settled frame");
            }
          else
            {
              self->background = frame;
              elanpress_remember_empty (frame, size);
              fp_dbg ("captured background frame");
            }
        }
      else if (elanpress_frame_mean (frame, size) <=
               elanpress_frame_mean (self->background, size))
        {
          g_free (self->background);
          self->background = frame;
          elanpress_remember_empty (frame, size);
          fp_dbg ("background refreshed");
        }
      else
        {
          /* a finger only ever adds brightness, so a brighter candidate
           * means something was resting on the sensor. Adopting it would
           * write that finger into the reference and hide it for good. */
          fp_dbg ("background candidate brighter than current, keeping it");
          g_free (frame);
        }
    }
  else
    {
      g_free (self->last_frame);
      self->last_frame = frame;
    }

  fpi_ssm_next_state (transfer->ssm);
}

static void
capture_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  gsize frame_bytes = elanpress_frame_size (self) * 2;
  ElanpressTouchStats stats = { 0, 0 };
  gboolean has_touch;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case CAPTURE_LED_ON:
      elanpress_send_cmd (ssm, dev, cmd_led_on);
      break;

    case CAPTURE_BG_REQUEST:
      if (self->background && !self->bg_refresh)
        {
          fpi_ssm_jump_to_state (ssm, CAPTURE_POLL_REQUEST);
          break;
        }
      elanpress_send_cmd (ssm, dev, cmd_get_image);
      break;

    case CAPTURE_BG_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_IMG_IN, frame_bytes,
                      ELANPRESS_FRAME_TIMEOUT, elanpress_frame_cb);
      break;

    case CAPTURE_POLL_REQUEST:
      if (self->replay_frame)
        {
          self->replay_frame = FALSE;
          fpi_ssm_jump_to_state (ssm, CAPTURE_NUM_STATES);
          break;
        }
      if (!self->wait_for_finger_off)
        fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NEEDED);
      elanpress_send_cmd (ssm, dev, cmd_get_image);
      break;

    case CAPTURE_POLL_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_IMG_IN, frame_bytes,
                      ELANPRESS_FRAME_TIMEOUT, elanpress_frame_cb);
      break;

    default:
      /* after a frame: classify it and decide what the touch needs next */
      if (self->background && self->last_frame)
        {
          unsigned int size = elanpress_frame_size (self);

          if (elanpress_frame_mean (self->last_frame, size) + ELANPRESS_BG_DARKER_THAN
              <= elanpress_frame_mean (self->background, size))
            {
              g_free (self->background);
              self->background = g_memdup2 (self->last_frame,
                                            size * sizeof (unsigned short));
              elanpress_remember_empty (self->background, size);
              self->good_frames = 0;
              self->good_since = 0;
              self->idle_frames = 0;
              fp_dbg ("background replaced with a darker frame");
            }
        }

      has_touch = elanpress_frame_has_touch (self->last_frame,
                                             self->background,
                                             elanpress_frame_size (self),
                                             self->touch_pixel_delta,
                                             &stats);

      fp_dbg ("poll: %s (coverage %.1f%%, mean delta %.0f)",
              has_touch ? "touch" : "clear",
              stats.coverage * 100, stats.mean_delta);

      if (self->wait_for_finger_off)
        {
          gint64 now = g_get_monotonic_time ();
          FpiDeviceAction action = fpi_device_get_current_action (dev);
          gboolean retry_due = FALSE;

          if (self->finger_off_since == 0)
            self->finger_off_since = now;

          /* Verify must not sit here until pam_fprintd gives up. A real
           * lift still ends the wait early. Past half a second, read again. */
          if (action != FPI_DEVICE_ACTION_ENROLL &&
              now - self->finger_off_since >= (gint64) ELANPRESS_RETRY_MS * 1000)
            retry_due = TRUE;

          if (!retry_due)
            {
              g_clear_pointer (&self->last_frame, g_free);
              if (stats.coverage > ELANPRESS_FINGER_OFF_MAX_COVERAGE)
                {
                  self->finger_off_frames = 0;
                }
              else if (++self->finger_off_frames >= ELANPRESS_FINGER_OFF_FRAMES)
                {
                  fp_dbg ("sensor clear, ready for the next press");
                  self->wait_for_finger_off = FALSE;
                  self->finger_off_frames = 0;
                  self->finger_off_since = 0;
                  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NEEDED);
                }
              fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_POLL_REQUEST,
                                             ELANPRESS_IDLE_POLL_INTERVAL_MS);
              break;
            }

          fp_dbg ("next read after %d ms", ELANPRESS_RETRY_MS);
          self->wait_for_finger_off = FALSE;
          self->finger_off_frames = 0;
          self->finger_off_since = 0;
        }

      if (has_touch)
        {
          FpiDeviceAction action = fpi_device_get_current_action (dev);
          gboolean enroll = action == FPI_DEVICE_ACTION_ENROLL;
          gboolean full = stats.coverage >= ELANPRESS_ACCEPT_COVERAGE;
          gsize frame_shorts = elanpress_frame_size (self);
          gint64 now_touch = g_get_monotonic_time ();
          gboolean partial_ready;

          fpi_device_report_finger_status (dev,
                                           FP_FINGER_STATUS_NEEDED |
                                           FP_FINGER_STATUS_PRESENT);

          if (self->touch_since == 0)
            self->touch_since = now_touch;
          if (!self->partial_raw || stats.coverage >= self->partial_coverage)
            {
              g_free (self->partial_raw);
              self->partial_raw = g_memdup2 (self->last_frame,
                                             frame_shorts * sizeof (unsigned short));
              self->partial_coverage = stats.coverage;
            }

          /* Enrollment keeps the full-pad rule. Verify uses a press that
           * has covered most of the pad for a short hold, so a finger that
           * sits at 60-80% still produces a verdict. */
          partial_ready = !enroll &&
                          self->partial_coverage >= ELANPRESS_PARTIAL_COVERAGE &&
                          now_touch - self->touch_since >=
                          (gint64) ELANPRESS_PARTIAL_MS * 1000;

          fp_dbg ("capture gate: action %d enroll %d coverage %.1f%% full %d "
                  "partial-ready %d touch-age %" G_GINT64_FORMAT " ms "
                  "best-score %d frames %d",
                  action, enroll, stats.coverage * 100.0, full, partial_ready,
                  (now_touch - self->touch_since) / 1000,
                  self->best_score, self->num_frames);

          if (!full && !partial_ready)
            {
              if (enroll)
                {
                  self->good_frames = 0;
                  self->good_since = 0;
                }
              fp_dbg ("touch covers %.1f%%, waiting for a full press",
                      stats.coverage * 100.0);
              g_clear_pointer (&self->last_frame, g_free);
              fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_POLL_REQUEST,
                                             ELANPRESS_IDLE_POLL_INTERVAL_MS);
              break;
            }

          if (!full)
            {
              fp_dbg ("partial press covers %.1f%%, reading it",
                      self->partial_coverage * 100.0);
              g_free (self->last_frame);
              self->last_frame = g_memdup2 (self->partial_raw,
                                            frame_shorts * sizeof (unsigned short));
            }

          if (self->good_since == 0)
            self->good_since = now_touch;

          /* Score this frame now. The last frame of a hold was often a worse
           * picture than an earlier one from the same press, and that last
           * picture is what got compared to the saved finger. A verify
           * rescores when the pad is fuller than the frame already scored,
           * and once more when the hold ends. Walking the gallery on every
           * poll is what made the reader feel late. */
          {
            gboolean settled = now_touch - self->good_since >=
                               (gint64) ELANPRESS_SETTLE_MS * 1000;
            gboolean worth_score = enroll || self->best_score < 0 || settled ||
                                   self->partial_coverage > self->scored_coverage + 0.02;
            gint score = self->best_score;

            if (worth_score)
              {
                score = elanpress_score_raw (self, dev, self->last_frame);
                self->scored_coverage = self->partial_coverage;
              }

            fp_dbg ("capture decision: score %d best %d settled %d "
                    "worth-score %d age %" G_GINT64_FORMAT " ms",
                    score, self->best_score, settled, worth_score,
                    (now_touch - self->good_since) / 1000);

            /* Equal scores keep the later frame. Otherwise the first frame
             * that merely fails to match (score 0) is frozen in, and that
             * frame is the finger still landing. */
            if (worth_score &&
                (score > self->best_score ||
                 (score >= 0 && score == self->best_score)))
              {
                g_free (self->best_raw);
                self->best_raw = g_memdup2 (self->last_frame,
                                            frame_shorts * sizeof (unsigned short));
                self->best_score = score;
                fp_dbg ("best picture so far: %d pairs", score);
              }

            /* A picture that already matches is used at once. Otherwise the
             * best picture of this press is used when the hold ends. */
            if (self->best_score < ELANPRESS_MATCH_MIN_PAIRS && !settled)
              {
                self->good_frames++;
                g_clear_pointer (&self->last_frame, g_free);
                fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_POLL_REQUEST,
                                               ELANPRESS_IDLE_POLL_INTERVAL_MS);
                break;
              }
          }

          fp_dbg ("using picture with %d pairs", self->best_score);
          self->good_frames = 0;
          self->good_since = 0;
          self->touch_since = 0;
          self->partial_coverage = 0;
          self->scored_coverage = -1;
          g_clear_pointer (&self->partial_raw, g_free);
          if (!self->best_raw)
            self->best_raw = g_steal_pointer (&self->last_frame);
          g_clear_pointer (&self->last_frame, g_free);

          self->frames = g_slist_prepend (self->frames,
                                          g_steal_pointer (&self->best_raw));
          self->num_frames++;
          self->idle_frames = 0;

          if (self->num_frames >= ELANPRESS_MAX_FRAMES)
            fpi_ssm_mark_completed (ssm);
          else
            fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_POLL_REQUEST,
                                           ELANPRESS_POLL_INTERVAL_MS);
          break;
        }

      g_clear_pointer (&self->last_frame, g_free);

      if (self->num_frames > 0)
        {
          /* finger lifted before ELANPRESS_MAX_FRAMES: use what there is */
          fp_dbg ("touch complete, %d frames", self->num_frames);
          fpi_ssm_mark_completed (ssm);
        }
      else if (fpi_device_get_current_action (dev) != FPI_DEVICE_ACTION_ENROLL &&
               (self->best_raw ||
                (self->partial_raw &&
                 self->partial_coverage >= ELANPRESS_PARTIAL_COVERAGE)))
        {
          /* The finger left before the hold finished. Keep this press and
           * end the verify, instead of forgetting it and waiting forever. */
          if (!self->best_raw)
            {
              self->best_raw = g_steal_pointer (&self->partial_raw);
              self->best_score = elanpress_score_raw (self, dev, self->best_raw);
              fp_dbg ("finger lifted at %.1f%%, scored %d pairs",
                      self->partial_coverage * 100.0, self->best_score);
            }
          else
            {
              fp_dbg ("finger lifted, using picture with %d pairs",
                      self->best_score);
            }

          self->good_frames = 0;
          self->good_since = 0;
          self->touch_since = 0;
          self->partial_coverage = 0;
          self->scored_coverage = -1;
          g_clear_pointer (&self->partial_raw, g_free);
          self->frames = g_slist_prepend (self->frames,
                                          g_steal_pointer (&self->best_raw));
          self->num_frames++;
          self->idle_frames = 0;
          fpi_ssm_mark_completed (ssm);
        }
      else
        {
          /* The finger left before a frame was accepted. Forget that
           * press, or the next one can store its picture. */
          g_clear_pointer (&self->best_raw, g_free);
          self->best_score = -1;
          self->good_frames = 0;
          self->good_since = 0;
          self->touch_since = 0;
          self->partial_coverage = 0;
          self->scored_coverage = -1;
          g_clear_pointer (&self->partial_raw, g_free);

          if (++self->idle_frames >= ELANPRESS_BG_REFRESH_FRAMES)
            {
              fp_dbg ("sensor clear for %u polls, retaking the background",
                      self->idle_frames);
              self->idle_frames = 0;
              self->bg_refresh = TRUE;
              fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_BG_REQUEST,
                                             ELANPRESS_IDLE_POLL_INTERVAL_MS);
              break;
            }

          fpi_ssm_jump_to_state_delayed (ssm, CAPTURE_POLL_REQUEST,
                                         ELANPRESS_IDLE_POLL_INTERVAL_MS);
        }
      break;
    }
}

static void
elanpress_capture_touch (FpiDeviceElanPress *self, FpiSsmCompletedCallback done)
{
  FpiSsm *ssm;

  elanpress_reset_capture (self);
  /* one extra state acts as the post-frame decision point */
  ssm = fpi_ssm_new (FP_DEVICE (self), capture_run_state,
                     CAPTURE_NUM_STATES + 1);
  fpi_ssm_start (ssm, done);
}

/* === stop helper: turn the sensor off after an action === */

static void
elanpress_send_stop (FpDevice *dev)
{
  g_autoptr(FpiUsbTransfer) transfer = fpi_usb_transfer_new (dev);
  g_autoptr(GError) error = NULL;

  fpi_usb_transfer_fill_bulk_full (transfer, ELANPRESS_EP_CMD_OUT,
                                   (guint8 *) cmd_stop, ELANPRESS_CMD_LEN,
                                   NULL);
  if (!fpi_usb_transfer_submit_sync (transfer, ELANPRESS_CMD_TIMEOUT, &error))
    fp_warn ("failed to send stop command: %s", error->message);
}

/* === enroll === */

static void
elanpress_enroll_touch_done (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  FpPrint *print = NULL;
  guint8 *image;

  fp_dbg ("enroll callback: error %s, frames %d, stage %d/%d",
          error ? error->message : "none", self->num_frames,
          self->enroll_stage, ELANPRESS_ENROLL_STAGES);
  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);

  if (error)
    {
      elanpress_send_stop (dev);
      fpi_device_enroll_complete (dev, NULL, error);
      return;
    }

  image = elanpress_process_touch (self);
  fp_dbg ("enroll processing: image %s from %d frame(s)",
          image ? "produced" : "NULL", self->num_frames);
  elanpress_reset_capture (self);

  if (image)
    {
      gdouble quality = elanpress_image_quality (image,
                                                 elanpress_frame_size (self));

      fp_dbg ("enroll quality: %.1f (minimum %.1f)",
              quality, ELANPRESS_MIN_QUALITY_STDDEV);

      /* A light or partial press yields an image that correlates weakly
       * against everything, so storing one both loses a stage and drags the
       * template towards matching anyone. Ask for the press again instead. */
      if (quality < ELANPRESS_MIN_QUALITY_STDDEV)
        {
          fp_dbg ("touch too low-contrast to enroll (std-dev %.1f < %.1f)",
                  quality, ELANPRESS_MIN_QUALITY_STDDEV);
          g_clear_pointer (&image, g_free);
        }
    }

  /* each stage has to be its own press, not a continuation of this one */
  self->wait_for_finger_off = TRUE;
  self->finger_off_frames = 0;
  self->finger_off_since = g_get_monotonic_time ();

  if (!image)
    {
      fpi_device_enroll_progress (dev, self->enroll_stage, NULL,
                                  fpi_device_retry_new (FP_DEVICE_RETRY_GENERAL));
      elanpress_capture_touch (self, elanpress_enroll_touch_done);
      return;
    }

  if (self->enroll_images->len > 0)
    {
      g_autoptr(ElanpressFeatures) probe =
        elanpress_image_features (image, self->frame_width, self->frame_height);
      gint agree = 0;

      for (guint i = 0; i < self->enroll_images->len; i++)
        {
          g_autoptr(ElanpressFeatures) saved =
            elanpress_image_features (g_ptr_array_index (self->enroll_images, i),
                                      self->frame_width, self->frame_height);
          gint pairs = elanpress_match_features (probe, saved);

          agree = MAX (agree, pairs);
        }

      /* Logged only. Rejecting a press that scored under the match line
       * never finished: a second press of this finger scored 0-3 against
       * the one just stored, so the enrollment sat there refusing the
       * finger. Different presses cover different strips of a very small
       * pad; verify accepts a press that overlaps any one of them. */
      fp_dbg ("enroll press agrees by %d pairs", agree);
    }

  g_ptr_array_add (self->enroll_images, image);
  self->enroll_stage++;
  fp_dbg ("enroll accepted: stage %d/%d, stored images %u",
          self->enroll_stage, ELANPRESS_ENROLL_STAGES,
          self->enroll_images->len);
  fpi_device_enroll_progress (dev, self->enroll_stage, NULL, NULL);

  if (self->enroll_stage < ELANPRESS_ENROLL_STAGES)
    {
      elanpress_capture_touch (self, elanpress_enroll_touch_done);
      return;
    }

  elanpress_send_stop (dev);

  fpi_device_get_enroll_data (dev, &print);
  elanpress_print_set_data (self, print, self->enroll_images);
  g_clear_pointer (&self->enroll_images, g_ptr_array_unref);

  fpi_device_enroll_complete (dev, g_object_ref (print), NULL);
}

static void
elanpress_enroll (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);

  self->enroll_stage = 0;
  self->finger_off_frames = 0;
  g_clear_pointer (&self->enroll_images, g_ptr_array_unref);
  self->enroll_images = g_ptr_array_new_with_free_func (g_free);

  elanpress_capture_touch (self, elanpress_enroll_touch_done);
}

/* === verify and identify === */

static void
elanpress_match_cleanup (FpiDeviceElanPress *self)
{
  g_clear_pointer (&self->score_sums, g_free);
  self->num_score_sums = 0;
}

/* one running total per candidate print, allocated on the first press */
static gboolean
elanpress_match_alloc_sums (FpiDeviceElanPress *self, guint n)
{
  if (n == 0)
    return FALSE;

  if (!self->score_sums)
    {
      self->score_sums = g_new0 (gdouble, n);
      self->num_score_sums = n;
    }

  return self->num_score_sums == n;
}

/* decide on the mean score across the presses that were sampled */
static void
elanpress_match_report (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  FpPrint *matched_print = NULL;
  gdouble best_mean = -1.0;
  guint best_index = 0;
  gboolean matched;

  elanpress_send_stop (dev);

  for (guint i = 0; i < self->num_score_sums; i++)
    {
      gdouble mean = self->score_sums[i] / self->match_sample;

      if (mean > best_mean)
        {
          best_mean = mean;
          best_index = i;
        }
    }

  matched = self->match_sample > 0 && best_mean >= ELANPRESS_MATCH_MIN_PAIRS;

  fp_dbg ("%s on the mean of %d press(es): %.1f pairs (threshold %d)",
          matched ? "MATCH" : "no match", self->match_sample,
          best_mean, ELANPRESS_MATCH_MIN_PAIRS);

  elanpress_match_cleanup (self);

  if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      GPtrArray *gallery = NULL;

      fpi_device_get_identify_data (dev, &gallery);
      if (matched && gallery && best_index < gallery->len)
        matched_print = g_ptr_array_index (gallery, best_index);

      fpi_device_identify_report (dev, matched_print, NULL, NULL);
      fpi_device_identify_complete (dev, NULL);
    }
  else
    {
      fpi_device_verify_report (dev,
                                matched ? FPI_MATCH_SUCCESS : FPI_MATCH_FAIL,
                                NULL, NULL);
      fpi_device_verify_complete (dev, NULL);
    }
}

/* give up after too many presses that yielded nothing to score */
static void
elanpress_match_report_retry (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  GError *retry = fpi_device_retry_new (FP_DEVICE_RETRY_GENERAL);

  elanpress_match_cleanup (self);
  elanpress_send_stop (dev);

  if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      fpi_device_identify_report (dev, NULL, NULL, retry);
      fpi_device_identify_complete (dev, NULL);
    }
  else
    {
      fpi_device_verify_report (dev, FPI_MATCH_ERROR, NULL, retry);
      fpi_device_verify_complete (dev, NULL);
    }
}

static void
elanpress_match_touch_done (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  g_autofree guint8 *probe = NULL;
  g_autoptr(ElanpressFeatures) features = NULL;
  int probe_frames = self->num_frames;
  gdouble quality = 0.0;
  gint press_best = -1;

  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);

  if (error)
    {
      elanpress_match_cleanup (self);
      elanpress_send_stop (dev);
      if (action == FPI_DEVICE_ACTION_IDENTIFY)
        fpi_device_identify_complete (dev, error);
      else
        fpi_device_verify_complete (dev, error);
      return;
    }

  probe = elanpress_process_touch (self);
  elanpress_reset_capture (self);

  if (probe)
    {
      quality = elanpress_image_quality (probe, elanpress_frame_size (self));

      /* too little ridge detail to say anything about whose finger this is */
      if (quality < ELANPRESS_MIN_QUALITY_STDDEV)
        {
          fp_dbg ("press too low-contrast to score (std-dev %.1f < %.1f)",
                  quality, ELANPRESS_MIN_QUALITY_STDDEV);
          g_clear_pointer (&probe, g_free);
        }
    }

  /* whatever happens next needs its own press */
  self->wait_for_finger_off = TRUE;
  self->finger_off_frames = 0;
  self->finger_off_since = g_get_monotonic_time ();

  if (!probe)
    {
      /* a press that produced nothing is not evidence either way, so ask
       * again rather than averaging it in */
      if (self->match_retries < ELANPRESS_MATCH_MAX_RETRIES)
        {
          self->match_retries++;
          fp_dbg ("unusable press, asking again (retry %d of %d)",
                  self->match_retries, ELANPRESS_MATCH_MAX_RETRIES);
          elanpress_capture_touch (self, elanpress_match_touch_done);
          return;
        }

      elanpress_match_report_retry (dev);
      return;
    }

  features = elanpress_image_features (probe, self->frame_width,
                                       self->frame_height);

  if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      GPtrArray *gallery = NULL;

      fpi_device_get_identify_data (dev, &gallery);

      if (!elanpress_match_alloc_sums (self, gallery ? gallery->len : 0))
        {
          elanpress_match_cleanup (self);
          elanpress_send_stop (dev);
          fpi_device_identify_report (dev, NULL, NULL, NULL);
          fpi_device_identify_complete (dev, NULL);
          return;
        }

      for (guint i = 0; i < gallery->len; i++)
        {
          FpPrint *print = g_ptr_array_index (gallery, i);
          gint c = elanpress_match_print (self, features, print);

          /* an unusable stored print scores below zero; clamp so it simply
           * never wins instead of dragging its own running total down */
          self->score_sums[i] += MAX (c, 0);
          press_best = MAX (press_best, c);
        }
    }
  else
    {
      FpPrint *print = NULL;
      gint c;

      fpi_device_get_verify_data (dev, &print);
      c = elanpress_match_print (self, features, print);

      /* the stored print itself is unusable; more presses cannot help */
      if (c < 0)
        {
          elanpress_match_cleanup (self);
          elanpress_send_stop (dev);
          fpi_device_verify_complete (dev,
                                      fpi_device_error_new (FP_DEVICE_ERROR_DATA_INVALID));
          return;
        }

      if (!elanpress_match_alloc_sums (self, 1))
        {
          elanpress_match_cleanup (self);
          elanpress_send_stop (dev);
          fpi_device_verify_complete (dev,
                                      fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
          return;
        }

      self->score_sums[0] += c;
      press_best = c;
    }

  self->match_sample++;

  fp_dbg ("press %d of %d: %d pairs from %d frame(s), %u keypoints, std-dev %.1f",
          self->match_sample, ELANPRESS_MATCH_SAMPLES, press_best,
          probe_frames, features->n, quality);

  if (self->match_sample < ELANPRESS_MATCH_SAMPLES)
    {
      elanpress_capture_touch (self, elanpress_match_touch_done);
      return;
    }

  elanpress_match_report (dev);
}

static void
elanpress_identify_verify (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);

  self->match_sample = 0;
  self->match_retries = 0;
  self->finger_off_frames = 0;
  elanpress_match_cleanup (self);

  elanpress_capture_touch (self, elanpress_match_touch_done);
}

/* === open and close === */

enum open_states {
  OPEN_GET_DIM_SEND,
  OPEN_GET_DIM_READ,
  OPEN_NUM_STATES,
};

static void
elanpress_dim_cb (FpiUsbTransfer *transfer, FpDevice *dev,
                  gpointer user_data, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);

  if (error)
    {
      fpi_ssm_mark_failed (transfer->ssm, error);
      return;
    }

  /* raw frames are column-major: byte 0 is the column height, byte 2 the
   * number of columns (see the elan driver) */
  self->frame_height = transfer->buffer[0];
  self->frame_width = transfer->buffer[2];

  /* work around sensors returning the sizes as zero-based index rather
   * than the number of pixels (same quirk as the elan driver) */
  if ((self->frame_width % 2 == 1) && (self->frame_height % 2 == 1))
    {
      self->frame_width++;
      self->frame_height++;
    }
  fp_dbg ("sensor dimensions, WxH: %dx%d", self->frame_width,
          self->frame_height);

  if (self->frame_width < 50 || self->frame_height < 20)
    {
      fpi_ssm_mark_failed (transfer->ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Unexpected sensor dimensions %dx%d",
                                                     self->frame_width,
                                                     self->frame_height));
      return;
    }

  fpi_ssm_next_state (transfer->ssm);
}

static void
open_run_state (FpiSsm *ssm, FpDevice *dev)
{
  switch (fpi_ssm_get_cur_state (ssm))
    {
    case OPEN_GET_DIM_SEND:
      elanpress_send_cmd (ssm, dev, cmd_get_sensor_dim);
      break;

    case OPEN_GET_DIM_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_CMD_IN, 4,
                      ELANPRESS_CMD_TIMEOUT, elanpress_dim_cb);
      break;
    }
}

static void
open_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  fpi_device_open_complete (dev, error);
}

static void
elanpress_open (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  GError *error = NULL;

  /* a finger already on the sensor when the device is opened is the press
   * the user meant for it, so it is imaged rather than waited out */
  self->wait_for_finger_off = FALSE;

  self->touch_pixel_delta =
    (fpi_device_get_driver_data (dev) & ELANPRESS_0C3D)
      ? ELANPRESS_TOUCH_PIXEL_DELTA_WEAK
      : ELANPRESS_TOUCH_PIXEL_DELTA;

  if (!g_usb_device_claim_interface (fpi_device_get_usb_device (dev),
                                     0, 0, &error))
    {
      fpi_device_open_complete (dev, error);
      return;
    }

  fpi_ssm_start (fpi_ssm_new (dev, open_run_state, OPEN_NUM_STATES),
                 open_complete);
}

static void
elanpress_close (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  GError *error = NULL;

  elanpress_reset_capture (self);
  elanpress_match_cleanup (self);
  g_clear_pointer (&self->background, g_free);
  g_clear_pointer (&self->enroll_images, g_ptr_array_unref);

  g_usb_device_release_interface (fpi_device_get_usb_device (dev),
                                  0, 0, &error);
  fpi_device_close_complete (dev, error);
}

static void
elanpress_cancel (FpDevice *dev)
{
  /* in-flight transfers are submitted with the action's cancellable, so
   * they fail on their own; nothing device-side to do here */
}

static void
fpi_device_elanpress_init (FpiDeviceElanPress *self)
{
  self->touch_pixel_delta = ELANPRESS_TOUCH_PIXEL_DELTA;
}

static void
fpi_device_elanpress_class_init (FpiDeviceElanPressClass *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);

  dev_class->id = "elanpress";
  dev_class->full_name = "ElanTech press-type fingerprint sensor";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = elanpress_id_table;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->nr_enroll_stages = ELANPRESS_ENROLL_STAGES;
  /* the sensor spends lock-screen sessions waiting for a finger; it is a
   * tiny capacitive sensor designed to be always-on */
  dev_class->temp_hot_seconds = -1;

  dev_class->open = elanpress_open;
  dev_class->close = elanpress_close;
  dev_class->enroll = elanpress_enroll;
  dev_class->verify = elanpress_identify_verify;
  dev_class->identify = elanpress_identify_verify;
  dev_class->cancel = elanpress_cancel;

  fpi_device_class_auto_initialize_features (dev_class);
}
