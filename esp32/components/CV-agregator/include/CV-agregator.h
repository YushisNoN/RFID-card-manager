#ifdef __cplusplus
extern "C" {
#endif

struct result {
    uint32_t category;
    double   score;
    uint32_t x, y;   
    uint32_t cnt;   
};

struct result_vector {
    uint32_t size;     
    uint32_t capacity;  
    struct result *vector;
};



extern struct result_vector agr_vector;
extern SemaphoreHandle_t xMutex;

void agregate(struct result_vector results);

int push(struct result_vector *v, struct result res);

void refresh(void);

void init(void);
void process(void);

int get_results(void);

#ifdef __cplusplus
}
#endif