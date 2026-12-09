#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include "img_prep.h"

/**
 * img_crop_resize_nchw_bgr - 원본 이미지에서 ROI를 크롭·리사이즈하여 BGR NCHW float로 변환
 * @frame: 원본 이미지 프레임 (RGB24 또는 BGR24)
 * @crop:  크롭할 영역 (NULL이면 이미지 전체 영역 사용)
 * @dst:   출력 버퍼 (크기: 3 * dst_w * dst_h * sizeof(float))
 * @dst_w: 모델 입력 너비 (YuNet: 640)
 * @dst_h: 모델 입력 높이 (YuNet: 640)
 *
 * Return: 성공 시 0, 인자 오류 시 -EINVAL
 */
int img_crop_resize_nchw_bgr(const struct img_frame *frame,
			     const struct img_roi *crop,
			     float *dst, int dst_w, int dst_h)
{
	int roi_x, roi_y, roi_w, roi_h;
	int stride;
	int c_b, c_g, c_r; /* 원본 픽셀 내 B, G, R 오프셋 */
	size_t plane_size;
	float *dst_b, *dst_g, *dst_r;
	float scale_x, scale_y;
	int dy, dx;

	if (!frame || !frame->data || !dst ||
	    frame->width <= 0 || frame->height <= 0 ||
	    dst_w <= 0 || dst_h <= 0)
		return -EINVAL;

	stride = (frame->stride > 0) ? frame->stride : (frame->width * 3);

	/* 1. ROI 경계 계산 및 클램핑 */
	if (crop) {
		roi_x = crop->x;
		roi_y = crop->y;
		roi_w = crop->w;
		roi_h = crop->h;
	} else {
		roi_x = 0;
		roi_y = 0;
		roi_w = frame->width;
		roi_h = frame->height;
	}

	if (roi_x < 0) {
		roi_w += roi_x;
		roi_x = 0;
	}
	if (roi_y < 0) {
		roi_h += roi_y;
		roi_y = 0;
	}
	if (roi_x + roi_w > frame->width)
		roi_w = frame->width - roi_x;
	if (roi_y + roi_h > frame->height)
		roi_h = frame->height - roi_y;

	if (roi_w <= 0 || roi_h <= 0)
		return -EINVAL;

	/* 2. 입력 포맷에 따른 B, G, R 바이트 오프셋 결정 */
	if (frame->fmt == IMG_FMT_RGB24) {
		c_r = 0;
		c_g = 1;
		c_b = 2;
	} else {
		c_b = 0;
		c_g = 1;
		c_r = 2;
	}

	/* 3. NCHW 평면 포인터 설정 (YuNet은 BGR 순서, 0.0 ~ 255.0 범위 유지) */
	plane_size = (size_t)dst_w * (size_t)dst_h;
	dst_b = dst;
	dst_g = dst + plane_size;
	dst_r = dst + (plane_size * 2);

	scale_x = (float)roi_w / (float)dst_w;
	scale_y = (float)roi_h / (float)dst_h;

	/* 4. Bilinear 리사이즈 + 채널 분리 루프 */
	for (dy = 0; dy < dst_h; dy++) {
		float src_yf = ((float)dy + 0.5f) * scale_y - 0.5f;
		int y0 = (int)src_yf;
		float fy = src_yf - (float)y0;
		int y1;

		if (y0 < 0) {
			y0 = 0;
			fy = 0.0f;
		}
		y1 = (y0 + 1 < roi_h) ? (y0 + 1) : (roi_h - 1);

		const uint8_t *row0 = frame->data + (size_t)(roi_y + y0) * stride;
		const uint8_t *row1 = frame->data + (size_t)(roi_y + y1) * stride;
		size_t out_row_off = (size_t)dy * (size_t)dst_w;

		for (dx = 0; dx < dst_w; dx++) {
			float src_xf = ((float)dx + 0.5f) * scale_x - 0.5f;
			int x0 = (int)src_xf;
			float fx = src_xf - (float)x0;
			int x1;

			if (x0 < 0) {
				x0 = 0;
				fx = 0.0f;
			}
			x1 = (x0 + 1 < roi_w) ? (x0 + 1) : (roi_w - 1);

			const uint8_t *p00 = row0 + (roi_x + x0) * 3;
			const uint8_t *p10 = row0 + (roi_x + x1) * 3;
			const uint8_t *p01 = row1 + (roi_x + x0) * 3;
			const uint8_t *p11 = row1 + (roi_x + x1) * 3;

			float w00 = (1.0f - fx) * (1.0f - fy);
			float w10 = fx * (1.0f - fy);
			float w01 = (1.0f - fx) * fy;
			float w11 = fx * fy;

			size_t idx = out_row_off + (size_t)dx;

			dst_b[idx] = p00[c_b] * w00 + p10[c_b] * w10 +
				     p01[c_b] * w01 + p11[c_b] * w11;
			dst_g[idx] = p00[c_g] * w00 + p10[c_g] * w10 +
				     p01[c_g] * w01 + p11[c_g] * w11;
			dst_r[idx] = p00[c_r] * w00 + p10[c_r] * w10 +
				     p01[c_r] * w01 + p11[c_r] * w11;
		}
	}

	return 0;
}

/* 표준 112x112 얼굴 기준 랜드마크 (R_eye, L_eye, Nose, R_mouth, L_mouth) */
static const float REF_PTS_112[5][2] = {
	{ 38.2946f, 51.6963f },
	{ 73.5318f, 51.5014f },
	{ 56.0252f, 71.7366f },
	{ 41.5493f, 92.3655f },
	{ 70.7299f, 92.2041f },
};

/**
 * img_align_face_112_nchw_bgr - 5점 랜드마크 기준 112x112 수평 정렬 후 BGR NCHW 변환
 * @frame:     원본 이미지 프레임
 * @landmarks: YuNet 5개 랜드마크 좌표 배열 (x0, y0, ..., x4, y4)
 * @dst:       출력 버퍼 (크기: 3 * 112 * 112 * sizeof(float))
 */
int img_align_face_112_nchw_bgr(const struct img_frame *frame,
				const float landmarks[10],
				float *dst)
{
	const int out_w = 112;
	const int out_h = 112;
	const size_t plane_size = 112 * 112;
	float *dst_b, *dst_g, *dst_r;
	int stride, c_b, c_g, c_r;
	double src_mean_x = 0.0, src_mean_y = 0.0;
	double dst_mean_x = 0.0, dst_mean_y = 0.0;
	double src_var = 0.0, a = 0.0, b = 0.0;
	double scale, cos_t, sin_t;
	double inv_a, inv_b, inv_tx, inv_ty;
	int i, dy, dx;

	if (!frame || !frame->data || !landmarks || !dst ||
	    frame->width <= 0 || frame->height <= 0)
		return -EINVAL;

	stride = (frame->stride > 0) ? frame->stride : (frame->width * 3);
	if (frame->fmt == IMG_FMT_RGB24) {
		c_r = 0; c_g = 1; c_b = 2;
	} else {
		c_b = 0; c_g = 1; c_r = 2;
	}

	/* 1. 원본 5점 <-> 기준 5점 간 Similarity Transform */
	for (i = 0; i < 5; i++) {
		src_mean_x += landmarks[i * 2];
		src_mean_y += landmarks[i * 2 + 1];
		dst_mean_x += REF_PTS_112[i][0];
		dst_mean_y += REF_PTS_112[i][1];
	}
	src_mean_x /= 5.0;
	src_mean_y /= 5.0;
	dst_mean_x /= 5.0;
	dst_mean_y /= 5.0;

	for (i = 0; i < 5; i++) {
		double sx = landmarks[i * 2]     - src_mean_x;
		double sy = landmarks[i * 2 + 1] - src_mean_y;
		double dx_p = REF_PTS_112[i][0]  - dst_mean_x;
		double dy_p = REF_PTS_112[i][1]  - dst_mean_y;

		src_var += sx * sx + sy * sy;
		a += sx * dx_p + sy * dy_p;
		b += sx * dy_p - sy * dx_p;
	}

	if (src_var <= 1e-9)
		return -EINVAL;

	scale = sqrt(a * a + b * b) / src_var;
	cos_t = a / sqrt(a * a + b * b);
	sin_t = b / sqrt(a * a + b * b);

	/* 2. 출력(112x112) -> 원본 이미지 좌표로 매핑하는 역변환 행렬 계산 */
	inv_a  =  cos_t / scale;
	inv_b  =  sin_t / scale;
	inv_tx = src_mean_x - (inv_a * dst_mean_x + inv_b * dst_mean_y);
	inv_ty = src_mean_y - (-inv_b * dst_mean_x + inv_a * dst_mean_y);

	dst_b = dst;
	dst_g = dst + plane_size;
	dst_r = dst + (plane_size * 2);

	/* 3. 역변환 샘플링 + Bilinear 보간 + BGR NCHW 저장 */
	for (dy = 0; dy < out_h; dy++) {
		for (dx = 0; dx < out_w; dx++) {
			float sx = (float)(inv_a * dx + inv_b * dy + inv_tx);
			float sy = (float)(-inv_b * dx + inv_a * dy + inv_ty);
			size_t idx = (size_t)dy * out_w + (size_t)dx;

			if (sx < 0.0f || sy < 0.0f ||
			    sx >= (float)(frame->width - 1) ||
			    sy >= (float)(frame->height - 1)) {
				dst_b[idx] = 0.0f;
				dst_g[idx] = 0.0f;
				dst_r[idx] = 0.0f;
				continue;
			}

			int x0 = (int)sx;
			int y0 = (int)sy;
			float fx = sx - (float)x0;
			float fy = sy - (float)y0;

			const uint8_t *p00 = frame->data + (size_t)y0 * stride + x0 * 3;
			const uint8_t *p10 = p00 + 3;
			const uint8_t *p01 = p00 + stride;
			const uint8_t *p11 = p01 + 3;

			float w00 = (1.0f - fx) * (1.0f - fy);
			float w10 = fx * (1.0f - fy);
			float w01 = (1.0f - fx) * fy;
			float w11 = fx * fy;

			dst_b[idx] = p00[c_b] * w00 + p10[c_b] * w10 +
				     p01[c_b] * w01 + p11[c_b] * w11;
			dst_g[idx] = p00[c_g] * w00 + p10[c_g] * w10 +
				     p01[c_g] * w01 + p11[c_g] * w11;
			dst_r[idx] = p00[c_r] * w00 + p10[c_r] * w10 +
				     p01[c_r] * w01 + p11[c_r] * w11;
		}
	}

	return 0;
}