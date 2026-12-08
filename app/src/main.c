#include <stdio.h>
#include <stdlib.h>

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

static int extract_face_from_file(const char *img_path,
				  struct face_detector *det,
				  struct face_recognizer *rec,
				  struct face_embedding *out_emb)
{
	uint8_t *data = NULL;
	int w = 0, h = 0, ch = 0, ret;
	struct img_frame frame;
	struct detect_result det_res = { 0 };

	data = stbi_load(img_path, &w, &h, &ch, 3);
	if (!data) {
		fprintf(stderr, "Failed to load '%s': %s\n",
			img_path, stbi_failure_reason());
		return -1;
	}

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

	ret = face_recognizer_extract(rec, &frame, &det_res.faces[0], out_emb);
	stbi_image_free(data);

	if (ret < 0) {
		fprintf(stderr, "Embedding extraction failed for '%s': %d\n",
			img_path, ret);
		return ret;
	}

	printf("[INFO] '%s': face detected (score=%.4f), embedding dim=%d\n",
	       img_path, det_res.faces[0].score, out_emb->dim);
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
	float sim;
	int ret = 0;

	if (face_detector_init(&det, det_model) < 0) {
		fprintf(stderr, "Failed to init detector\n");
		return 1;
	}

	if (face_recognizer_init(&rec, rec_model) < 0) {
		fprintf(stderr, "Failed to init recognizer\n");
		face_detector_cleanup(&det);
		return 1;
	}

	if (extract_face_from_file(img1_path, &det, &rec, &emb1) < 0 ||
	    extract_face_from_file(img2_path, &det, &rec, &emb2) < 0) {
		ret = 1;
		goto out_cleanup;
	}

	sim = face_embedding_cosine_sim(&emb1, &emb2);
	printf("\n========================================\n");
	printf("Cosine Similarity : %.4f (Threshold: %.3f)\n",
	       sim, SFACE_COSINE_THRESH);
	printf("Match Result      : %s\n",
	       (sim >= SFACE_COSINE_THRESH) ? "SAME PERSON (UNLOCK)" : "DIFFERENT PERSON");
	printf("========================================\n");

out_cleanup:
	face_recognizer_cleanup(&rec);
	face_detector_cleanup(&det);
	return ret;
}