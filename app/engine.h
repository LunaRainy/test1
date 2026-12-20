#pragma once
#include <stdbool.h>
#include <stdint.h>

/* 16 位比较寄存器必须能写入整个周期长度，才能无毛刺地强制为有效电平。
 * 最短周期留给中断 72000 个 CPU 时钟。单位：时间 µs、频率 mHz、占空比 0.01%。 */
#define MIN_US       1000u
#define MAX_US      65535u
#define MAX_POINTS    128u
#define MAX_FRAMES 1000000u
#define MAX_REPS    65535u
#define MAX_WAIT_MS 600000u
#define MARK_US        10u

typedef enum {
    STOP, RUN, HIGH, LOW, OLD_IDLE, NEW_IDLE,
    DROP, SINGLE, SHIFT, ON, OFF, NORMAL, LOST, RECOVER, WAIT, STAGE_COUNT
} Stage;

typedef struct {
    uint32_t mhz;          /* 0 指定固定周期，否则使用余数累加实现分数周期 */
    uint32_t period, rem;  /* 短周期和 10^9 / mhz 的余数 */
    uint32_t width, duty;  /* duty=0 采用固定宽度；否则按实际周期四舍五入 */
    bool low;              /* true 为低有效 */
} Wave;

typedef struct {
    uint32_t normal, lost, recover, reps, wait_ms, count;
    uint16_t widths[MAX_POINTS];
} Plan;

typedef struct {
    Wave wave;
    Stage base;            /* 当前手动输出，有限测试完成后恢复 RUN */
    Plan plan;
} Settings;

typedef struct {
    Wave wave;
    Stage start;
    uint32_t a, b, reps;   /* DROP 帧数 / SINGLE 宽度 / SHIFT 新周期 / ON、OFF 帧数 */
    Plan plan;             /* 测试期间使用副本，保证每个阶段的计数和目标不会被改写 */
} Request;

typedef struct {
    Stage stage;
    uint32_t period, ccr, left, point, rep, target;
    bool low, first, done;
} Frame;

typedef struct {
    Request job;
    Stage stage;
    uint32_t frac, left, point, rep, wait_frames;
    bool old_low, first, done;
} Engine;

void defaults(Settings *s);
bool set_freq(Wave *w, uint32_t mhz);
bool set_period(Wave *w, uint32_t us);
bool valid_wave(const Wave *w);
uint32_t pulse(const Wave *w, uint32_t period);
bool valid_plan(const Plan *p, const Wave *w);
bool testing(Stage s);
const char *stage_name(Stage s);
void engine_init(Engine *e, const Wave *w);
void engine_submit(Engine *e, const Request *r);
Frame engine_next(Engine *e);
