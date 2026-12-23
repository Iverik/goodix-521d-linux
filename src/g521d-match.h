/* Matching for the 62x78 active area, about 3 x 4 mm of a finger.
 *
 * That holds a handful of minutiae at most, so whole images are compared:
 *   crop dead border -> log(x+1) - FPN (log-domain fixed pattern)
 *   -> local mean/variance normalisation (sigma 6) -> blur 0.7 -> i8.
 * Two such views are laid over each other in every rotation up to 30 degrees
 * and every shift that leaves at least 35% in common, and the alignment with
 * the best correlation for its size is kept. Correlation alone does not tell
 * fingers apart: parallel ridges line up on any finger. The score is therefore
 * the phase correlation of the common part, which only rises if ridges of all
 * directions and distances agree, times the square root of its size.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define G521D_ACTIVE_COLS (64 - 2)
#define G521D_ACTIVE_ROWS (80 - 2)
#define G521D_ACTIVE_PIXELS (G521D_ACTIVE_COLS * G521D_ACTIVE_ROWS)

/* log(frame+1) over the active area of one raw 64x80 frame. */
void g521d_log_active (const float *frame /* 5120 */,
                       float       *out   /* G521D_ACTIVE_PIXELS */);

/* One press prepared for matching, serialized:
 *   "G521DV01" | f32 contrast (little-endian) | i8 image[G521D_ACTIVE_PIXELS]
 * frame: raw 64x80; fpn_log: active-area log-domain fixed pattern (mean of
 * g521d_log_active over many presses of SEVERAL fingers). */
GBytes *g521d_view_new (const float *frame, const float *fpn_log);

/* Strength of the ridges before normalisation (RMS, log domain): low for a
 * dry or barely touching finger. 0 if the view is malformed. */
float g521d_view_contrast (GBytes *view);

/* How alike two views are; 0 if one is malformed. overlap (optional): share
 * of the image the two have in common in the best alignment. */
float g521d_view_score (GBytes *a, GBytes *b, float *overlap);

G_END_DECLS
