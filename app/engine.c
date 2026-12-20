#include "engine.h"
#include <string.h>

/* 这些是发生器的起始激励，既不指定模组电平，也不预设 Sensor 能识别的阈值。
 * STOP 只用于定时器初始化。PB12 悬空时连续输出基准 PWM，接地时执行自动扫描。 */
void defaults(Settings *s)
{
    static const uint16_t scan[] = {
        50,100,150,180,190,199,200,201,210,220,250,300,400,600,750,
        790,799,800,801,810,825,850,875,900,925,950,975,990,999,1000,
        1001,1010,1050,1100,1200,1500,2000
    };
    *s = (Settings){.base=STOP, .wave={.width=1500},
                    .plan={.normal=12, .lost=6, .recover=6, .reps=3, .wait_ms=200}};
    set_freq(&s->wave, 30000);
    s->plan.count = sizeof scan / sizeof scan[0];
    memcpy(s->plan.widths, scan, sizeof scan);
}

const char *stage_name(Stage s)
{
    static const char *const labels[STAGE_COUNT] = {
        "STOP","RUN","HIGH","LOW","OLD_IDLE","NEW_IDLE","DROP","SINGLE",
        "SHIFT","ON","OFF","NORMAL","LOST","RECOVER","WAIT"
    };
    return (unsigned)s < STAGE_COUNT ? labels[s] : "?";
}

bool testing(Stage s) { return s >= OLD_IDLE; }

/* TIM3 每个 tick 为 1 µs。频率按毫赫兹传入，周期 = 10^9 / f_mHz。
 * 先验证无除零、长短两种周期均可表示。30 Hz 得到 q=33333，r=10000。
 * 每帧累加 r，满 f_mHz 后补 1 tick，三帧恰好 100000 µs，不累计舍入误差。 */
bool set_freq(Wave *w, uint32_t mhz)
{
    if (!mhz) return false;
    uint32_t q = 1000000000u / mhz, r = 1000000000u % mhz;
    if (q < MIN_US || q > MAX_US || (q == MAX_US && r)) return false;
    w->mhz = mhz;
    w->period = q;
    w->rem = r;
    return true;
}

bool set_period(Wave *w, uint32_t us)
{
    if (us < MIN_US || us > MAX_US) return false;
    w->period = us;
    w->mhz = w->rem = 0;
    return true;
}

uint32_t pulse(const Wave *w, uint32_t period)
{
    /* 最大乘积 65535 × 9999，加上舍入项也不会超过 uint32_t。 */
    return w->duty ? (period * w->duty + 5000u) / 10000u : w->width;
}

bool valid_wave(const Wave *w)
{
    if (w->period < MIN_US || w->period > MAX_US || w->duty >= 10000u) return false;
    uint32_t longest = w->period + (w->rem != 0);
    if (longest > MAX_US) return false;
    uint32_t a = pulse(w,w->period), b = pulse(w,longest);
    return a && a < w->period && b && b < longest;
}

bool valid_plan(const Plan *p, const Wave *w)
{
    if (!valid_wave(w) || !p->count || p->count > MAX_POINTS ||
        !p->normal || !p->lost || !p->recover || !p->reps ||
        p->normal > MAX_FRAMES || p->lost > MAX_FRAMES || p->recover > MAX_FRAMES ||
        p->reps > MAX_REPS || p->wait_ms > MAX_WAIT_MS) return false;
    for (uint32_t i=0; i<p->count; i++)
        if (!p->widths[i] || p->widths[i] >= w->period) return false;
    return true;
}

void engine_init(Engine *e, const Wave *w)
{
    *e = (Engine){.job={.wave=*w, .start=STOP}, .stage=STOP};
}

static void enter(Engine *e, Stage stage, uint32_t frames)
{
    e->stage = stage;
    e->left = frames;
    e->first = true;      /* 通知主循环在该帧真正输出时打印日志 */
}

static void begin(Engine *e)
{
    const Request *r = &e->job;
    switch (r->start) {
    case DROP: case ON: enter(e,r->start,r->a); break;
    case SINGLE: case SHIFT: enter(e,r->start,1); break;
    case NORMAL: enter(e,NORMAL,r->plan.normal); break;
    default: enter(e,r->start,0); break;    /* 0 为无期限的手动输出 */
    }
}

void engine_submit(Engine *e, const Request *r)
{
    /* 只从更新中断调用。旧周期已经完整装入硬件，此处只规划下一帧。
     * 改脉宽、停止或丢帧都不重置分频余数，保持原有帧网格。 */
    e->old_low = e->job.wave.low;
    if (e->job.wave.mhz != r->wave.mhz) e->frac = 0;
    e->job = *r;
    e->done = false;
    e->point = 0;
    e->rep = 1;
    /* 向上取整为完整周期。分数频率任意连续 N 帧的总时长至少为
     * floor(N×10^9/f_mHz) µs。先乘后除使用 64 位，30 Hz 的 200 ms 正好 6 帧。 */
    if (r->wave.mhz)
        e->wait_frames = (uint32_t)(((uint64_t)r->plan.wait_ms*r->wave.mhz+999999u)/1000000u);
    else
        e->wait_frames = (r->plan.wait_ms*1000u+r->wave.period-1u)/r->wave.period;
    if (e->old_low != r->wave.low) enter(e,OLD_IDLE,1);
    else begin(e);
}

static void finish(Engine *e)
{
    enter(e,RUN,0);
    e->done = true;
}

/* 每产生一个完整帧描述只减一次，先借出最后一帧，再切换阶段。
 * 同一宽度重复 reps 轮后才换点。每轮从 NORMAL 重新稳定，LOST 完整隔离，
 * RECOVER 不依据假设的 Sensor 状态提前结束；仅在两轮之间插入 WAIT。 */
static void advance(Engine *e)
{
    const Plan *p = &e->job.plan;
    switch (e->stage) {
    case OLD_IDLE: enter(e,NEW_IDLE,1); break;
    case NEW_IDLE: begin(e); break;
    case ON: enter(e,OFF,e->job.b); break;
    case OFF:
        if (e->job.reps && e->rep >= e->job.reps) finish(e);
        else { e->rep++; enter(e,ON,e->job.a); }
        break;
    case NORMAL: enter(e,LOST,p->lost); break;
    case LOST: enter(e,RECOVER,p->recover); break;
    case RECOVER:
        if (e->rep == p->reps && e->point+1u == p->count) { finish(e); break; }
        if (e->wait_frames) { enter(e,WAIT,e->wait_frames); break; }
        /* fall through */
    case WAIT:
        if (++e->rep > p->reps) { e->rep=1; e->point++; }
        enter(e,NORMAL,p->normal);
        break;
    default: finish(e); break; /* DROP、SINGLE、SHIFT 自动返回基准 PWM */
    }
}

Frame engine_next(Engine *e)
{
    const Wave *w = &e->job.wave;
    uint32_t period = w->period;
    e->frac += w->rem;
    if (w->mhz && e->frac >= w->mhz) { e->frac -= w->mhz; period++; }
    /* SHIFT 只改变一次相邻有效沿的间隔，后续相位随之平移，沿用原宽度或占空比规则。 */
    if (e->stage == SHIFT) period = e->job.a;
    Frame f = {.stage=e->stage, .period=period, .left=e->left,
               .first=e->first, .done=e->done, .low=w->low, .rep=e->rep};
    if (f.stage == OLD_IDLE) f.low = e->old_low;
    if (f.stage >= NORMAL) {
        f.point = e->point+1;
        f.target = e->job.plan.widths[e->point];
    }
    /* PWM1 向上计数：CNT < CCR 时有效。0 整帧无效，周期值整帧有效。
     * HIGH/LOW 是物理电平；DROP/OFF/LOST 则跟随极性保持无效。 */
    switch (e->stage) {
    case HIGH: f.ccr = f.low ? 0 : period; break;
    case LOW: f.ccr = f.low ? period : 0; break;
    case RUN: case ON: case NORMAL: case WAIT: case SHIFT:
        f.ccr = pulse(w,period); break;
    case SINGLE: f.ccr = e->job.a; break;
    case RECOVER: f.ccr = f.target; break;
    default: f.ccr = 0; break;
    }
    e->first = false;
    e->done = false;
    if (e->left && --e->left == 0) advance(e);
    return f;
}
