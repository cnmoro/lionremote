/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/* Glass-to-glass latency: draws on one X display and watches the picture
 * arrive on another, where a viewer shows it.
 *
 *   glass <server display> <viewer display> <mode> <seconds> [fps]
 *
 * Each frame carries its number as 16 black or white blocks, which survives
 * any lossy encoding. The output is one line of JSON.
 *
 *   gcc -O2 glass.c -o glass -lX11 -lXext -lm -lpthread
 */

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>

#define BITS 16
#define BLOCK 16
#define MX 64
#define MY 64

static double sent[1 << BITS];
static double lat[1 << 20];
static int nlat, drawn;
static volatile int stop;
static const char *mode;
static int fps = 60;
static double duration;

static double now(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void pause_ms(double ms)
{
  struct timespec t;
  if (ms <= 0)
    return;
  t.tv_sec = ms / 1e3;
  t.tv_nsec = fmod(ms, 1e3) * 1e6;
  nanosleep(&t, NULL);
}

static XImage *shm_image(Display *d, int w, int h, XShmSegmentInfo *si)
{
  int s = DefaultScreen(d);
  XImage *im = XShmCreateImage(d, DefaultVisual(d, s), DefaultDepth(d, s),
                               ZPixmap, NULL, si, w, h);
  si->shmid = shmget(IPC_PRIVATE, im->bytes_per_line * h, IPC_CREAT | 0600);
  si->shmaddr = im->data = shmat(si->shmid, 0, 0);
  si->readOnly = 0;
  XShmAttach(d, si);
  XSync(d, 0);
  shmctl(si->shmid, IPC_RMID, 0);
  return im;
}

static int cmp(const void *a, const void *b)
{
  double x = *(double *)a, y = *(double *)b;
  return x < y ? -1 : x > y;
}

static void mark(uint8_t *px, int stride, int n)
{
  for (int b = 0; b < BITS; b++) {
    uint32_t c = (n >> b) & 1 ? 0xffffffff : 0xff000000;
    for (int y = 0; y < BLOCK; y++)
      for (int x = 0; x < BLOCK; x++)
        ((uint32_t *)(px + y * stride))[b * BLOCK + x] = c;
  }
}

static void *draw(void *name)
{
  Display *d = XOpenDisplay(name);
  int s = DefaultScreen(d);
  int w = DisplayWidth(d, s), h = DisplayHeight(d, s);
  int small = !strcmp(mode, "type");
  int ww = w, wh = h;
  XSetWindowAttributes at = { .override_redirect = 1, .background_pixel = 0xffffff };
  Window win = XCreateWindow(d, RootWindow(d, s), 0, 0, w, h, 0, CopyFromParent,
                             InputOutput, CopyFromParent,
                             CWOverrideRedirect | CWBackPixel, &at);
  GC gc = XCreateGC(d, win, 0, NULL);
  XShmSegmentInfo si;
  uint32_t *page = NULL;
  int ph = 4 * h;

  if (small) {
    ww = BITS * BLOCK;
    wh = BLOCK;
  } else if (!strcmp(mode, "window")) {
    ww = 640;
    wh = 360;
  }
  XMapRaised(d, win);
  XSync(d, 0);

  XImage *im = shm_image(d, ww, wh, &si);

  if (!strcmp(mode, "scroll")) {
    /* A long page of text, scrolled like a browser does it */
    Pixmap pm = XCreatePixmap(d, win, w, h, DefaultDepth(d, s));
    XFontStruct *f = XLoadQueryFont(d, "9x15");
    page = malloc((size_t)w * ph * 4);
    if (f)
      XSetFont(d, gc, f->fid);
    srand(1);
    for (int part = 0; part < 4; part++) {
      XSetForeground(d, gc, 0xffffff);
      XFillRectangle(d, pm, gc, 0, 0, w, h);
      for (int y = 18; y < h; y += 18) {
        char t[240];
        int n = w / 9 < 239 ? w / 9 : 239;
        for (int i = 0; i < n; i++)
          t[i] = rand() % 6 ? 'a' + rand() % 26 : ' ';
        XSetForeground(d, gc, rand() % 5 ? 0x202020 : 0x2060c0);
        XDrawString(d, pm, gc, 8, y, t, n - rand() % 60);
      }
      XImage *g = XGetImage(d, pm, 0, 0, w, h, AllPlanes, ZPixmap);
      for (int y = 0; y < h; y++)
        memcpy(page + (size_t)(part * h + y) * w, g->data + y * g->bytes_per_line, w * 4);
      XDestroyImage(g);
    }
    XFreePixmap(d, pm);
  }

  pause_ms(1500);
  double start = now(), next = start;
  int lut[1024];
  for (int i = 0; i < 1024; i++)
    lut[i] = 127.5 + 127.5 * sin(i * 2 * M_PI / 1024);

  for (int n = 1; now() - start < duration * 1e3 && n < (1 << BITS); n++) {
    if (page) {
      int off = (n * 12) % (ph - h);
      for (int y = 0; y < h; y++)
        memcpy(im->data + y * im->bytes_per_line, page + (size_t)(off + y) * w, w * 4);
    } else if (!small) {
      for (int y = 0; y < wh; y++) {
        uint32_t *row = (uint32_t *)(im->data + y * im->bytes_per_line);
        int a = lut[(y * 3 + n * 9) & 1023], b = y * 2 - n * 7;
        for (int x = 0; x < ww; x++) {
          int v = lut[(x * 2 + a + n * 5) & 1023], u = lut[(x + b) & 1023];
          row[x] = 0xff000000 | v << 16 | ((u + v) / 2) << 8 | u;
        }
      }
    }
    uint8_t *m = (uint8_t *)im->data;
    if (!small)
      m += MY * im->bytes_per_line + MX * 4;
    mark(m, im->bytes_per_line, n);
    sent[n] = now();
    XShmPutImage(d, win, gc, im, 0, 0, small ? MX : 0, small ? MY : 0, ww, wh, 0);
    XSync(d, 0);
    drawn = n;
    next += 1000.0 / fps;
    pause_ms(next - now());
  }
  pause_ms(1000);
  stop = 1;
  /* Keep the last frame up until we are killed, if somebody wants to see it */
  while (getenv("HOLD"))
    pause_ms(1000);
  XCloseDisplay(d);
  return NULL;
}

int main(int argc, char **argv)
{
  pthread_t t;
  XShmSegmentInfo si;
  double first = 0, last = 0, worst = 0;
  int prev = 0;

  if (argc < 5) {
    fprintf(stderr, "usage: glass <server> <viewer> scroll|video|window|type <seconds> [fps]\n");
    return 1;
  }
  mode = argv[3];
  duration = atof(argv[4]);
  /* Where the viewer shows the remote desktop on its own screen */
  int ox = getenv("OFFX") ? atoi(getenv("OFFX")) : 0;
  int oy = getenv("OFFY") ? atoi(getenv("OFFY")) : 0;
  if (argc > 5)
    fps = atoi(argv[5]);
  XInitThreads();

  Display *d = XOpenDisplay(argv[2]);
  if (!d)
    return 1;
  XImage *im = shm_image(d, BITS * BLOCK, BLOCK, &si);
  pthread_create(&t, NULL, draw, argv[1]);

  while (!stop) {
    XShmGetImage(d, DefaultRootWindow(d), im, ox + MX, oy + MY, AllPlanes);
    double at = now();
    int n = 0, ok = 1;
    for (int b = 0; b < BITS; b++) {
      /* Two rows, so that a half-drawn frame is noticed */
      uint8_t g1 = im->data[3 * im->bytes_per_line + (b * BLOCK + 8) * 4 + 1];
      uint8_t g2 = im->data[12 * im->bytes_per_line + (b * BLOCK + 8) * 4 + 1];
      if ((g1 > 64 && g1 < 192) || (g1 > 127) != (g2 > 127))
        ok = 0;
      n |= (g1 > 127) << b;
    }
    if (ok && n > prev && n <= drawn + 1 && sent[n] > 0) {
      lat[nlat++] = at - sent[n];
      if (last && at - last > worst)
        worst = at - last;
      if (!first)
        first = at;
      last = at;
      prev = n;
    }
    pause_ms(0.3);
  }
  if (!getenv("HOLD"))
    pthread_join(t, NULL);

  if (nlat < 2) {
    printf("{\"mode\":\"%s\",\"drawn\":%d,\"shown\":%d}\n", mode, drawn, nlat);
    fflush(stdout);
    if (getenv("HOLD"))
      pthread_join(t, NULL);
    return 2;
  }
  qsort(lat, nlat, sizeof(double), cmp);
  printf("{\"mode\":\"%s\",\"drawn\":%d,\"shown\":%d,\"fps\":%.1f,"
         "\"p50\":%.1f,\"p95\":%.1f,\"p99\":%.1f,\"max\":%.1f,\"longest_gap\":%.1f}\n",
         mode, drawn, nlat, (nlat - 1) * 1e3 / (last - first), lat[nlat / 2],
         lat[(int)(nlat * .95)], lat[(int)(nlat * .99)], lat[nlat - 1], worst);
  fflush(stdout);
  if (getenv("HOLD"))
    pthread_join(t, NULL);
  return 0;
}
