#include <stdio.h>
#include "cam.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "driver/gpio.h"



static const char *TAG = "CAM";
#define CAM_PIN_PWDN    -1
#define CAM_PIN_RESET   -1
#define CAM_PIN_XCLK    -1
#define CAM_PIN_SIOD    21
#define CAM_PIN_SIOC    20


// ban 16 9 46 8 18 17 15 
// good 46 3

#define CAM_PIN_D7      46 //+ 
#define CAM_PIN_D6      11 //+
#define CAM_PIN_D5      3 //+
#define CAM_PIN_D4      14 //41
#define CAM_PIN_D3      10 //41 + 10
#define CAM_PIN_D2      45 //42
#define CAM_PIN_D1      40
#define CAM_PIN_D0      39

#define CAM_PIN_HREF    48
#define CAM_PIN_VSYNC   47

#define CAM_PIN_PCLK    13

static camera_config_t camera_config = {
    .pin_pwdn  = CAM_PIN_PWDN,
    .pin_reset = CAM_PIN_RESET,
    .pin_xclk = CAM_PIN_XCLK,
    .pin_sccb_sda = CAM_PIN_SIOD,
    .pin_sccb_scl = CAM_PIN_SIOC,

    .pin_d7 = CAM_PIN_D7,
    .pin_d6 = CAM_PIN_D6,
    .pin_d5 = CAM_PIN_D5,
    .pin_d4 = CAM_PIN_D4,
    .pin_d3 = CAM_PIN_D3,
    .pin_d2 = CAM_PIN_D2,
    .pin_d1 = CAM_PIN_D1,
    .pin_d0 = CAM_PIN_D0,
    .pin_vsync = CAM_PIN_VSYNC,
    .pin_href = CAM_PIN_HREF,
    .pin_pclk = CAM_PIN_PCLK,

    .xclk_freq_hz = 20000000,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,

    .pixel_format = PIXFORMAT_RGB565,
    .frame_size = FRAMESIZE_HVGA,
    //.jpeg_quality = 12,
    .fb_count = 1,
    .fb_location = CAMERA_FB_IN_PSRAM,
};

#include <stdlib.h>
#include <string.h>


esp_err_t camera_init(){


    printf("Staring init\n");
    esp_err_t err = esp_camera_init(&camera_config);
    printf("Ended init\n");
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera Init Failed");
        return err;
    }

    return ESP_OK;
}


camera_fb_t *get_image(void){

    camera_fb_t * fb = esp_camera_fb_get();
    if (!fb) {
        ESP_LOGE(TAG, "Camera Capture Failed");
        return NULL;
    }

    /*printf("Captured\n");

    for(int i = 0; i < fb->len; ++i){
        printf("%02x", fb->buf[i]);
    }

    printf("\n");
    */


    return fb;
}

void free_image(camera_fb_t *fb){
    if(fb != NULL){
        esp_camera_fb_return(fb);
    }
}

