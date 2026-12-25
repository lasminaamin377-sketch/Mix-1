#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <tinyalsa/asoundlib.h>

#define N 256
#define CAP 48000
typedef struct { int16_t d[CAP*2]; unsigned h, t; } Ring;
static Ring balik, usb;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

static struct pcm *buka(int card, int dev, int flags, int period) {
  struct pcm_config c = {0};
  c.channels = 2; c.rate = 48000; c.format = PCM_FORMAT_S16_LE;
  c.period_size = period; c.period_count = 4;
  for (;;) {
    struct pcm *p = pcm_open(card, dev, flags, &c);
    if (pcm_is_ready(p)) return p;
    fprintf(stderr, "buka %d,%d: %s\n", card, dev, pcm_get_error(p));
    pcm_close(p); sleep(1);
  }
}

static void isi(Ring *r, const int16_t *b, int n) {
  pthread_mutex_lock(&mu);
  for (int i = 0; i < n; i++, r->h++) {
    r->d[r->h%CAP*2] = b[i*2]; r->d[r->h%CAP*2+1] = b[i*2+1];
  }
  if (r->h - r->t > 4096) r->t = r->h - 2048;
  pthread_mutex_unlock(&mu);
}

static int ambil(Ring *r, int16_t *b, int n, int penuh) {
  pthread_mutex_lock(&mu);
  if (penuh && r->h - r->t < (unsigned)n) { pthread_mutex_unlock(&mu); return 0; }
  for (int i = 0; i < n; i++) {
    b[i*2] = b[i*2+1] = 0;
    if (r->t != r->h) {
      b[i*2] = r->d[r->t%CAP*2]; b[i*2+1] = r->d[r->t%CAP*2+1]; r->t++;
    }
  }
  pthread_mutex_unlock(&mu);
  return n;
}

/* balik stream: semua suara internal Android, termasuk TikTok (sisi gadget) */
static void *masuk(void *x) {
  int16_t b[N*2];
  struct pcm *p = buka(2, 0, PCM_IN, 1024);
  for (;;) {
    int n = pcm_readi(p, b, N);
    if (n <= 0) { pcm_close(p); usleep(100000); p = buka(2, 0, PCM_IN, 1024); continue; }
    isi(&balik, b, n);
  }
  return x;
}

/* kirim ke mik USB, terpisah supaya tidak menahan earphone */
static void *kirim(void *x) {
  int16_t b[N*2];
  struct pcm *p = buka(2, 0, PCM_OUT, 256);
  for (;;) {
    if (!ambil(&usb, b, N, 1)) { usleep(2000); continue; }
    if (pcm_writei(p, b, N) < 0) { pcm_close(p); usleep(100000); p = buka(2, 0, PCM_OUT, 256); }
  }
  return x;
}

static int16_t batas(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static volatile int vmik, vstream, vbalik;

/* posisi fader dari aplikasi */
static void *volume(void *x) {
  for (;;) {
    FILE *f = fopen("/data/adb/karaoke/vol.txt", "r");
    if (f) {
      int a, b, c;
      if (fscanf(f, "%d %d %d", &a, &b, &c) == 3) { vmik = a; vstream = b; vbalik = c; }
      fclose(f);
    }
    usleep(100000);
  }
  return x;
}

int main(int argc, char **argv) {
  vmik = argc > 1 ? atoi(argv[1]) : 100;
  vstream = argc > 2 ? atoi(argv[2]) : 100;
  vbalik = argc > 3 ? atoi(argv[3]) : 60;
  int16_t mic[N*2], in_balik[N*2], stream[N*2], monitor[N*2];
  int puncak_mik = 0, puncak_balik = 0;
  long hitung = 0;
  pthread_t a, b, c;
  pthread_create(&a, NULL, masuk, NULL);
  pthread_create(&b, NULL, kirim, NULL);
  pthread_create(&c, NULL, volume, NULL);
  struct pcm *in = buka(0, 9, PCM_IN, 1024);
  struct pcm *mon = buka(0, 0, PCM_OUT, 480);
  printf("mixer v3 jalan: mik %d%%, stream %d%%, balik %d%%\n", vmik, vstream, vbalik);
  fflush(stdout);
  for (;;) {
    int n = pcm_readi(in, mic, N);
    if (n <= 0) {
      printf("mik error: %s\n", pcm_get_error(in)); fflush(stdout);
      pcm_close(in); sleep(1); in = buka(0, 9, PCM_IN, 1024); continue;
    }
    ambil(&balik, in_balik, n, 0);
    for (int i = 0; i < n; i++) {
      int v = abs((mic[i*2] + mic[i*2+1]) / 2);
      if (v > puncak_mik) puncak_mik = v;
      if (abs(in_balik[i*2]) > puncak_balik) puncak_balik = abs(in_balik[i*2]);
    }
    for (int i = 0; i < n * 2; i++) {
      /* Stream -> TikTok: hanya sumber Stream, balik stream tidak ikut */
      stream[i] = batas(mic[i] * vmik / 100);
      /* Monitor -> earphone: fader Stream hanya berlaku di sini */
      monitor[i] = batas(stream[i] * vstream / 100 + in_balik[i] * vbalik / 100);
    }
    isi(&usb, stream, n);
    if (pcm_writei(mon, monitor, n) < 0) {
      printf("earphone error: %s\n", pcm_get_error(mon)); fflush(stdout);
      pcm_close(mon); sleep(1); mon = buka(0, 0, PCM_OUT, 480);
    }
    hitung += n;
    if (hitung >= 48000 * 3) {
      printf("mik=%d balik=%d\n", puncak_mik, puncak_balik); fflush(stdout);
      hitung = 0; puncak_mik = puncak_balik = 0;
    }
  }
}
