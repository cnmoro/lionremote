/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/* Drags a window of the server by its title bar, with the mouse of the display
 * that the viewer is on, and watches the window move on both displays.
 *
 *   drag <server display> <viewer display> <seconds> <mouse Hz> [offx offy]
 *
 * With TARGET=x,y,row it takes a window that is there already, by its title bar
 * at x,y. Its magenta strip, 40 pixels wide, has to be at the height of row.
 *
 * There has to be a window manager on the server. The output is one line of
 * JSON: how often the window moves, the time between two moves, and how far the
 * window is from where an even movement would have it, in pixels.
 *
 *   gcc -O2 drag.c -o drag -lX11 -lXext -lXtst -lm -lpthread
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>

#define W 900
#define H 600
#define SPEED 0.6 /* pixels per ms */
#define MAX 200000

static volatile int stop, watching;

static double now(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void until(double ms)
{
  struct timespec t;
  t.tv_sec = ms / 1e3;
  t.tv_nsec = fmod(ms, 1e3) * 1e6;
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
}

struct watch {
  const char *name;
  int row, n;
  double t[MAX], x[MAX];
};

/* The window has a magenta strip at its left side */
static void *watcher(void *arg)
{
  struct watch *w = arg;
  Display *dpy = XOpenDisplay(w->name);
  XShmSegmentInfo shm;
  int width = DisplayWidth(dpy, 0), last = -1, x;
  XImage *im = XShmCreateImage(dpy, DefaultVisual(dpy, 0), DefaultDepth(dpy, 0),
                               ZPixmap, NULL, &shm, width, 1);
  shm.shmid = shmget(IPC_PRIVATE, im->bytes_per_line, IPC_CREAT | 0600);
  shm.shmaddr = im->data = shmat(shm.shmid, 0, 0);
  shm.readOnly = False;
  XShmAttach(dpy, &shm);
  XSync(dpy, False);
  shmctl(shm.shmid, IPC_RMID, 0);
  while (!stop) {
    double t = now();
    XShmGetImage(dpy, DefaultRootWindow(dpy), im, 0, w->row, AllPlanes);
    for (x = 0; x < width - 8; x++) {
      unsigned p = ((unsigned *)im->data)[x + 4];
      if ((p >> 16 & 255) > 180 && (p >> 8 & 255) < 90 && (p & 255) > 180)
        break;
    }
    if (x < width - 8 && abs(x - last) > 1 && watching && w->n < MAX) {
      w->t[w->n] = now();
      w->x[w->n++] = x;
      last = x;
    }
    until(t + 0.7);
  }
  return NULL;
}

static int cmp(const void *a, const void *b)
{
  double d = *(double *)a - *(double *)b;
  return d < 0 ? -1 : d > 0;
}

static void report(struct watch *w, const char *name, double secs)
{
  static double gap[MAX], err[MAX];
  int i, n = 0, m = 0;
  double lag = 0;
  for (i = 1; i < w->n; i++) {
    /* Without the turning points */
    if ((w->x[i] < 260) || (w->x[i] > 760))
      continue;
    gap[n++] = w->t[i] - w->t[i - 1];
    /* What the eye sees: the step against the time it was waited for */
    err[m++] = fabs(fabs(w->x[i] - w->x[i - 1]) - SPEED * gap[n - 1]);
  }
  (void)lag;
  if (!n)
    return;
  qsort(gap, n, sizeof(double), cmp);
  qsort(err, m, sizeof(double), cmp);
  printf("\"%s\": {\"moves_per_s\": %.1f, \"gap_p50\": %.1f, \"gap_p95\": %.1f, "
         "\"gap_p99\": %.1f, \"uneven_p50\": %.1f, \"uneven_p95\": %.1f}", name,
         w->n / secs, gap[n / 2], gap[n * 95 / 100], gap[n * 99 / 100],
         err[m / 2], err[m * 95 / 100]);
}

int main(int argc, char **argv)
{
  static struct watch server, viewer;
  const char *target = getenv("TARGET");
  double secs = atof(argv[3]), hz = atof(argv[4]), t0, t;
  int offx = argc > 5 ? atoi(argv[5]) : 0, offy = argc > 6 ? atoi(argv[6]) : 0;
  Display *s = XOpenDisplay(argv[1]), *v = XOpenDisplay(argv[2]);
  int scr = DefaultScreen(s), x, y;
  Window win = XCreateSimpleWindow(s, DefaultRootWindow(s), 200, 200, W, H, 0, 0,
                                   WhitePixel(s, scr));
  XSizeHints hints = {.flags = USPosition | PPosition, .x = 200, .y = 200};
  Pixmap pix = XCreatePixmap(s, win, W, H, DefaultDepth(s, scr));
  GC gc = XCreateGC(s, pix, 0, NULL);
  Window child;
  pthread_t th[2];

  /* Text-like rows, so that there is something to encode */
  XSetForeground(s, gc, 0xffffff);
  XFillRectangle(s, pix, gc, 0, 0, W, H);
  for (y = 10; y < H - 10; y += 16)
    for (x = 50; x < W - 20; x += 3 + rand() % 9) {
      XSetForeground(s, gc, rand() % 5 ? 0x202020 : 0x2060c0);
      XFillRectangle(s, pix, gc, x, y + rand() % 4, 1 + rand() % 3, 4 + rand() % 7);
    }
  XSetForeground(s, gc, 0xff00ff);
  XFillRectangle(s, pix, gc, 0, 0, 40, H);
  XSetWindowBackgroundPixmap(s, win, pix);
  XSetWMNormalHints(s, win, &hints);
  XStoreName(s, win, "drag");
  if (!target)
    XMapRaised(s, win);
  XSync(s, False);
  until(now() + 1500);
  XTranslateCoordinates(s, win, DefaultRootWindow(s), 0, 0, &x, &y, &child);

  server.row = y + H / 2;
  x += W / 2;
  y -= 10;
  if (target)
    sscanf(target, "%d,%d,%d", &x, &y, &server.row);
  server.name = argv[1];
  viewer.name = argv[2];
  viewer.row = server.row + offy;
  pthread_create(&th[0], NULL, watcher, &server);
  pthread_create(&th[1], NULL, watcher, &viewer);

  /* By the title bar */
  x += offx;
  y += offy;
  XTestFakeMotionEvent(v, -1, x, y, 0);
  XSync(v, False);
  until(now() + 500);
  XTestFakeButtonEvent(v, 1, True, 0);
  XSync(v, False);
  until(now() + 300);

  t0 = now();
  for (long i = 0; (t = i * 1e3 / hz) < (secs + 1) * 1e3; i++) {
    double d = fmod(t * SPEED, 1200);
    until(t0 + t);
    if (t > 1000)
      watching = 1;
    XTestFakeMotionEvent(v, -1, x + (int)(d < 600 ? d : 1200 - d), y, 0);
    XFlush(v);
  }
  watching = 0;
  XTestFakeButtonEvent(v, 1, False, 0);
  XSync(v, False);
  stop = 1;
  pthread_join(th[0], NULL);
  pthread_join(th[1], NULL);
  printf("{");
  report(&server, "server", secs);
  printf(", ");
  report(&viewer, "viewer", secs);
  printf("}\n");
  return 0;
}
