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

/**
 * @file
 * @brief RKNN 推理接口。启动时加载模型并查询张量属性，每帧复用同一个上下文。
 * 从 inference_yolov8_model 跟踪单帧数据，输出解码见 postprocess.cc。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "yolov8.h"
#include "common.h"
#include "file_utils.h"
#include "image_utils.h"

static void dump_tensor_attr(rknn_tensor_attr *attr)
{
    printf(
        "  index=%d, name=%s, n_dims=%d, dims=[%d, %d, %d, %d], n_elems=%d, size=%d, fmt=%s, type=%s, qnt_type=%s, "
        "zp=%d, scale=%f\n",
        attr->index, attr->name, attr->n_dims, attr->dims[0], attr->dims[1], attr->dims[2],
        attr->dims[3], attr->n_elems, attr->size, get_format_string(attr->fmt),
        get_type_string(attr->type), get_qnt_type_string(attr->qnt_type), attr->zp, attr->scale);
}

int init_yolov8_model(const char *model_path, rknn_app_context_t *app_ctx)
{
    int ret;
    int model_len = 0;
    char *model = NULL;
    rknn_context ctx = 0;

    // RKNN 初始化完成后即可释放从磁盘读取的模型字节。
    model_len = read_data_from_file(model_path, &model);
    if (model == NULL) {
        printf("load_model fail!\n");
        return -1;
    }

    ret = rknn_init(&ctx, model, model_len, 0, NULL);
    free(model);
    if (ret < 0) {
        printf("rknn_init fail! ret=%d\n", ret);
        return -1;
    }

    // 张量数量和布局由模型决定，仅在初始化阶段查询一次。
    rknn_input_output_num io_num;
    ret = rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret != RKNN_SUCC) {
        printf("rknn_query fail! ret=%d\n", ret);
        rknn_destroy(ctx);
        return -1;
    }
    printf("model input num: %d, output num: %d\n", io_num.n_input, io_num.n_output);

    if (io_num.n_input != 1 || io_num.n_output == 0) {
        printf("Expected one image input and at least one YOLOv8 output\n");
        rknn_destroy(ctx);
        return -1;
    }

    // 输入属性决定预处理的目标尺寸。
    printf("input tensors:\n");
    rknn_tensor_attr input_attr{};
    ret = rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &input_attr, sizeof(input_attr));
    if (ret != RKNN_SUCC) {
        printf("rknn_query fail! ret=%d\n", ret);
        rknn_destroy(ctx);
        return -1;
    }
    dump_tensor_attr(&input_attr);

    // 后处理需要输出张量的形状、量化零点和缩放系数。
    printf("output tensors:\n");
    rknn_tensor_attr output_attrs[io_num.n_output];
    memset(output_attrs, 0, sizeof(output_attrs));
    for (int i = 0; i < io_num.n_output; i++) {
        output_attrs[i].index = i;
        ret = rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &(output_attrs[i]), sizeof(rknn_tensor_attr));
        if (ret != RKNN_SUCC) {
            printf("rknn_query fail! ret=%d\n", ret);
            rknn_destroy(ctx);
            return -1;
        }
        dump_tensor_attr(&(output_attrs[i]));
    }

    // 查询完成后将句柄交给调用方，供后续各帧复用。
    app_ctx->rknn_ctx = ctx;

    // 本工程按首个输出的属性选择 INT8 解码或请求浮点输出。
    if (output_attrs[0].qnt_type == RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC &&
        output_attrs[0].type == RKNN_TENSOR_INT8) {
        app_ctx->is_quant = true;
    } else {
        app_ctx->is_quant = false;
    }

    app_ctx->io_num = io_num;
    if (input_attr.n_dims != 4 || input_attr.dims[0] != 1 ||
        (input_attr.fmt != RKNN_TENSOR_NCHW && input_attr.fmt != RKNN_TENSOR_NHWC)) {
        printf("Expected a single NCHW or NHWC image\n");
        release_yolov8_model(app_ctx);
        return -1;
    }
    if (input_attr.fmt == RKNN_TENSOR_NCHW) {
        printf("model is NCHW input fmt\n");
        app_ctx->model_channel = input_attr.dims[1];
        app_ctx->model_height = input_attr.dims[2];
        app_ctx->model_width = input_attr.dims[3];
    } else {
        printf("model is NHWC input fmt\n");
        app_ctx->model_height = input_attr.dims[1];
        app_ctx->model_width = input_attr.dims[2];
        app_ctx->model_channel = input_attr.dims[3];
    }
    // letterbox 输出紧密排列的 RGB888。image_buffer_t::size 是 int，先检查再相乘。
    if (app_ctx->model_channel != 3 || app_ctx->model_width <= 0 || app_ctx->model_height <= 0 ||
        app_ctx->model_width > INT_MAX / 3 / app_ctx->model_height) {
        printf("Invalid YOLOv8 input, expected a single RGB image\n");
        release_yolov8_model(app_ctx);
        return -1;
    }
    app_ctx->model_input_bytes = app_ctx->model_width * app_ctx->model_height * 3;

    app_ctx->input_attrs = (rknn_tensor_attr *)malloc(sizeof(input_attr));
    app_ctx->output_attrs = (rknn_tensor_attr *)malloc(sizeof(output_attrs));
    if (!app_ctx->input_attrs || !app_ctx->output_attrs) {
        printf("Cannot allocate YOLOv8 tensor attributes\n");
        release_yolov8_model(app_ctx);
        return -1;
    }
    *app_ctx->input_attrs = input_attr;
    memcpy(app_ctx->output_attrs, output_attrs, sizeof(output_attrs));

    printf("model input height=%d, width=%d, channel=%d\n", app_ctx->model_height,
           app_ctx->model_width, app_ctx->model_channel);

    return 0;
}

int release_yolov8_model(rknn_app_context_t *app_ctx)
{
    if (app_ctx->input_attrs != NULL) {
        free(app_ctx->input_attrs);
        app_ctx->input_attrs = NULL;
    }
    if (app_ctx->output_attrs != NULL) {
        free(app_ctx->output_attrs);
        app_ctx->output_attrs = NULL;
    }
    if (app_ctx->rknn_ctx != 0) {
        rknn_destroy(app_ctx->rknn_ctx);
        app_ctx->rknn_ctx = 0;
    }
    return 0;
}

int inference_yolov8_model(rknn_app_context_t *app_ctx, image_buffer_t *img,
                           unsigned char *input_buffer, size_t input_capacity,
                           object_detect_result_list *od_results)
{
    if (!app_ctx || !img || !od_results || !input_buffer || !app_ctx->rknn_ctx ||
        app_ctx->io_num.n_input != 1 || app_ctx->io_num.n_output == 0) {
        return -1;
    }
    if (app_ctx->model_input_bytes <= 0 ||
        input_capacity < static_cast<size_t>(app_ctx->model_input_bytes)) {
        printf("YOLOv8 input buffer too small (%zu bytes, need %d)\n", input_capacity,
               app_ctx->model_input_bytes);
        return -1;
    }

    memset(od_results, 0, sizeof(*od_results));
    letterbox_t letter_box{};
    // 只在栈上创建图像描述符。像素始终归 Detector，任何返回路径都不能 free。
    image_buffer_t dst_img{};
    dst_img.width = app_ctx->model_width;
    dst_img.height = app_ctx->model_height;
    dst_img.format = IMAGE_FORMAT_RGB888;
    dst_img.size = app_ctx->model_input_bytes;
    dst_img.virt_addr = input_buffer;
    dst_img.fd = -1;

    // 等比缩放后补边，保存缩放比例和偏移，解码时再映射回原图。
    const int bg_color = 114;
    int ret = convert_image_with_letterbox(img, &dst_img, &letter_box, bg_color);
    if (ret < 0) {
        printf("convert_image_with_letterbox fail! ret=%d\n", ret);
        return -1;
    }

    // 以 NHWC 排列的 RGB 字节提交输入，模型内部布局由 RKNN 处理。
    rknn_input input{};
    input.index = 0;
    input.type = RKNN_TENSOR_UINT8;
    input.fmt = RKNN_TENSOR_NHWC;
    input.size = dst_img.size;
    input.buf = dst_img.virt_addr;

    ret = rknn_inputs_set(app_ctx->rknn_ctx, 1, &input);
    if (ret < 0) {
        printf("rknn_input_set fail! ret=%d\n", ret);
        return -1;
    }

    // 执行当前帧推理。实际读取结果在下面的 rknn_outputs_get。
    ret = rknn_run(app_ctx->rknn_ctx, nullptr);
    if (ret < 0) {
        printf("rknn_run fail! ret=%d\n", ret);
        return -1;
    }

    // 量化分支直接解码整数张量，其他情况由 RKNN 转为浮点。
    rknn_output outputs[app_ctx->io_num.n_output];
    memset(outputs, 0, sizeof(outputs));
    for (int i = 0; i < app_ctx->io_num.n_output; i++) {
        outputs[i].index = i;
        outputs[i].want_float = (!app_ctx->is_quant);
    }
    ret = rknn_outputs_get(app_ctx->rknn_ctx, app_ctx->io_num.n_output, outputs, NULL);
    if (ret < 0) {
        printf("rknn_outputs_get fail! ret=%d\n", ret);
        return ret;
    }

    // 输出仍由 RKNN 持有，在释放前将检测结果写入调用方的 od_results。
    post_process(app_ctx, outputs, &letter_box, BOX_THRESH, NMS_THRESH, od_results);

    // 成功获取的输出须与 rknn_outputs_release 配对。
    rknn_outputs_release(app_ctx->rknn_ctx, app_ctx->io_num.n_output, outputs);

    return ret;
}
