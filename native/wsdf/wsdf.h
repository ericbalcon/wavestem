// C interface of the wsdf Rust library (DeepFilterNet3, model built in). 48 kHz mono.
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct WsDf WsDf;
WsDf* wsdf_create(float atten_lim_db, float post_filter_beta);
size_t wsdf_frame_length(WsDf* st);
float wsdf_process(WsDf* st, const float* input, float* output);
void wsdf_free(WsDf* st);
#ifdef __cplusplus
}
#endif
