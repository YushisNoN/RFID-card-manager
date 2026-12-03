#include <stdio.h>
#include "CV.h"
#include "coco_detect.hpp"
#include "dl_image.hpp"
#include "esp_camera.h"
#include "CV-agregator.h"

COCODetect *detect = NULL;


extern "C" void init_detect(void)
{
    detect = new COCODetect(COCODetect::YOLO11N_320_S8_V1);
}


uint32_t process_jpeg_image(dl::image::jpeg_img_t jpeg_img, uint32_t coco_class){

    auto img = dl::image::sw_decode_jpeg(jpeg_img, dl::image::DL_IMAGE_PIX_TYPE_RGB888);

    std::list<dl::detect::result_t> &res = detect->run(img);

    uint32_t cnt = 0;

    for(auto &result : res){
        printf("Category: %d, Score: %f, Box: [%d, %d, %d, %d]\n", result.category, result.score, result.box[0], result.box[1], result.box[2], result.box[3]);
        if(result.category == coco_class){
            cnt += 1;
        }
    }

    return cnt;
}

extern "C" uint32_t process_image_from_camera(camera_fb_t *fb, uint32_t coco_class){

    dl::image::jpeg_img_t jpeg_img = {.data=fb->buf, .data_len =fb->len};

    return process_jpeg_image(jpeg_img, coco_class);

}

extern "C" uint32_t process_image_from_mem(uint8_t *start, uint32_t len, uint32_t coco_class){

    dl::image::jpeg_img_t jpeg_img = {.data=start, .data_len = len};

    return process_jpeg_image(jpeg_img, coco_class);

}



extern "C" void deinit_detect(void)
{
    delete detect;
}

struct result_vector process_rgb565_image(camera_fb_t *fb) {
    // 3. Формируем img_t для детектора
    dl::image::img_t img;
    img.data     = fb->buf;
    img.width    = fb->width;
    img.height   = fb->height;
    img.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565BE;

    // 4. Запускаем детектор
    std::list<dl::detect::result_t> &res = detect->run(img);

    result_vector results = {0, 0, NULL};
    printf("Detected : %d\n", res.size());
    for (auto &box : res) {

        struct result r = {
            .category = static_cast<uint32_t>(box.category),
            .score    = box.score,
            .x        = static_cast<uint32_t>((box.box[0] + box.box[2]) / 2),
            .y        = static_cast<uint32_t>((box.box[1] + box.box[3]) / 2),
            .cnt      = 1u,
        };
        push(&results, r);
    }


    return results;
}