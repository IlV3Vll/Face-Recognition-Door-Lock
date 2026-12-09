#define _POSIX_C_SOURCE 199309L
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#include "stb_image.h"

#include "face_detector.h"
#include "det_yunet_ort.h"
#include "face_recognizer.h"
#include "rec_sface_ort.h"

#define SFACE_COSINE_THRESH 0.363f

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int extract_face_from_file(const char *img_path,
				  struct face_detector *det,
				  struct face_recognizer *rec,
				  struct face_embedding *out_emb)
{
	uint8_t *data = NULL;
	int w = 0, h = 0, ch = 0, ret;
	struct img_frame frame;
	struct detect_result det_res = { 0 };
	double t0, t_load, t_det, t_rec;

	t0 = now_ms();
	data = stbi_load(img_path, &w, &h, &ch, 3);
	if (!data) {
		fprintf(stderr, "Failed to load '%s': %s\n",
			img_path, stbi_failure_reason());
		return -1;
	}
	t_load = now_ms();

	frame.data   = data;
	frame.width  = w;
	frame.height = h;
	frame.stride = w * 3;
	frame.fmt    = IMG_FMT_RGB24;

	ret = face_detector_detect(det, &frame, NULL, &det_res);
	if (ret < 0 || det_res.count <= 0) {
		fprintf(stderr, "No face detected in '%s' (ret=%d, count=%d)\n",
			img_path, ret, det_res.count);
		stbi_image_free(data);
		return -1;
	}
	t_det = now_ms();

	ret = face_recognizer_extract(rec, &frame, &det_res.faces[0], out_emb);
	stbi_image_free(data);
	t_rec = now_ms();

	if (ret < 0) {
		fprintf(stderr, "Embedding extraction failed for '%s': %d\n",
			img_path, ret);
		return ret;
	}

	printf("[INFO] '%s': score=%.4f | load=%.2fms, detect=%.2fms, embed=%.2fms (total=%.2fms)\n",
	       img_path, det_res.faces[0].score,
	       t_load - t0, t_det - t_load, t_rec - t_det, t_rec - t0);
	return 0;
}

int main(int argc, char *argv[])
{
	const char *det_model = "models/face_detection_yunet_2023mar.onnx";
	const char *rec_model = "models/face_recognition_sface_2021dec.onnx";
	const char *img1_path = (argc > 1) ? argv[1] : "images/face1.jpg";
	const char *img2_path = (argc > 2) ? argv[2] : "images/face2.jpg";

	struct face_detector det = {
		.name = "yunet",
		.ops  = &det_yunet_ort_ops,
	};
	struct face_recognizer rec = {
		.name = "sface",
		.ops  = &rec_sface_ort_ops,
	};
	struct face_embedding emb1 = { 0 }, emb2 = { 0 };
	double t_start, t_init_done, t_infer_done, t_end;
	float sim;
	int ret = 0;

	t_start = now_ms();

	if (face_detector_init(&det, det_model) < 0) {
		fprintf(stderr, "Failed to init detector\n");
		return 1;
	}

	if (face_recognizer_init(&rec, rec_model) < 0) {
		fprintf(stderr, "Failed to init recognizer\n");
		face_detector_cleanup(&det);
		return 1;
	}

	t_init_done = now_ms();
	printf("[TIME] Model load & session init: %.2f ms\n", t_init_done - t_start);

	if (extract_face_from_file(img1_path, &det, &rec, &emb1) < 0 ||
	    extract_face_from_file(img2_path, &det, &rec, &emb2) < 0) {
		ret = 1;
		goto out_cleanup;
	}

	t_infer_done = now_ms();
	sim = face_embedding_cosine_sim(&emb1, &emb2);
	t_end = now_ms();

	printf("\n========================================\n");
	printf("Cosine Similarity : %.4f (Threshold: %.3f)\n",
	       sim, SFACE_COSINE_THRESH);
	printf("Match Result      : %s\n",
	       (sim >= SFACE_COSINE_THRESH) ? "SAME PERSON (UNLOCK)" : "DIFFERENT PERSON");
	printf("----------------------------------------\n");
	printf("Model Init Time   : %.2f ms\n", t_init_done - t_start);
	printf("2-Image Pipeline  : %.2f ms\n", t_infer_done - t_init_done);
	printf("Cosine Compare    : %.4f ms\n", t_end - t_infer_done);
	printf("Total Elapsed     : %.2f ms\n", t_end - t_start);
	printf("========================================\n");

out_cleanup:
	face_recognizer_cleanup(&rec);
	face_detector_cleanup(&det);
	return ret;
}