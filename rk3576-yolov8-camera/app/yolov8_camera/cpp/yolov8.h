// Copyright (c) 2023 by Rockchip Electronics Co., Ltd. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#ifndef _RKNN_DEMO_YOLOV8_H_
#define _RKNN_DEMO_YOLOV8_H_

#include "rknn_api.h"
#include "common.h"

#include <stddef.h>

#if defined(RV1106_1103)
typedef struct {
    char *dma_buf_virt_addr;
    int dma_buf_fd;
    int size;
} rknn_dma_buf;
#endif

// 一次加载，多帧复用。上下文和张量属性由 Detector 通过 release_yolov8_model 释放。
typedef struct {
    rknn_context rknn_ctx;
    rknn_input_output_num io_num;
    rknn_tensor_attr *input_attrs;
    rknn_tensor_attr *output_attrs;
#if defined(RV1106_1103)
    rknn_tensor_mem *input_mems[1];
    rknn_tensor_mem *output_mems[9];
    rknn_dma_buf img_dma_buf;
#endif
#if defined(ZERO_COPY)
    rknn_tensor_mem *input_mems[1];
    rknn_tensor_mem *output_mems[9];
    rknn_tensor_attr *input_native_attrs;
    rknn_tensor_attr *output_native_attrs;
#endif
    int model_channel;
    int model_width;
    int model_height;
    int model_input_bytes; // 初始化时校验并计算的单帧 RGB888 字节数。
    bool is_quant;
} rknn_app_context_t;

#include "postprocess.h"

/**
 * @brief 加载 RKNN 模型并记录输入尺寸、输出布局和量化信息。
 * @param[in] model_path 模型文件路径。
 * @param[out] app_ctx 调用方提供的空上下文，成功后供连续推理使用。
 * @return 成功返回 0，模型加载或属性查询失败返回负值。
 */
int init_yolov8_model(const char *model_path, rknn_app_context_t *app_ctx);

/** @brief 释放张量属性和 RKNN 上下文。调用前须确保没有正在执行的推理。 */
int release_yolov8_model(rknn_app_context_t *app_ctx);

/**
 * @brief 对一帧图像执行等比缩放补边、RKNN 推理和检测框解码。
 * @param[in] app_ctx 已初始化的模型上下文，同一上下文的推理调用须串行执行。
 * @param[in] img 待检测的原图，调用方在推理期间保持像素有效。
 * @param[out] input_buffer 调用方独占的可写 RGB 空间，只在本次调用期间借用。
 * @param[in] input_capacity 缓冲区容量（字节），至少为 model_input_bytes。
 * @param[out] od_results 原图坐标下的检测框、类别和置信度。
 * @return 成功返回 0，预处理或 RKNN 调用失败返回负值。目标数见 od_results->count。
 */
int inference_yolov8_model(rknn_app_context_t *app_ctx, image_buffer_t *img,
                           unsigned char *input_buffer, size_t input_capacity,
                           object_detect_result_list *od_results);

#endif //_RKNN_DEMO_YOLOV8_H_
