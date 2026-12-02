#include "g521d-match.h"

#include <algorithm>
#include <mutex>
#include <cmath>
#include <cstring>
#include <vector>

#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

namespace {

constexpr int COLS = 64;
constexpr int ROWS = 80;
constexpr int UPSCALE = 3;
constexpr double NORM_SIGMA = 4.0;
constexpr double BLUR_SIGMA = 0.7;
constexpr float RATIO = 0.8f;
constexpr double RANSAC_PX = 6.0;
constexpr double MIN_SCALE = 0.85, MAX_SCALE = 1.15;
constexpr char MAGIC[8] = {'G', '5', '2', '1', 'D', 'F', '0', '1'};
constexpr size_t KP_BYTES = 4 + 4 + 128;

/* scipy.ndimage.gaussian_filter: mode='reflect' (BORDER_REFLECT), 4-sigma
 * truncation (OpenCV's automatic float ksize is also ~8*sigma+1). */
cv::Mat gauss (const cv::Mat &m, double sigma)
{
  cv::Mat out;
  cv::GaussianBlur (m, out, cv::Size (0, 0), sigma, sigma, cv::BORDER_REFLECT);
  return out;
}

cv::Mat normalise (const cv::Mat &img)
{
  cv::Mat d = img - gauss (img, NORM_SIGMA);
  cv::Mat s;
  cv::sqrt (gauss (d.mul (d), NORM_SIGMA), s);
  return d / (s + 1e-6);
}

cv::Mat to_u8 (const cv::Mat &img)
{
  std::vector<float> v (img.begin<float> (), img.end<float> ());
  auto pct = [&v] (double p) {
    /* numpy percentile, linear interpolation */
    std::vector<float> w (v);
    double idx = p / 100.0 * (w.size () - 1);
    size_t lo = (size_t) std::floor (idx), hi = std::min (lo + 1, w.size () - 1);
    std::nth_element (w.begin (), w.begin () + lo, w.end ());
    float a = w[lo];
    std::nth_element (w.begin (), w.begin () + hi, w.end ());
    float b = w[hi];
    return a + (b - a) * (float) (idx - lo);
  };
  float lo = pct (1), hi = pct (99);
  cv::Mat out;
  img.convertTo (out, CV_8U, 255.0 / (hi - lo + 1e-9), -lo * 255.0 / (hi - lo + 1e-9));
  return out;  /* convertTo saturates to 0..255 like np.clip */
}

/* No OpenCV worker threads: the images are tiny, and OpenCV's pool threads
 * outlive a dlclose() of the TOD module (libfprint unloads it at context
 * teardown), then crash executing unmapped code at process exit. */
void init_opencv ()
{
  static std::once_flag once;
  std::call_once (once, [] { cv::setNumThreads (0); });
}

cv::Mat preprocess (const float *frame, const float *fpn_log)
{
  init_opencv ();
  cv::Mat logimg (G521D_ACTIVE_ROWS, G521D_ACTIVE_COLS, CV_32F);
  g521d_log_active (frame, logimg.ptr<float> ());
  cv::Mat fpn (G521D_ACTIVE_ROWS, G521D_ACTIVE_COLS, CV_32F, const_cast<float *> (fpn_log));
  cv::Mat img = gauss (normalise (logimg - fpn), BLUR_SIGMA);
  cv::Mat big;
  cv::resize (img, big, cv::Size (), UPSCALE, UPSCALE, cv::INTER_CUBIC);
  return to_u8 (big);
}

cv::Ptr<cv::SIFT> sift ()
{
  /* matches cv2.SIFT_create(contrastThreshold=0.01, edgeThreshold=20) */
  return cv::SIFT::create (0, 3, 0.01, 20, 1.6);
}

struct Features {
  std::vector<cv::Point2f> pts;
  cv::Mat desc;  /* CV_32F, n x 128 */
};

bool parse (GBytes *b, Features &f)
{
  gsize len;
  auto *d = static_cast<const guint8 *> (g_bytes_get_data (b, &len));
  guint32 n;

  if (len < 12 || std::memcmp (d, MAGIC, 8) != 0)
    return false;
  std::memcpy (&n, d + 8, 4);
  n = GUINT32_FROM_LE (n);
  if (n > (len - 12) / KP_BYTES || len != 12 + (gsize) n * KP_BYTES)
    return false;
  f.pts.resize (n);
  f.desc.create (n, 128, CV_32F);
  for (guint32 i = 0; i < n; i++)
    {
      const guint8 *k = d + 12 + i * KP_BYTES;
      guint32 x, y;

      std::memcpy (&x, k, 4);
      std::memcpy (&y, k + 4, 4);
      x = GUINT32_FROM_LE (x);
      y = GUINT32_FROM_LE (y);
      std::memcpy (&f.pts[i].x, &x, 4);
      std::memcpy (&f.pts[i].y, &y, 4);
      if (!std::isfinite (f.pts[i].x) || !std::isfinite (f.pts[i].y))
        return false;
      float *row = f.desc.ptr<float> (i);
      for (int j = 0; j < 128; j++)
        row[j] = k[8 + j];
    }
  return true;
}

guint score_dir (const Features &a, const Features &b)
{
  if (a.pts.size () < 3 || b.pts.size () < 3)
    return 0;
  cv::BFMatcher bf (cv::NORM_L2);
  std::vector<std::vector<cv::DMatch>> knn;
  bf.knnMatch (a.desc, b.desc, knn, 2);

  std::vector<cv::Point2f> src, dst;
  for (const auto &m : knn)
    if (m.size () == 2 && m[0].distance < RATIO * m[1].distance)
      {
        src.push_back (a.pts[m[0].queryIdx]);
        dst.push_back (b.pts[m[0].trainIdx]);
      }
  if (src.size () < 3)
    return 0;

  std::vector<uchar> inliers;
  cv::Mat M = cv::estimateAffinePartial2D (src, dst, inliers, cv::RANSAC, RANSAC_PX);
  if (M.empty ())
    return 0;
  double scale = std::hypot (M.at<double> (0, 0), M.at<double> (1, 0));
  if (scale <= MIN_SCALE || scale >= MAX_SCALE)  /* same sensor: no zoom */
    return 0;
  return (guint) cv::countNonZero (inliers);
}

}  // namespace

extern "C" {

void
g521d_log_active (const float *frame, float *out)
{
  for (int r = 1; r < ROWS - 1; r++)
    for (int c = 1; c < COLS - 1; c++)
      *out++ = std::log (frame[r * COLS + c] + 1.0f);
}

/* No C++ exception may cross into libfprint/fprintd (std::terminate would
 * abort the daemon): every export catches and fails closed. */
guint8 *
g521d_preprocess_u8 (const float *frame, const float *fpn_log, int *width, int *height)
try
  {
    cv::Mat u8 = preprocess (frame, fpn_log);
    auto *out = static_cast<guint8 *> (g_malloc (u8.total ()));

    std::memcpy (out, u8.data, u8.total ());
    *width = u8.cols;
    *height = u8.rows;
    return out;
  }
catch (const std::exception &e)
  {
    g_warning ("preprocess: %s", e.what ());
    return nullptr;
  }

GBytes *
g521d_features_extract (const float *frame, const float *fpn_log)
try
{
  cv::Mat u8 = preprocess (frame, fpn_log);
  std::vector<cv::KeyPoint> kps;
  cv::Mat desc;
  sift ()->detectAndCompute (u8, cv::noArray (), kps, desc);

  guint32 n = (guint32) kps.size ();
  GByteArray *out = g_byte_array_sized_new (12 + n * KP_BYTES);
  guint32 nle = GUINT32_TO_LE (n);
  g_byte_array_append (out, reinterpret_cast<const guint8 *> (MAGIC), 8);
  g_byte_array_append (out, reinterpret_cast<const guint8 *> (&nle), 4);
  for (guint32 i = 0; i < n; i++)
    {
      guint8 k[KP_BYTES];
      guint32 x, y;

      std::memcpy (&x, &kps[i].pt.x, 4);
      std::memcpy (&y, &kps[i].pt.y, 4);
      x = GUINT32_TO_LE (x);
      y = GUINT32_TO_LE (y);
      std::memcpy (k, &x, 4);
      std::memcpy (k + 4, &y, 4);
      const float *row = desc.ptr<float> (i);
      for (int j = 0; j < 128; j++)  /* OpenCV SIFT values are 0..255 ints */
        k[8 + j] = (guint8) std::clamp (std::lround (row[j]), 0L, 255L);
      g_byte_array_append (out, k, KP_BYTES);
    }
  return g_byte_array_free_to_bytes (out);
}
catch (const std::exception &e)
  {
    g_warning ("feature extraction: %s", e.what ());
    return nullptr;
  }

guint
g521d_features_count (GBytes *features)
try
  {
    Features f;
    return parse (features, f) ? (guint) f.pts.size () : 0;
  }
catch (const std::exception &)
  {
    return 0;
  }

guint
g521d_features_score (GBytes *a, GBytes *b)
try
  {
    Features fa, fb;

    init_opencv ();
    if (!parse (a, fa) || !parse (b, fb))
      return 0;
    return std::max (score_dir (fa, fb), score_dir (fb, fa));
  }
catch (const std::exception &e)
  {
    g_warning ("scoring: %s", e.what ());
    return 0;   /* fail closed: no match */
  }

}  /* extern "C" */
