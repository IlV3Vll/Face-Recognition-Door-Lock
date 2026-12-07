#ifndef ORT_RUNNER_H
#define ORT_RUNNER_H

#include <stddef.h>
#include <stdint.h>

struct ort_context {
    void *priv;
};

int ort_init(struct ort_context* ctx, const char* model_path, int num_threads);

int ort_run(struct ort_context* ctx,
            const char* input_name, const float* input_data, const int64_t* input_shape, size_t shape_len,
            const char* output_name, float* output_buffer, size_t output_len);

void ort_release(struct ort_context* ctx);

#endif