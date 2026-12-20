#include "command.h"
#include <string.h>

/* 串口和 PC 单元测试共用同一解析器。所有转换都在主循环完成。
 * 拒绝符号、溢出、无效后缀和多余的小数位，防止错误参数被悄悄截短。 */
static bool number(const char *s, unsigned digits, uint32_t *out)
{
    uint32_t n = 0;
    if (*s < '0' || *s > '9') return false;
    while (*s >= '0' && *s <= '9') {
        uint32_t d = (uint32_t)(*s++ - '0');
        if (n > (UINT32_MAX-d)/10u) return false;
        n = n*10u+d;
    }
    if (*s == '.') {
        if (!digits || !*++s) return false;
    } else if (*s) return false;
    while (digits--) {
        if (*s && (*s < '0' || *s > '9')) return false;
        uint32_t d = *s ? (uint32_t)(*s++ - '0') : 0;
        if (n > (UINT32_MAX-d)/10u) return false;
        n = n*10u+d;
    }
    if (*s) return false;
    *out = n;
    return true;
}

static bool positive(const char *s, uint32_t max, uint32_t *out)
{
    return number(s,0,out) && *out && *out <= max;
}

static bool polarity(const char *s, bool *low)
{
    if (strcmp(s,"h") && strcmp(s,"l")) return false;
    *low = *s == 'l';
    return true;
}

static bool guard(Stage s) { return s == OLD_IDLE || s == NEW_IDLE; }
#define IS(name) (strcmp(args[0],name)==0)
#define FAIL(msg) return (Reply){CMD_ERROR,msg}
#define OK(kind) return (Reply){kind,NULL}

Reply command(Settings *s, const View *v, char *line, Request *r)
{
    /* 就地分词，不分配堆空间。主循环保证 line 可写且已补 NUL。 */
    char *args[MAX_POINTS+1];
    unsigned n = 0;
    for (char *p=line; *p; ) {
        if (*p == ' ' || *p == '\t') { p++; continue; }
        if (n >= MAX_POINTS+1) FAIL("too many arguments");
        args[n++] = p;
        while (*p && *p!=' ' && *p!='\t') {
            if (*p >= 'A' && *p <= 'Z') *p = (char)(*p-'A'+'a');
            p++;
        }
        if (*p) *p++ = 0;
    }
    if (!n) FAIL("empty");
    if (IS("help") && n==1) OK(HELP);
    if (IS("status") && n==1) OK(STATUS);
    if (IS("show") && n==1) OK(SHOW);
    if (IS("log") && n==2) {
        if (!strcmp(args[1],"0")) OK(QUIET);
        if (!strcmp(args[1],"1")) OK(VERBOSE);
        FAIL("log 0|1");
    }

    /* 保留一个待提交槽。已预装载的帧不可撤销，避免串口抢在 UEV 前改寄存器。
     * 极性过渡必须走完两个空闲周期。普通测试允许用 stop 或 abort 提前结束。 */
    Stage now=v->active.stage, next=v->armed.stage;
    if (v->pending || guard(now) || guard(next)) FAIL("busy; wait for applied event");
    if ((testing(now) || testing(next)) && !IS("stop") && !IS("abort"))
        FAIL("test busy; stop or abort first");

    Settings t = *s;
    Wave *w = &t.wave;
    Plan *p = &t.plan;
    uint32_t a=0,b=0,c=0;
    *r = (Request){.start=t.base};
    /* 表和阶段设置先写本地副本；整条命令通过校验才提交，失败不改变上一次配置。 */
    if (IS("plan") && n==6) {
        if (!positive(args[1],MAX_FRAMES,&p->normal) ||
            !positive(args[2],MAX_FRAMES,&p->lost) ||
            !positive(args[3],MAX_FRAMES,&p->recover) ||
            !positive(args[4],MAX_REPS,&p->reps) ||
            !number(args[5],0,&p->wait_ms) || p->wait_ms>MAX_WAIT_MS)
            FAIL("plan normal lost recover repeats wait_ms");
        *s=t; OK(SAVED);
    } else if (IS("list") && n>=2) {
        p->count = n-1;
        for (unsigned i=0; i<p->count; i++) {
            if (!positive(args[i+1],w->period-1,&a)) FAIL("invalid list width");
            p->widths[i] = (uint16_t)a;
        }
        *s=t; OK(SAVED);
    } else if (IS("range") && n==4) {
        if (!positive(args[1],w->period-1,&a) || !positive(args[2],w->period-1,&b) ||
            !positive(args[3],MAX_US,&c) || b<a || (b-a)%c || (b-a)/c>=MAX_POINTS)
            FAIL("need inclusive range, exact step, <=128 points");
        p->count=(b-a)/c+1;
        for (unsigned i=0;i<p->count;i++) p->widths[i]=(uint16_t)(a+i*c);
        *s=t; OK(SAVED);
    } else if (IS("preset") && n==1) {
        Settings d;
        defaults(&d);
        if (!valid_plan(&d.plan,w)) FAIL("preset width >= period");
        s->plan=d.plan; OK(SAVED);
    } else if ((IS("freq") && n==2) || (IS("config") && n==4)) {
        if (!number(args[1],3,&a) || !set_freq(w,a)) FAIL("frequency in Hz, 15.260..1000");
        if (n==4) {
            if (!positive(args[2],MAX_US,&w->width) || !polarity(args[3],&w->low))
                FAIL("config Hz width_us H|L");
            w->duty=0;
        }
    } else if (IS("period") && n==2) {
        if (!number(args[1],0,&a) || !set_period(w,a)) FAIL("period 1000..65535 us");
    } else if (IS("width") && n==2) {
        if (!positive(args[1],MAX_US,&w->width)) FAIL("width in us");
        w->duty=0;
    } else if (IS("duty") && n==2) {
        if (!number(args[1],2,&w->duty) || !w->duty || w->duty>=10000u)
            FAIL("duty in percent, 0 < duty < 100");
    } else if (IS("pol") && n==2) {
        if (!polarity(args[1],&w->low)) FAIL("pol H|L");
    } else if (IS("start") && n==1) r->start=RUN;
    else if (IS("stop") && n==1) r->start=STOP;
    else if (IS("high") && n==1) r->start=HIGH;
    else if (IS("low") && n==1) r->start=LOW;
    else if (IS("abort") && n==1) r->start=RUN;
    else if ((IS("drop") || IS("single") || IS("interval")) && n==2) {
        if (now!=RUN || next!=RUN) FAIL("start PWM first");
        if (IS("drop")) {
            if (!positive(args[1],MAX_FRAMES,&r->a)) FAIL("drop frames 1..1000000");
            r->start=DROP;
        } else if (IS("single")) {
            if (!positive(args[1],w->period-1,&r->a)) FAIL("single width outside period");
            r->start=SINGLE;
        } else {
            if (!positive(args[1],MAX_US,&r->a) || r->a<MIN_US ||
                !pulse(w,r->a) || pulse(w,r->a)>=r->a) FAIL("invalid one-shot period");
            r->start=SHIFT;
        }
    } else if (IS("cycle") && (n==3 || n==4)) {
        if (!positive(args[1],MAX_FRAMES,&r->a) || !positive(args[2],MAX_FRAMES,&r->b)
            || (n==4 && (!number(args[3],0,&r->reps) || r->reps>MAX_REPS)))
            FAIL("cycle on_frames off_frames [repeats]");
        r->start=ON;
    } else if ((IS("auto") && n==1) || (IS("case") && n==2)) {
        r->plan=*p;
        if (n==2) {  /* 单点沿用阶段和重复参数，不破坏多点列表 */
            if (!positive(args[1],w->period-1,&a)) FAIL("case width outside period");
            r->plan.count=1;
            r->plan.widths[0]=(uint16_t)a;
        }
        if (!valid_plan(&r->plan,w)) FAIL("check plan/list against period");
        r->start=NORMAL;
    } else FAIL("syntax; use help");

    if (!valid_wave(w)) FAIL("need 1 <= active_us < shortest period");
    if (t.base==HIGH || t.base==LOW) {
        if (w->low!=s->wave.low || testing(r->start) || r->start==RUN)
            FAIL("stop before leaving fixed level");
    }
    t.base = testing(r->start) ? RUN : r->start;
    r->wave = *w;
    *s=t;
    OK(QUEUE);
}
