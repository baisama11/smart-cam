#ifndef _RKNN_YOLOV8_DEMO_POSTPROCESS_H_
#define _RKNN_YOLOV8_DEMO_POSTPROCESS_H_

#include <stdint.h>
#include <vector>
#include "rknn_api.h"
#include "common.h"
#include "image_utils.h"

#define OBJ_NAME_MAX_SIZE 64
#define OBJ_NUMB_MAX_SIZE 128
#define OBJ_CLASS_NUM 80
#define NMS_THRESH 0.45
#define BOX_THRESH 0.25

// box 使用原图像素坐标，cls_id 是类别表下标，prop 为置信度。
typedef struct {
    image_rect_t box;
    float prop;
    int cls_id;
} object_detect_result;

typedef struct {
    int id;
    int count;
    object_detect_result results[OBJ_NUMB_MAX_SIZE];
} object_detect_result_list;

/** @brief 从当前工作目录下的 model 子目录加载类别表。 */
int init_post_process();
/** @brief 释放全局类别表，须等所有绘制操作完成后再调用。 */
void deinit_post_process();
/** @brief 根据模型输出的类别编号查名称。返回的字符串由后处理模块管理。 */
char *coco_cls_to_name(int cls_id);

/**
 * @brief 解码三个尺度的输出，对同类候选框做非极大值抑制（NMS），再还原坐标。
 * @param[in] app_ctx 包含输入尺寸和输出张量属性的模型上下文。
 * @param[in] outputs RKNN 输出，须在释放输出缓冲区之前完成解码。
 * @param[in] letter_box 本帧预处理记录的缩放比例和补边量。
 * @param[in] conf_threshold 候选框的置信度阈值。
 * @param[in] nms_threshold 同类候选框的交并比阈值。
 * @param[out] od_results 筛选后保留的目标，count 为 0 表示没有目标。
 * @return 处理成功返回 0，不支持的模型配置可返回负值。
 */
int post_process(rknn_app_context_t *app_ctx, void *outputs, letterbox_t *letter_box,
                 float conf_threshold, float nms_threshold, object_detect_result_list *od_results);

void deinitPostProcess();
#endif //_RKNN_YOLOV8_DEMO_POSTPROCESS_H_
