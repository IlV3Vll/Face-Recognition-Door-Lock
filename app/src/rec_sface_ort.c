#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "rec_sface_ort.h"
#include "ort_runner.h"
#include "img_prep.h"

#define SFACE_W   112
#define SFACE_H   112
#define SFACE_DIM 128

struct sface_priv {
	struct ort_context ort;
	float *input_buf; /* 1 * 3 * 112 * 112 */
};

static int rec_sface_ort_init(struct face_recognizer *rec, const char *model_path)
{
	struct sface_priv *priv;
	int ret;

	if (!rec || !model_path)
		return -EINVAL;

	priv = calloc(1, sizeof(*priv));
	if (!priv)
		return -ENOMEM;

	priv->input_buf = malloc(3 * SFACE_W * SFACE_H * sizeof(float));
	if (!priv->input_buf) {
		ret = -ENOMEM;
		goto err_free_priv;
	}

	ret = ort_runner_init(&priv->ort, model_path, 4);
	if (ret < 0)
		goto err_free_buf;

	rec->priv = priv;
	return 0;

err_free_buf:
	free(priv->input_buf);
err_free_priv:
	free(priv);
	return ret;
}

static int rec_sface_ort_extract(struct face_recognizer *rec,
				 const struct img_frame *frame,
				 const struct face_box *face,
				 struct face_embedding *out)
{
	struct sface_priv *priv;
	int64_t in_shape[4] = { 1, 3, SFACE_H, SFACE_W };
	int ret;

	if (!rec || !rec->priv || !frame || !face || !out)
		return -EINVAL;

	priv = rec->priv;

	/* 1. 5점 랜드마크 기준 112x112 수평 정렬 + BGR NCHW 변환 */
	ret = img_align_face_112_nchw_bgr(frame, face->landmarks, priv->input_buf);
	if (ret < 0)
		return ret;

	/* 2. 단일 입출력 추론 실행 */
	ret = ort_runner_run(&priv->ort,
			     "data", priv->input_buf, in_shape, 4,
			     "fc1", out->vec, SFACE_DIM);
	if (ret < 0)
		return ret;

	out->dim = SFACE_DIM;
	return 0;
}

static void rec_sface_ort_cleanup(struct face_recognizer *rec)
{
	struct sface_priv *priv;

	if (!rec || !rec->priv)
		return;

	priv = rec->priv;
	ort_runner_cleanup(&priv->ort);
	free(priv->input_buf);
	free(priv);
	rec->priv = NULL;
}

const struct face_recognizer_ops rec_sface_ort_ops = {
	.init    = rec_sface_ort_init,
	.extract = rec_sface_ort_extract,
	.cleanup = rec_sface_ort_cleanup,
};