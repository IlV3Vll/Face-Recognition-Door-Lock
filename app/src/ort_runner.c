#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "onnxruntime_c_api.h"
#include "ort_runner.h"

struct ort_priv {
	const OrtApi *api;
	OrtEnv *env;
	OrtSessionOptions *opts;
	OrtSession *session;
	OrtMemoryInfo *mem_info;
};

static int check_ort_status(const OrtApi *api, OrtStatus *st)
{
	if (!st)
		return 0;

	fprintf(stderr, "ort_runner: %s\n", api->GetErrorMessage(st));
	api->ReleaseStatus(st);
	return -EIO;
}

int ort_runner_init(struct ort_context *ctx, const char *model_path,
		    int num_threads)
{
	struct ort_priv *priv;
	const OrtApi *api;
	int ret;

	if (!ctx || !model_path)
		return -EINVAL;

	api = OrtGetApiBase()->GetApi(ORT_API_VERSION);
	if (!api)
		return -ENODEV;

	priv = calloc(1, sizeof(*priv));
	if (!priv)
		return -ENOMEM;

	priv->api = api;

	ret = check_ort_status(api, api->CreateEnv(ORT_LOGGING_LEVEL_WARNING,
						   "linux_arm64_app",
						   &priv->env));
	if (ret)
		goto err_free;

	ret = check_ort_status(api, api->CreateSessionOptions(&priv->opts));
	if (ret)
		goto err_env;

	if (num_threads > 0) {
		ret = check_ort_status(api,
				       api->SetIntraOpNumThreads(priv->opts,
								 num_threads));
		if (ret)
			goto err_opts;
	}

	ret = check_ort_status(api, api->CreateSession(priv->env, model_path,
						       priv->opts,
						       &priv->session));
	if (ret)
		goto err_opts;

	ret = check_ort_status(api,
			       api->CreateCpuMemoryInfo(OrtArenaAllocator,
							OrtMemTypeDefault,
							&priv->mem_info));
	if (ret)
		goto err_session;

	ctx->priv = priv;
	return 0;

err_session:
	api->ReleaseSession(priv->session);
err_opts:
	api->ReleaseSessionOptions(priv->opts);
err_env:
	api->ReleaseEnv(priv->env);
err_free:
	free(priv);
	return ret;
}

int ort_runner_run(struct ort_context *ctx,
		   const char *input_name, const float *input_data,
		   const int64_t *input_shape, size_t shape_len,
		   const char *output_name, float *output_buf,
		   size_t output_len)
{
	struct ort_priv *priv;
	const OrtApi *api;
	OrtValue *in_tensor = NULL;
	OrtValue *out_tensor = NULL;
	const char *in_names[1];
	const char *out_names[1];
	float *out_ptr = NULL;
	size_t elem_cnt = 1;
	size_t i;
	int ret;

	if (!ctx || !ctx->priv || !input_data || !output_buf)
		return -EINVAL;

	priv = ctx->priv;
	api = priv->api;

	for (i = 0; i < shape_len; i++)
		elem_cnt *= (size_t)input_shape[i];

	ret = check_ort_status(api,
			       api->CreateTensorWithDataAsOrtValue(
				       priv->mem_info, (void *)input_data,
				       elem_cnt * sizeof(float),
				       input_shape, shape_len,
				       ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
				       &in_tensor));
	if (ret)
		return ret;

	in_names[0] = input_name;
	out_names[0] = output_name;

	ret = check_ort_status(api,
			       api->Run(priv->session, NULL,
					in_names,
					(const OrtValue * const *)&in_tensor, 1,
					out_names, 1, &out_tensor));
	api->ReleaseValue(in_tensor);
	if (ret)
		return ret;

	ret = check_ort_status(api,
			       api->GetTensorMutableData(out_tensor,
							 (void **)&out_ptr));
	if (!ret && out_ptr)
		memcpy(output_buf, out_ptr, output_len * sizeof(float));

	api->ReleaseValue(out_tensor);
	return ret;
}

int ort_runner_run_multi(struct ort_context *ctx,
			 const struct ort_tensor_io *inputs, size_t num_inputs,
			 struct ort_tensor_io *outputs, size_t num_outputs)
{
	struct ort_priv *priv;
	const OrtApi *api;
	OrtValue **in_tensors = NULL;
	OrtValue **out_tensors = NULL;
	const char **in_names = NULL;
	const char **out_names = NULL;
	size_t i;
	int ret = 0;

	if (!ctx || !ctx->priv || !inputs || !outputs ||
	    num_inputs == 0 || num_outputs == 0)
		return -EINVAL;

	priv = ctx->priv;
	api = priv->api;

	in_tensors  = calloc(num_inputs, sizeof(OrtValue *));
	out_tensors = calloc(num_outputs, sizeof(OrtValue *));
	in_names    = calloc(num_inputs, sizeof(const char *));
	out_names   = calloc(num_outputs, sizeof(const char *));
	if (!in_tensors || !out_tensors || !in_names || !out_names) {
		ret = -ENOMEM;
		goto out_free_arrays;
	}

	/* 1. 입력 텐서 배열 생성 */
	for (i = 0; i < num_inputs; i++) {
		size_t cnt = inputs[i].elem_count;
		if (cnt == 0) {
			size_t d;
			cnt = 1;
			for (d = 0; d < inputs[i].shape_len; d++)
				cnt *= (size_t)inputs[i].shape[d];
		}

		in_names[i] = inputs[i].name;
		ret = check_ort_status(api,
				       api->CreateTensorWithDataAsOrtValue(
					       priv->mem_info,
					       (void *)inputs[i].data,
					       cnt * sizeof(float),
					       inputs[i].shape,
					       inputs[i].shape_len,
					       ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
					       &in_tensors[i]));
		if (ret)
			goto out_release_tensors;
	}

	for (i = 0; i < num_outputs; i++)
		out_names[i] = outputs[i].name;

	/* 2. 추론 실행 */
	ret = check_ort_status(api,
			       api->Run(priv->session, NULL,
					in_names,
					(const OrtValue * const *)in_tensors,
					num_inputs,
					out_names, num_outputs,
					out_tensors));
	if (ret)
		goto out_release_tensors;

	/* 3. 출력 텐서 데이터를 호출부 버퍼로 복사 */
	for (i = 0; i < num_outputs; i++) {
		float *out_ptr = NULL;
		ret = check_ort_status(api,
				       api->GetTensorMutableData(out_tensors[i],
								 (void **)&out_ptr));
		if (ret)
			goto out_release_tensors;

		if (out_ptr && outputs[i].data && outputs[i].elem_count > 0)
			memcpy(outputs[i].data, out_ptr,
			       outputs[i].elem_count * sizeof(float));
	}

out_release_tensors:
	for (i = 0; i < num_inputs; i++) {
		if (in_tensors[i])
			api->ReleaseValue(in_tensors[i]);
	}
	for (i = 0; i < num_outputs; i++) {
		if (out_tensors[i])
			api->ReleaseValue(out_tensors[i]);
	}

out_free_arrays:
	free(out_names);
	free(in_names);
	free(out_tensors);
	free(in_tensors);
	return ret;
}

void ort_runner_cleanup(struct ort_context *ctx)
{
	struct ort_priv *priv;
	const OrtApi *api;

	if (!ctx || !ctx->priv)
		return;

	priv = ctx->priv;
	api = priv->api;

	if (priv->mem_info)
		api->ReleaseMemoryInfo(priv->mem_info);
	if (priv->session)
		api->ReleaseSession(priv->session);
	if (priv->opts)
		api->ReleaseSessionOptions(priv->opts);
	if (priv->env)
		api->ReleaseEnv(priv->env);

	free(priv);
	ctx->priv = NULL;
}