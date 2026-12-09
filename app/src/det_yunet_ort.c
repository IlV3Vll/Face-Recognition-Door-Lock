#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "det_yunet_ort.h"
#include "ort_runner.h"
#include "img_prep.h"

#define YUNET_W 640
#define YUNET_H 640
#define SCORE_THRESH 0.6f
#define NMS_THRESH   0.3f

static const int STRIDES[3] = { 8, 16, 32 };
static const int CELL_COUNTS[3] = { 6400, 1600, 400 };

struct yunet_priv {
	struct ort_context ort;
	float *input_buf;
	/* 스케일별 출력 버퍼 */
	float *cls[3];
	float *obj[3];
	float *bbox[3];
	float *kps[3];
};

static int det_yunet_ort_init(struct face_detector *det, const char *model_path);
static int det_yunet_ort_run(struct face_detector *det,
			    const struct img_frame *frame,
			    const struct img_roi *crop,
			    struct detect_result *out);
static void det_yunet_ort_cleanup(struct face_detector *det);

const struct face_detector_ops det_yunet_ort_ops = {
	.init    = det_yunet_ort_init,
	.detect     = det_yunet_ort_run,
	.cleanup = det_yunet_ort_cleanup,
};

static int cmp_face_score(const void *a, const void *b)
{
	const struct face_box *fa = a;
	const struct face_box *fb = b;
	return (fb->score > fa->score) - (fb->score < fa->score);
}

static float calc_iou(const struct face_box *a, const struct face_box *b)
{
	float x1 = fmaxf(a->x, b->x);
	float y1 = fmaxf(a->y, b->y);
	float x2 = fminf(a->x + a->w, b->x + b->w);
	float y2 = fminf(a->y + a->h, b->y + b->h);
	float inter = fmaxf(0.0f, x2 - x1) * fmaxf(0.0f, y2 - y1);
	float area_a = a->w * a->h;
	float area_b = b->w * b->h;
	return inter / (area_a + area_b - inter + 1e-6f);
}

static int det_yunet_ort_init(struct face_detector *det, const char *model_path)
{
	struct yunet_priv *priv;
	int i, ret;

	priv = calloc(1, sizeof(*priv));
	if (!priv)
		return -ENOMEM;

	priv->input_buf = malloc(3 * YUNET_W * YUNET_H * sizeof(float));
	for (i = 0; i < 3; i++) {
		priv->cls[i]  = malloc(CELL_COUNTS[i] * sizeof(float));
		priv->obj[i]  = malloc(CELL_COUNTS[i] * sizeof(float));
		priv->bbox[i] = malloc(CELL_COUNTS[i] * 4 * sizeof(float));
		priv->kps[i]  = malloc(CELL_COUNTS[i] * 10 * sizeof(float));
	}

	ret = ort_runner_init(&priv->ort, model_path, 4);
	if (ret < 0) {
		/* 실패 시 할당 해제 */
		for (i = 0; i < 3; i++) {
			free(priv->cls[i]);
			free(priv->obj[i]);
			free(priv->bbox[i]);
			free(priv->kps[i]);
		}
		free(priv->input_buf);
		free(priv);
		return ret;
	}

	det->priv = priv;
	return 0;
}

static int det_yunet_ort_run(struct face_detector *det,
			    const struct img_frame *frame,
			    const struct img_roi *crop,
			    struct detect_result *out)
{
	struct yunet_priv *priv = det->priv;
	int64_t in_shape[4] = { 1, 3, YUNET_H, YUNET_W };
	struct ort_tensor_io in_io = {
		.name = "input",
		.data = priv->input_buf,
		.shape = in_shape,
		.shape_len = 4,
		.elem_count = 3 * YUNET_W * YUNET_H,
	};
	struct ort_tensor_io out_io[12] = {
		{ .name = "cls_8",   .data = priv->cls[0],  .elem_count = 6400 },
		{ .name = "cls_16",  .data = priv->cls[1],  .elem_count = 1600 },
		{ .name = "cls_32",  .data = priv->cls[2],  .elem_count = 400 },
		{ .name = "obj_8",   .data = priv->obj[0],  .elem_count = 6400 },
		{ .name = "obj_16",  .data = priv->obj[1],  .elem_count = 1600 },
		{ .name = "obj_32",  .data = priv->obj[2],  .elem_count = 400 },
		{ .name = "bbox_8",  .data = priv->bbox[0], .elem_count = 6400 * 4 },
		{ .name = "bbox_16", .data = priv->bbox[1], .elem_count = 1600 * 4 },
		{ .name = "bbox_32", .data = priv->bbox[2], .elem_count = 400 * 4 },
		{ .name = "kps_8",   .data = priv->kps[0],  .elem_count = 6400 * 10 },
		{ .name = "kps_16",  .data = priv->kps[1],  .elem_count = 1600 * 10 },
		{ .name = "kps_32",  .data = priv->kps[2],  .elem_count = 400 * 10 },
	};
	struct face_box cands[256];
	int cand_cnt = 0;
	int s, r, c, k, ret;
	float scale_x, scale_y, off_x, off_y;

	if (!priv || !frame || !out)
		return -EINVAL;

	/* 1. 전처리: ROI 크롭 + 640x640 BGR NCHW 변환 */
	ret = img_crop_resize_nchw_bgr(frame, crop, priv->input_buf, YUNET_W, YUNET_H);
	if (ret < 0)
		return ret;

	/* 2. 추론 실행 */
	ret = ort_runner_run_multi(&priv->ort, &in_io, 1, out_io, 12);
	if (ret < 0)
		return ret;

	/* 원본 좌표 복원용 스케일 계산 */
	off_x = crop ? (float)crop->x : 0.0f;
	off_y = crop ? (float)crop->y : 0.0f;
	scale_x = (crop ? (float)crop->w : (float)frame->width) / (float)YUNET_W;
	scale_y = (crop ? (float)crop->h : (float)frame->height) / (float)YUNET_H;

	/* 3. 디코딩 */
	for (s = 0; s < 3; s++) {
		int stride = STRIDES[s];
		int cols = YUNET_W / stride;
		int rows = YUNET_H / stride;

		for (r = 0; r < rows; r++) {
			for (c = 0; c < cols; c++) {
				int idx = r * cols + c;
				float score = sqrtf(fmaxf(0.0f, priv->cls[s][idx]) *
						    fmaxf(0.0f, priv->obj[s][idx]));
				if (score < SCORE_THRESH || cand_cnt >= 256)
					continue;

				float *b = &priv->bbox[s][idx * 4];
				float *kp = &priv->kps[s][idx * 10];
				struct face_box *fb = &cands[cand_cnt++];

				float cx = ((float)c + b[0]) * stride;
				float cy = ((float)r + b[1]) * stride;
				float w  = expf(b[2]) * stride;
				float h  = expf(b[3]) * stride;

				fb->x = off_x + (cx - w * 0.5f) * scale_x;
				fb->y = off_y + (cy - h * 0.5f) * scale_y;
				fb->w = w * scale_x;
				fb->h = h * scale_y;
				fb->score = score;

				for (k = 0; k < 5; k++) {
					fb->landmarks[k * 2]     = off_x + ((float)c + kp[k * 2]) * stride * scale_x;
					fb->landmarks[k * 2 + 1] = off_y + ((float)r + kp[k * 2 + 1]) * stride * scale_y;
				}
			}
		}
	}

	/* 4. NMS */
	qsort(cands, cand_cnt, sizeof(struct face_box), cmp_face_score);
	out->count = 0;
	for (s = 0; s < cand_cnt && out->count < MAX_DETECT_FACES; s++) {
		int suppressed = 0;
		for (c = 0; c < out->count; c++) {
			if (calc_iou(&cands[s], &out->faces[c]) > NMS_THRESH) {
				suppressed = 1;
				break;
			}
		}
		if (!suppressed)
			out->faces[out->count++] = cands[s];
	}

	return 0;
}

static void det_yunet_ort_cleanup(struct face_detector *det)
{
	struct yunet_priv *priv;
	int i;

	if (!det || !det->priv)
		return;

	priv = det->priv;

	ort_runner_cleanup(&priv->ort);

	for (i = 0; i < 3; i++) {
		free(priv->cls[i]);
		free(priv->obj[i]);
		free(priv->bbox[i]);
		free(priv->kps[i]);
	}

	free(priv->input_buf);
	free(priv);
	det->priv = NULL;
}
