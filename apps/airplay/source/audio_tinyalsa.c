/*
 * A Shairport Sync audio back end for tinyalsa: the badge's speaker
 * (sdapps/README.md, AirPlay). alsa-lib would be a megabyte more in the
 * program and needs its configuration files; this needs only the kernel's
 * PCM ioctls. 16-bit stereo at 44.1 kHz, which is what AirPlay 1 sends.
 *
 * The device is open only while a sender plays: stop() closes it, and the
 * kernel then frees the DMA buffer.
 *
 * Settings, in the "tinyalsa" section of the configuration file:
 *   card = 0; device = 0;
 *   period_frames = 1000; periods = 8;
 * The badge's I2S driver takes at most 4032 bytes a period and 32 KB in
 * all, so 1000 frames x 8 (181 ms) is its largest buffer.
 *
 * Licensed like Shairport Sync (MIT, see LICENSES).
 */
#include "audio.h"
#include "common.h"
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <tinyalsa/pcm.h>

static struct pcm *pcm;
static unsigned int card, device, period_frames = 1000, periods = 8;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void setting(const char *name, unsigned int *v) {
  int i;

  if (config.cfg != NULL && config_lookup_int(config.cfg, name, &i) && i >= 0)
    *v = i;
}

static int init(__attribute__((unused)) int argc, __attribute__((unused)) char **argv) {
  config.audio_backend_buffer_desired_length = 0.1;
  config.audio_backend_latency_offset = 0;
  parse_general_audio_options();
  setting("tinyalsa.card", &card);
  setting("tinyalsa.device", &device);
  setting("tinyalsa.period_frames", &period_frames);
  setting("tinyalsa.periods", &periods);
  config.output_format = SPS_FORMAT_S16_LE;
  config.output_rate = 44100;
  return 0;
}

/* the caller holds lock */
static int open_pcm(void) {
  struct pcm_config c = {
      .channels = 2,
      .rate = 44100,
      .format = PCM_FORMAT_S16_LE,
      .period_size = period_frames,
      .period_count = periods,
      /* playing starts with the first period, so the delay Shairport Sync
       * measures is the delay the listener hears */
      .start_threshold = period_frames,
  };

  if (pcm)
    return 0;
  pcm = pcm_open(card, device, PCM_OUT, &c);
  if (!pcm_is_ready(pcm)) {
    warn("tinyalsa: card %u device %u: %s", card, device, pcm_get_error(pcm));
    pcm_close(pcm);
    pcm = NULL;
    return -EIO;
  }
  debug(1, "tinyalsa: card %u device %u, %u x %u frames", card, device, periods, period_frames);
  return 0;
}

static void close_pcm(void) {
  pthread_mutex_lock(&lock);
  if (pcm) {
    pcm_stop(pcm);
    pcm_close(pcm);
    pcm = NULL;
  }
  pthread_mutex_unlock(&lock);
}

static void deinit(void) { close_pcm(); }

static void start(int sample_rate, int sample_format) {
  if (sample_rate != 44100 || sample_format != SPS_FORMAT_S16_LE)
    die("tinyalsa: only 44100 Hz S16_LE, not %d Hz format %d", sample_rate, sample_format);
}

static int play(void *buf, int samples, __attribute__((unused)) int sample_type,
                __attribute__((unused)) uint32_t timestamp,
                __attribute__((unused)) uint64_t playtime) {
  char *p = buf;
  int ret = 0;

  pthread_mutex_lock(&lock);
  if (open_pcm() == 0) {
    /* pcm_writei prepares again after an underrun by itself */
    while (samples > 0) {
      int n = pcm_writei(pcm, p, samples);

      if (n <= 0) {
        debug(1, "tinyalsa: write: %s", pcm_get_error(pcm));
        ret = -EIO;
        break;
      }
      p += n * 4;
      samples -= n;
    }
  } else {
    ret = -EIO;
  }
  pthread_mutex_unlock(&lock);
  return ret;
}

/* frames written but not yet played */
static int delay(long *the_delay) {
  int ret = 0;

  *the_delay = 0;
  pthread_mutex_lock(&lock);
  if (pcm) {
    long d = pcm_get_delay(pcm);

    if (d >= 0)
      *the_delay = d;
    else if (errno == EPIPE)
      pcm_prepare(pcm); /* an underrun: empty, and ready for the next write */
    else
      ret = -EIO;
  }
  pthread_mutex_unlock(&lock);
  return ret;
}

/* drop what is queued; the next play() starts it again */
static void flush(void) {
  pthread_mutex_lock(&lock);
  if (pcm) {
    pcm_stop(pcm);
    pcm_prepare(pcm);
  }
  pthread_mutex_unlock(&lock);
}

static void stop(void) { close_pcm(); }

audio_output audio_tinyalsa = {.name = "tinyalsa",
                               .help = NULL,
                               .init = &init,
                               .deinit = &deinit,
                               .prepare = NULL,
                               .start = &start,
                               .stop = &stop,
                               .is_running = NULL,
                               .flush = &flush,
                               .delay = &delay,
                               .stats = NULL,
                               .play = &play,
                               .volume = NULL,
                               .parameters = NULL,
                               .mute = NULL};
