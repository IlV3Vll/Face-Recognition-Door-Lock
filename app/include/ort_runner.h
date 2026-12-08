#ifndef ORT_RUNNER_H
#define ORT_RUNNER_H

#include <stddef.h>
#include <stdint.h>

struct ort_context {
    void *priv;
};

struct ort_tensor_io {
	const char *name;
	float *data;
	const int64_t *shape;
	size_t shape_len;
	size_t elem_count;
};

int ort_runner_init(struct ort_context* ctx, const char* model_path, int num_threads);

int ort_runner_run(struct ort_context* ctx,
            const char* input_name, const float* input_data, const int64_t* input_shape, size_t shape_len,
            const char* output_name, float* output_buffer, size_t output_len);

int ort_runner_run_multi(struct ort_context *ctx,
			 const struct ort_tensor_io *inputs, size_t num_inputs,
			 struct ort_tensor_io *outputs, size_t num_outputs);

void ort_runner_cleanup(struct ort_context* ctx);

#endif