/* PC 测试直接编译量产用 engine.c / command.c。断言与 UART 文本或定时延时无关。 */
#include "command.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static Settings s;
static View v;
static Request r;
static Engine e;
static unsigned lines, frames;

static void cmd(const char *text, Action expect)
{
    char line[LINE_BYTES];
    assert(strlen(text)<sizeof line);
    strcpy(line,text);
    Settings before=s;
    Reply result=command(&s,&v,line,&r);
    if (expect!=result.action) fprintf(stderr,"unexpected result: %s => %d %s\n",
        text,(int)result.action,result.error?result.error:"");
    assert(result.action==expect);
    if (expect==CMD_ERROR) assert(memcmp(&before,&s,sizeof s)==0);
    if (expect==QUEUE) engine_submit(&e,&r);
    lines++;
}

static void reset(void)
{
    defaults(&s);
    engine_init(&e,&s.wave);
    v=(View){0};
}

static Frame expect_frame(Stage stage)
{
    Frame f=engine_next(&e);
    assert(f.stage==stage && f.period>=MIN_US && f.period<=MAX_US && f.ccr<=f.period);
    v.active=v.armed=f;
    frames++;
    return f;
}

static void test_clock(void)
{
    reset();
    Wave w=s.wave;
    /* 扫描整个 1 mHz 输入区间，每个点均与独立的 64 位不等式比较。 */
    for (uint32_t rate=0;rate<=1000001;rate++) {
        bool fit=(uint64_t)rate*MAX_US>=1000000000u && (uint64_t)rate*MIN_US<=1000000000u;
        assert(set_freq(&w,rate)==fit);
        if (fit) assert(w.period*rate+w.rem==1000000000u && w.rem<rate);
    }
    assert(!set_freq(&w,UINT32_MAX));
    const uint32_t rates[]={15260,16000,23976,25000,29970,30000,59940,60000,120000,999999,1000000};
    for (unsigned i=0;i<sizeof rates/sizeof *rates;i++) {
        uint32_t f=rates[i];
        assert(set_freq(&w,f));
        w.width=1;
        engine_init(&e,&w);
        uint64_t total=0;
        for (uint32_t n=1;n<=100000;n++) {
            Frame z=expect_frame(STOP);
            total+=z.period;
            assert(total==((uint64_t)n*1000000000u)/f);
        }
    }
    /* 逐一覆盖所有允许的整微秒周期，验证边沿取值和占空比舍入。 */
    for (unsigned p=MIN_US;p<=MAX_US;p++) {
        assert(set_period(&w,p));
        w.duty=0; w.width=p; assert(!valid_wave(&w));
        w.width=p-1; assert(valid_wave(&w));
        w.width=0; assert(!valid_wave(&w));
        w.width=1; assert(valid_wave(&w));
        w.duty=5000; assert(pulse(&w,p)==(p+1)/2 && valid_wave(&w));
        w.duty=9999; assert(valid_wave(&w)==(pulse(&w,p)<p));
    }
    puts("PASS 1,000,002 rates; 64,536 fixed periods; 11 x 100,000 phase checks");
}

static void test_parser(void)
{
    reset();
    const char *bad[]={"","  ","foo","status extra","freq 0","freq 15.259","freq 1000.001",
        "freq 30.0000","freq 1e2","freq -1","freq 30.","freq .2","freq 4294967.296",
        "config 30 33333 H","config 30 10 X","period 999","period 65536","period 1000",
        "width 0","width -1","width 1.5","width 33333","width 4294967296",
        "duty 0","duty 100","duty 25%","pol 0","log 2","plan 1 0 1 2 3",
        "plan 1 1 1 65536 0","plan 1 1 1 1 600001","plan 1000001 1 1 1 0",
        "range 100 1 1","range 1 129 1","range 1 4 2","range 1 2 0","list 1 0",
        "list 2 33333","case 0","drop 1","single 1","interval 4000","cycle 0 1"};
    for (unsigned i=0;i<sizeof bad/sizeof *bad;i++) cmd(bad[i],CMD_ERROR);
    cmd("HELP",HELP); cmd("status",STATUS); cmd("show",SHOW);
    cmd("log 0",QUIET); cmd("log 1",VERBOSE);
    cmd("config 1000 1 h",QUEUE); assert(expect_frame(STOP).period==1000);
    cmd("auto",CMD_ERROR); cmd("preset",CMD_ERROR); /* 长于周期的旧列表必须拒绝 */
    cmd("duty 0.01",CMD_ERROR); cmd("duty 99.99",CMD_ERROR);
    cmd("duty 99.90",QUEUE); cmd("start",QUEUE); assert(expect_frame(RUN).ccr==999);
    cmd("SINGLE 1000",CMD_ERROR); cmd("drop 1000001",CMD_ERROR);
    cmd("interval 999",CMD_ERROR); cmd("cycle 1 1 65536",CMD_ERROR);
    cmd("period 65535",QUEUE); cmd("width 65534",QUEUE);
    assert(expect_frame(RUN).ccr==65534);
    cmd("interval 65534",CMD_ERROR);
    cmd("range 1 128 1",SAVED); assert(s.plan.count==128 && s.plan.widths[127]==128);
    cmd("plan 1000000 1000000 1000000 65535 600000",SAVED);
    cmd("auto",QUEUE); assert(e.wait_frames==9156);
    v.pending=true; cmd("start",CMD_ERROR); cmd("status",STATUS);
    v.pending=false; v.armed.stage=NORMAL; cmd("freq 30",CMD_ERROR);
    cmd("abort",QUEUE); assert(expect_frame(RUN).ccr==65534);
    cmd("config 1000 1 H",QUEUE); cmd("list 1 2",SAVED); cmd("auto",QUEUE);
    assert(e.wait_frames==600000);
    puts("PASS parser, rollback, ranges, busy, max wait and duty rounding");
}

static void test_output(void)
{
    reset();
    cmd(" \tCoNfiG  29.970 100 H  ",QUEUE); assert(s.wave.mhz==29970);
    cmd("freq 30",QUEUE); cmd("start",QUEUE);
    assert(expect_frame(RUN).period==33333);
    cmd("drop 3",QUEUE);
    uint32_t t=0;
    for (unsigned i=3;i;i--) {
        Frame f=expect_frame(DROP);
        assert(!f.ccr && f.left==i && (f.first==(i==3))); t+=f.period;
    }
    assert(t==100000 && expect_frame(RUN).done);
    cmd("single 1",QUEUE); assert(expect_frame(SINGLE).ccr==1);
    assert(expect_frame(RUN).ccr==100);
    cmd("interval 33350",QUEUE); assert(expect_frame(SHIFT).period==33350);
    assert(expect_frame(RUN).period<=33334);
    cmd("pol L",QUEUE); Frame g=expect_frame(OLD_IDLE); assert(!g.low && !g.ccr);
    cmd("stop",CMD_ERROR); g=expect_frame(NEW_IDLE); assert(g.low && !g.ccr);
    g=expect_frame(RUN); assert(g.low && g.ccr==100);
    cmd("cycle 2 3 4",QUEUE);
    for(unsigned k=1;k<=4;k++) {
        for(unsigned i=0;i<2;i++) { g=expect_frame(ON); assert(g.ccr==100 && g.rep==k); }
        for(unsigned i=0;i<3;i++) { g=expect_frame(OFF); assert(!g.ccr && g.low); }
    }
    assert(expect_frame(RUN).done);
    cmd("cycle 1 1",QUEUE);
    for(unsigned i=0;i<100;i++) {expect_frame(ON);expect_frame(OFF);}
    cmd("stop",QUEUE); g=expect_frame(STOP); assert(g.low && !g.ccr);
    cmd("high",QUEUE); assert(!expect_frame(HIGH).ccr);
    cmd("low",QUEUE); g=expect_frame(LOW); assert(g.ccr==g.period);
    cmd("start",CMD_ERROR); cmd("stop",QUEUE); expect_frame(STOP);
    cmd("pol h",QUEUE); expect_frame(OLD_IDLE); expect_frame(NEW_IDLE); expect_frame(STOP);
    cmd("high",QUEUE); g=expect_frame(HIGH); assert(g.ccr==g.period);
    cmd("low",QUEUE); assert(!expect_frame(LOW).ccr);
    puts("PASS exact DROP, SINGLE, interval, polarity guards, fixed levels, finite/infinite cycles");
}

static void segment(Stage stage, unsigned n, unsigned ccr, unsigned point, unsigned rep,
                    unsigned target)
{
    for(unsigned j=0;j<n;j++) {
        Frame f=expect_frame(stage);
        assert(f.ccr==ccr && f.left==n-j && f.first==(j==0) && f.point==point &&
               f.rep==rep && f.target==target && !f.done);
    }
}

static void test_auto(void)
{
    reset();
    cmd("auto",QUEUE);
    assert(s.plan.count==37 && e.wait_frames==6);
    unsigned start=frames;
    for (unsigned i=1;i<=37;i++) for (unsigned k=1;k<=3;k++) {
        unsigned w=s.plan.widths[i-1];
        segment(NORMAL,12,1500,i,k,w);
        segment(LOST,6,0,i,k,w);
        segment(RECOVER,6,w,i,k,w);
        if (i!=37 || k!=3) segment(WAIT,6,1500,i,k,w);
    }
    assert(frames-start==3324 && expect_frame(RUN).done);
    assert(!expect_frame(RUN).done);
    cmd("list 199 201",SAVED); cmd("plan 1 1 1 2 0",SAVED);
    cmd("case 900",QUEUE);
    for (unsigned k=1;k<=2;k++) {
        segment(NORMAL,1,1500,1,k,900); segment(LOST,1,0,1,k,900);
        segment(RECOVER,1,900,1,k,900);
    }
    assert(expect_frame(RUN).done && s.plan.count==2 && s.plan.widths[0]==199);
    cmd("period 33333",QUEUE); cmd("plan 1 1 2 1 200",SAVED); cmd("auto",QUEUE);
    assert(e.wait_frames==7);
    segment(NORMAL,1,1500,1,1,199); segment(LOST,1,0,1,1,199);
    segment(RECOVER,2,199,1,1,199); segment(WAIT,7,1500,1,1,199);
    segment(NORMAL,1,1500,2,1,201);
    cmd("stop",QUEUE); expect_frame(STOP);
    puts("PASS 37 x 3 default rounds = 3324 slots; case/list independence; wait/no wait");
}

int main(void)
{
    test_clock(); test_parser(); test_output(); test_auto();
    printf("PASS %u command submissions, %u frame assertions\n",lines,frames);
    return 0;
}
