/* Image preprocessing + SIFT/RANSAC matching for the 62x78 active area.
 *
 * Port of analysis/preprocess.py + analysis/eval_matcher.py:
 *   crop dead border -> log(x+1) - FPN (log-domain fixed pattern)
 *   -> local mean/variance normalisation (sigma 4) -> blur 0.7 -> x3 cubic
 *   -> u8 (1st..99th percentile) -> SIFT keypoints/descriptors.
 * Score = RANSAC partial-affine inlier count (scale-checked), max of both
 * match directions. Offline result on the 3x10 dataset: impostor max 4,
 * genuine median 16.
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

/* Feature set of one press, serialized:
 *   "G521DF01" | u32 n | n x (f32 x, f32 y, u8 desc[128])  (little-endian)
 * frame: raw 64x80 (mean of the press's frames); fpn_log: active-area
 * log-domain fixed pattern (mean of g521d_log_active over many presses of
 * SEVERAL fingers). Returns NULL only on allocation-level failure. */
GBytes *g521d_features_extract (const float *frame, const float *fpn_log);

guint g521d_features_count (GBytes *features);

/* Inlier score between two feature sets (0 = no consistent match). */
guint g521d_features_score (GBytes *a, GBytes *b);

/* Preprocessed u8 image (for debugging/visualisation), 3x upscaled.
 * Returns width*height bytes; free with g_free. */
guint8 *g521d_preprocess_u8 (const float *frame, const float *fpn_log,
                             int *width, int *height);

G_END_DECLS
