#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "CV-agregator.h"

#include "CV.h"
#include "cam.h"

struct result {
    uint32_t category;
    double score;
    uint32_t x, y; // center
    uint32_t cnt; // alreay agregared; 
};

struct result_vector {
    uint32_t size;
    uint32_t capacity;
    struct result *vector;
};

struct triple {
    uint32_t first;
    uint32_t second;
    uint64_t third; 
};

#define MAX_LEN 10ULL

int cnt = 0;

struct result_vector agr_vector = {0, 0, NULL};

int rearrange_vector(struct result_vector *v)
{
    uint32_t new_cap = v->capacity ? v->capacity : 8;
    if (new_cap > UINT32_MAX / 3 * 2)
        return -1;
    new_cap = new_cap * 3 / 2;

    struct result *nw = realloc(v->vector, (size_t)new_cap * sizeof(*nw));
    if (!nw)
        return -1;

    v->vector   = nw;
    v->capacity = new_cap;
    return 0;
}

int push(struct result_vector *v, struct result res)
{
    if (v->size == v->capacity) {
        if (rearrange_vector(v) != 0){
            return 1;
        }
    }

    v->vector[v->size] = res;
    v->size += 1;
    return 0;             
}

int triple_cmp(const void *pa, const void *pb)
{
    const struct triple *a = (const struct triple *)pa;
    const struct triple *b = (const struct triple *)pb;

    if (a->third < b->third) return -1;
    if (a->third > b->third) return  1;

    if (a->first < b->first) return -1;
    if (a->first > b->first) return  1;

    if (a->second < b->second) return -1;
    if (a->second > b->second) return  1;

    return 0;
}

uint64_t dist_sq(const struct result *a, const struct result *b)
{
    int64_t dx = (int64_t)a->x - (int64_t)b->x;
    int64_t dy = (int64_t)a->y - (int64_t)b->y;
    return (uint64_t)(dx * dx + dy * dy);
}

void agregate(struct result_vector results)
{
    cnt += 1;
    if (results.size == 0) return;

    if (agr_vector.size == 0) {

        for (uint32_t i = 0; i < results.size; ++i) push(&agr_vector, results.vector[i]);

        return;
    }

    uint32_t npairs = results.size * agr_vector.size;

    struct triple *triples = malloc(sizeof(struct triple) * npairs);

    if (!triples)return;

    for (uint32_t i = 0; i < results.size; ++i) {
        for (uint32_t j = 0; j < agr_vector.size; ++j) {

            uint32_t k = i * agr_vector.size + j;

            triples[k].second = i;
            triples[k].first  = j;

            uint64_t d2 = dist_sq(&results.vector[i], &agr_vector.vector[j]);

            if (results.vector[i].category == agr_vector.vector[j].category
                && d2 <= MAX_LEN * MAX_LEN) {
                triples[k].third = d2;
            } else {
                triples[k].third = UINT64_MAX;
            }
        }

    }

    if (npairs > 1) qsort(triples, npairs, sizeof(*triples), triple_cmp);

    uint8_t *agr_used = calloc(agr_vector.size, sizeof(uint8_t));
    uint8_t *res_used = calloc(results.size, sizeof(uint8_t));

    if (!agr_used || !res_used) {
        free(agr_used);
        free(res_used);
        free(triples);
        return;
    }

    for (uint64_t i = 0; i < npairs; ++i) {
        if (!agr_used[triples[i].first] && !res_used[triples[i].second] && triples[i].third != UINT64_MAX) {

            agr_used[triples[i].first] = 1;
            res_used[triples[i].second] = 1;

            struct result *trk = &agr_vector.vector[triples[i].first];
            const struct result *det = &results.vector[triples[i].second];

            trk->score += det->score;
            trk->cnt   += 1;
            trk->x = (3 * det->x + 7 * trk->x) / 10;
            trk->y = (3 * det->y + 7 * trk->y) / 10;
        }
    }


    for (uint32_t i = 0; i < results.size; ++i) {
        if (!res_used[i]) push(&agr_vector, results.vector[i]);
    }

    free(agr_used);
    free(res_used);
    free(triples);

}

void refresh(){

    agr_vector.size = 0;
    agr_vector.capacity = 0;

    if(agr_vector.vector){
        free(agr_vector.vector);
    }

    cnt = 0;

    agr_vector.vector = NULL;

}
SemaphoreHandle_t xMutex;
void init(){
    init_detect();
    camera_init();
    xMutex = xSemaphoreCreateMutex();
}



void process(){

    while (1)
    {
        camera_fb_t *fb = get_image();
        if(fb){
            struct result_vector results = process_rgb565_image(fb);
            
            BaseType_t xReture = xSemaphoreTake(xMutex, 1000);
            if(xReture == pdTRUE) {
                agregate(results);
                xSemaphoreGive(xMutex);
                //get_results();
                //refresh();
            }
            free_image(fb);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    

}

int get_results(){

    uint8_t amount = 0;
    
    printf("RESULTS:\n");
    for(int i = 0; i < agr_vector.size; ++i){
        printf("Score:%f Category:%ld\n", (agr_vector.vector[i].score)/(agr_vector.vector[i].cnt), agr_vector.vector[i].category);
        if((agr_vector.vector[i].score)/(cnt) > 0.5){
            amount++;
        }
    }

    return amount;


}
