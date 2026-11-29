#include "sliding_window.h"

#include <math.h>
#include <stdlib.h>

int sliding_window_init(SlidingWindow *win, double window_seconds, int sample_interval_ms) {
    if (!win || window_seconds <= 0.0 || sample_interval_ms <= 0) {
        return -1;
    }

    double samples_f = (window_seconds * 1000.0) / (double)sample_interval_ms;
    size_t cap = (size_t)llround(samples_f);
    if (cap < 1) {
        cap = 1;
    }

    win->samples = calloc(cap, sizeof(double));
    if (!win->samples) {
        win->capacity = 0;
        win->head = 0;
        win->count = 0;
        win->running_sum = 0.0;
        return -1;
    }

    win->capacity = cap;
    win->head = 0;
    win->count = 0;
    win->running_sum = 0.0;
    return 0;
}

void sliding_window_destroy(SlidingWindow *win) {
    if (!win) return;
    free(win->samples);
    win->samples = NULL;
    win->capacity = 0;
    win->head = 0;
    win->count = 0;
    win->running_sum = 0.0;
}

double sliding_window_push(SlidingWindow *win, double value) {
    if (!win || !win->samples || win->capacity == 0) {
        return 0.0;
    }

    if (win->count == win->capacity) {
        win->running_sum -= win->samples[win->head];
    } else {
        win->count++;
    }

    win->samples[win->head] = value;
    win->running_sum += value;
    win->head = (win->head + 1) % win->capacity;

    return sliding_window_average(win);
}

double sliding_window_average(const SlidingWindow *win) {
    if (!win || win->count == 0) {
        return 0.0;
    }
    return win->running_sum / (double)win->count;
}
