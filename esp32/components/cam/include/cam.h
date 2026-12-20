#include "esp_err.h"
#include "esp_camera.h"

esp_err_t camera_init(void);
camera_fb_t *get_image(void);
void free_image(camera_fb_t *fb);