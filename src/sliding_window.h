#ifndef SLIDING_WINDOW_H
#define SLIDING_WINDOW_H

#include <stddef.h>

typedef struct {
    double *samples;
    size_t capacity;
    size_t head;
    size_t count;
    double running_sum;
} SlidingWindow;

/* Initializes a sliding window for window_seconds sampled at sample_interval_ms.
 * Returns 0 on success, -1 on invalid arguments or allocation failure. */
int sliding_window_init(SlidingWindow *win, double window_seconds, int sample_interval_ms);

/* Frees resources allocated by SlidingWindow and resets all fields. */
void sliding_window_destroy(SlidingWindow *win);

/* Pushes a sample into the window and returns the updated moving average. */
double sliding_window_push(SlidingWindow *win, double value);

/* Returns the current moving average (0.0 if empty). */
double sliding_window_average(const SlidingWindow *win);

#endif /* SLIDING_WINDOW_H */
