#include <errno.h>
#include <stddef.h>
#include <stdint.h>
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