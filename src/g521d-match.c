#include "g521d-match.h"

#include <math.h>
#include <string.h>

enum {
  ROWS = G521D_ACTIVE_ROWS,
  COLS = G521D_ACTIVE_COLS,
  PIXELS = ROWS * COLS,
  HALF_ROWS = ROWS / 2,
  HALF_COLS = COLS / 2,
  HALF_PIXELS = HALF_ROWS * HALF_COLS,
  MAX_DEGREES = 30,  /* rotations tried at half size, both ways ... */
  STEP_DEGREES = 5,  /* ... this far apart */
  CANDIDATES = 4,    /* places refined at full size */
};

#define MAGIC "G521DV01"
#define HEADER (8 + 4)
#define SCALE 32.0f         /* i8 units per standard deviation */
#define NORM_SIGMA 6.0f
#define BLUR_SIGMA 0.7f
#define MIN_OVERLAP 0.35f

/* ---------------------------------------------------------------- views */

/* Mirrors at the border with the edge pixel repeated (c b a | a b c). */
static int
mirror (int i, int n)
{
  while (i < 0 || i >= n)
    i = i < 0 ? -1 - i : 2 * n - 1 - i;
  return i;
}

static void
gauss (const float *in, float *out, float sigma)
{
  float kernel[64], sum = 0;
  g_autofree float *tmp = g_new (float, PIXELS);
  int radius = (int) (4 * sigma + 0.5f);

  for (int i = 0; i <= radius; i++)
    {
      kernel[i] = expf (-0.5f * i * i / (sigma * sigma));
      sum += i ? 2 * kernel[i] : kernel[i];
    }
  for (int y = 0; y < ROWS; y++)
    for (int x = 0; x < COLS; x++)
      {
        float v = kernel[0] * in[y * COLS + x];

        for (int i = 1; i <= radius; i++)
          v += kernel[i] * (in[y * COLS + mirror (x - i, COLS)] + in[y * COLS + mirror (x + i, COLS)]);
        tmp[y * COLS + x] = v / sum;
      }
  for (int y = 0; y < ROWS; y++)
    for (int x = 0; x < COLS; x++)
      {
        float v = kernel[0] * tmp[y * COLS + x];

        for (int i = 1; i <= radius; i++)
          v += kernel[i] * (tmp[mirror (y - i, ROWS) * COLS + x] + tmp[mirror (y + i, ROWS) * COLS + x]);
        out[y * COLS + x] = v / sum;
      }
}

void
g521d_log_active (const float *frame, float *out)
{
  for (int r = 0; r < ROWS; r++)
    for (int c = 0; c < COLS; c++)
      *out++ = logf (frame[(r + 1) * (COLS + 2) + c + 1] + 1);
}

GBytes *
g521d_view_new (const float *frame, const float *fpn_log)
{
  g_autofree float *image = g_new (float, PIXELS);
  g_autofree float *mean = g_new (float, PIXELS);
  guint8 *view = g_malloc (HEADER + PIXELS);
  float contrast = 0;
  union { float f; guint32 u; } word;

  g521d_log_active (frame, image);
  for (int i = 0; i < PIXELS; i++)
    image[i] -= fpn_log[i];
  gauss (image, mean, NORM_SIGMA);
  for (int i = 0; i < PIXELS; i++)
    {
      image[i] -= mean[i];
      mean[i] = image[i] * image[i];
      contrast += mean[i] / PIXELS;
    }
  gauss (mean, mean, NORM_SIGMA);
  for (int i = 0; i < PIXELS; i++)
    image[i] /= sqrtf (mean[i]) + 1e-6f;
  gauss (image, image, BLUR_SIGMA);

  word.f = sqrtf (contrast);
  word.u = GUINT32_TO_LE (word.u);
  memcpy (view, MAGIC, 8);
  memcpy (view + 8, &word.u, 4);
  for (int i = 0; i < PIXELS; i++)
    ((gint8 *) view + HEADER)[i] = (gint8) lrintf (CLAMP (image[i] * SCALE, -127, 127));
  return g_bytes_new_take (view, HEADER + PIXELS);
}

static const gint8 *
view_image (GBytes *view)
{
  gsize len;
  const guint8 *data = g_bytes_get_data (view, &len);

  return len == HEADER + PIXELS && memcmp (data, MAGIC, 8) == 0 ? (const gint8 *) data + HEADER : NULL;
}

float
g521d_view_contrast (GBytes *view)
{
  union { float f; guint32 u; } word;

  if (!view_image (view))
    return 0;
  memcpy (&word.u, (const guint8 *) g_bytes_get_data (view, NULL) + 8, 4);
  word.u = GUINT32_FROM_LE (word.u);
  return isfinite (word.f) ? word.f : 0;
}

/* ------------------------------------------------------------ alignment */

/* Integers keep the sums exact and let any compiler vectorise them. */
typedef struct {
  gint16 v[PIXELS], v2[PIXELS], in[PIXELS];  /* image, its square, 1 where there is any */
} Image;

typedef struct {
  float z, n, degrees;  /* agreement, pixels in common, rotation */
  int dy, dx;
} Alignment;

typedef struct {
  gint16 moving[PIXELS], moving_half[HALF_PIXELS], fixed_half[HALF_PIXELS];
  Image fixed, turned, best;
} Work;

static void
halve (const gint16 *in, gint16 *out)
{
  for (int y = 0; y < HALF_ROWS; y++)
    for (int x = 0; x < HALF_COLS; x++)
      {
        const gint16 *p = in + 2 * y * COLS + 2 * x;

        out[y * HALF_COLS + x] = (p[0] + p[1] + p[COLS] + p[COLS + 1]) / 4;
      }
}

/* The image turned about its centre. Returns how many pixels it still has. */
static int
turn (const gint16 *in, int rows, int cols, float degrees, Image *out)
{
  float c = cosf (degrees * G_PI / 180), s = sinf (degrees * G_PI / 180);
  float cy = (rows - 1) / 2.0f, cx = (cols - 1) / 2.0f;
  int inside = 0;

  for (int y = 0; y < rows; y++)
    for (int x = 0; x < cols; x++)
      {
        float sy = cy + (y - cy) * c - (x - cx) * s, sx = cx + (y - cy) * s + (x - cx) * c;
        int iy = (int) floorf (sy), ix = (int) floorf (sx), i = y * cols + x;

        out->v[i] = out->in[i] = 0;
        if (iy >= 0 && ix >= 0 && iy < rows - 1 && ix < cols - 1)
          {
            const gint16 *p = in + iy * cols + ix;
            float fy = sy - iy, fx = sx - ix;

            out->v[i] = (gint16) lrintf ((p[0] * (1 - fx) + p[1] * fx) * (1 - fy) +
                                         (p[cols] * (1 - fx) + p[cols + 1] * fx) * fy);
            out->in[i] = 1;
            inside++;
          }
        out->v2[i] = out->v[i] * out->v[i];
      }
  return inside;
}

/* Sum of the products of two half-size images, the second shifted by (dy, dx). */
static gint32
product (const gint16 *fixed, const gint16 *moving, int dy, int dx)
{
  int count = HALF_COLS - ABS (dx);
  gint32 sum = 0;

  for (int y = MAX (dy, 0); y < MIN (HALF_ROWS, HALF_ROWS + dy); y++)
    {
      const gint16 *a = fixed + y * HALF_COLS + MAX (dx, 0), *b = moving + (y - dy) * HALF_COLS + MAX (-dx, 0);

      for (int x = 0; x < count; x++)
        sum += a[x] * b[x];
    }
  return sum;
}

/* Correlation of the common part with moving shifted by (dy, dx), as atanh (r) * sqrt (pixels): what it would take to get
 * it by chance grows with both. 0 if too little is in common. */
static float
agreement (const Image *fixed, const Image *moving, int dy, int dx, float *common)
{
  int count = COLS - ABS (dx);
  gint32 n = 0, sf = 0, sg = 0, sff = 0, sgg = 0, sfg = 0;
  float num, den;

  for (int y = MAX (dy, 0); y < MIN (ROWS, ROWS + dy); y++)
    {
      int i = y * COLS + MAX (dx, 0), j = (y - dy) * COLS + MAX (-dx, 0);
      const gint16 *f = fixed->v + i, *f2 = fixed->v2 + i, *g = moving->v + j, *g2 = moving->v2 + j, *in = moving->in + j;

      for (int x = 0; x < count; x++)
        n += in[x];
      for (int x = 0; x < count; x++)
        sf += f[x] * in[x];
      for (int x = 0; x < count; x++)
        sg += g[x];
      for (int x = 0; x < count; x++)
        sff += f2[x] * in[x];
      for (int x = 0; x < count; x++)
        sgg += g2[x];
      for (int x = 0; x < count; x++)
        sfg += f[x] * g[x];
    }
  if (n < 0.85f * MIN_OVERLAP * PIXELS)
    return 0;
  num = sfg - (float) sf * sg / n;
  den = (sff - (float) sf * sf / n) * (sgg - (float) sg * sg / n);
  if (den <= 0)
    return 0;
  *common = n;
  return atanhf (CLAMP (num / sqrtf (den), -0.999f, 0.999f)) * sqrtf (n);
}

/* Keeps the best places in order, only one of each neighbourhood. */
static void
keep (Alignment *top, Alignment a)
{
  int i;

  if (a.z <= top[CANDIDATES - 1].z)
    return;
  for (i = 0; i < CANDIDATES - 1; i++)
    if (ABS (top[i].degrees - a.degrees) <= STEP_DEGREES && ABS (top[i].dy - a.dy) <= 2 && ABS (top[i].dx - a.dx) <= 2)
      break;
  if (a.z <= top[i].z)
    return;
  for (; i > 0 && top[i - 1].z < a.z; i--)
    top[i] = top[i - 1];
  top[i] = a;
}

/* The best alignment; work->best holds the moving image turned to it. */
static Alignment
align (Work *work)
{
  Alignment top[CANDIDATES] = { 0 }, best = { 0 };

  /* Both images have the same contrast everywhere, so at half size the plain product tells where they may agree. */
  for (int degrees = -MAX_DEGREES; degrees <= MAX_DEGREES; degrees += STEP_DEGREES)
    {
      float inside = turn (work->moving_half, HALF_ROWS, HALF_COLS, degrees, &work->turned) / (float) HALF_PIXELS;

      for (int dy = 1 - HALF_ROWS; dy < HALF_ROWS; dy++)
        for (int dx = 1 - HALF_COLS; dx < HALF_COLS; dx++)
          {
            float n = inside * (HALF_ROWS - ABS (dy)) * (HALF_COLS - ABS (dx));

            if (n >= MIN_OVERLAP * HALF_PIXELS)
              keep (top, (Alignment) { .z = product (work->fixed_half, work->turned.v, dy, dx) / sqrtf (n),
                                       .degrees = degrees, .dy = dy, .dx = dx });
          }
    }
  for (int i = 0; i < CANDIDATES && top[i].z > 0; i++)
    for (int d = -3; d <= 3; d++)
      {
        gboolean better = FALSE;

        turn (work->moving, ROWS, COLS, top[i].degrees + d, &work->turned);
        for (int dy = 2 * top[i].dy - 2; dy <= 2 * top[i].dy + 2; dy++)
          for (int dx = 2 * top[i].dx - 2; dx <= 2 * top[i].dx + 2; dx++)
            {
              float n = 0, z = agreement (&work->fixed, &work->turned, dy, dx, &n);

              if (z > best.z)
                {
                  best = (Alignment) { .z = z, .n = n, .degrees = top[i].degrees + d, .dy = dy, .dx = dx };
                  better = TRUE;
                }
            }
        if (better)
          work->best = work->turned;
      }
  return best;
}

/* ---------------------------------------------------- phase correlation */

enum { WAVES_Y = 13, WAVES_X = 10 };
#define MIN_FREQUENCY 0.045f  /* per pixel; ridges are 8 to 11 pixels apart */
#define MAX_FREQUENCY 0.165f

/* How well the phases of the common part's waves agree, 0 .. 1. */
static float
phase_correlation (const Image *fixed, const Image *moving, int dy, int dx)
{
  enum { WAVES = (2 * WAVES_Y + 1) * (WAVES_X + 1) };
  int y0 = MAX (dy, 0), y1 = MIN (ROWS, ROWS + dy), x0 = MAX (dx, 0), x1 = MIN (COLS, COLS + dx), n = 0;
  float row[ROWS][WAVES_X + 1][4], re[WAVES], im[WAVES], fy[WAVES], fx[WAVES], best = 0;

  for (int y = y0; y < y1; y++)
    {
      float wy = sinf (G_PI * (y - y0 + 0.5f) / (y1 - y0)), a[COLS], b[COLS];

      for (int x = x0; x < x1; x++)
        {
          int i = (y - dy) * COLS + x - dx;
          float window = wy * sinf (G_PI * (x - x0 + 0.5f) / (x1 - x0)) * moving->in[i];

          a[x] = fixed->v[y * COLS + x] * window;
          b[x] = moving->v[i] * window;
        }
      for (int k = 0; k <= WAVES_X; k++)
        {
          float *s = row[y][k], turn_re = cosf (2 * G_PI * k / COLS), turn_im = -sinf (2 * G_PI * k / COLS);
          float cr = cosf (2 * G_PI * k * x0 / COLS), ci = -sinf (2 * G_PI * k * x0 / COLS);

          memset (s, 0, sizeof row[y][k]);
          for (int x = x0; x < x1; x++)
            {
              float t = cr * turn_re - ci * turn_im;

              s[0] += a[x] * cr;
              s[1] += a[x] * ci;
              s[2] += b[x] * cr;
              s[3] += b[x] * ci;
              ci = cr * turn_im + ci * turn_re;
              cr = t;
            }
        }
    }
  for (int k = 0; k <= WAVES_X; k++)
    for (int l = k ? -WAVES_Y : 1; l <= WAVES_Y; l++)
      {
        float py = l / (float) ROWS, px = k / (float) COLS, frequency = hypotf (py, px);
        float ar = 0, ai = 0, br = 0, bi = 0, cr, ci, length;

        if (frequency < MIN_FREQUENCY || frequency > MAX_FREQUENCY)
          continue;
        for (int y = y0; y < y1; y++)
          {
            const float *s = row[y][k];
            float c = cosf (2 * G_PI * l * y / ROWS), q = -sinf (2 * G_PI * l * y / ROWS);

            ar += s[0] * c - s[1] * q;
            ai += s[0] * q + s[1] * c;
            br += s[2] * c - s[3] * q;
            bi += s[2] * q + s[3] * c;
          }
        cr = ar * br + ai * bi;
        ci = ai * br - ar * bi;
        length = hypotf (cr, ci) + 1e-9f;
        re[n] = cr / length;
        im[n] = ci / length;
        fy[n] = 2 * G_PI * py;
        fx[n] = 2 * G_PI * px;
        n++;
      }
  /* The peak, up to 1.5 pixels from the alignment found. */
  for (int ey = -3; ey <= 3; ey++)
    for (int ex = -3; ex <= 3; ex++)
      {
        float sum = 0;

        for (int i = 0; i < n; i++)
          {
            float p = 0.5f * (fy[i] * ey + fx[i] * ex);

            sum += re[i] * cosf (p) - im[i] * sinf (p);
          }
        best = MAX (best, sum / n);
      }
  return best;
}

float
g521d_view_score (GBytes *a, GBytes *b, float *overlap)
{
  const gint8 *fixed = view_image (a), *moving = view_image (b);
  g_autofree Work *work = NULL;
  Alignment best;

  if (overlap)
    *overlap = 0;
  if (!fixed || !moving)
    return 0;
  work = g_new (Work, 1);
  for (int i = 0; i < PIXELS; i++)
    {
      work->fixed.v[i] = fixed[i];
      work->fixed.v2[i] = fixed[i] * fixed[i];
      work->moving[i] = moving[i];
    }
  halve (work->fixed.v, work->fixed_half);
  halve (work->moving, work->moving_half);
  best = align (work);
  if (best.z <= 0)
    return 0;
  if (overlap)
    *overlap = best.n / PIXELS;
  return phase_correlation (&work->fixed, &work->best, best.dy, best.dx) * sqrtf (best.n);
}
