#include "stm32f1xx_hal.h"
#include "command.h"
#include "usb_cdc.h"
#include <stdarg.h>

/* 所有打印、分词、参数检查均在主循环。TIM3 优先级高于 USB、USART1 和 SysTick。
 * USB CDC 与 USART1 共用同一命令解析器；USB 只传输命令和日志，不参与实时 PWM 生成。
 * 只有初始化调用 HAL 配置定时器；运行时直接写预装载寄存器，避免重复启动或 UG。
 * PB12 为上电模式选择，PA6 / PA7 / PB0 / PB1 均为 TIM3 无重映射输出。 */
static UART_HandleTypeDef uart;
static TIM_HandleTypeDef tim;
static Settings settings;
static Engine engine;
static Request mailbox;               /* 先写内容，最后发布 pending */
static volatile bool pending;
static volatile Frame active, armed;
static volatile uint32_t frame_id, late, log_lost, rx_errors;
static volatile bool verbose = true;

typedef struct { uint32_t id; Frame frame; } Event;
#define EVENTS 64u
#define RX_SIZE 1024u
static Event events[EVENTS];
static volatile unsigned ev_in, ev_out;
static uint8_t rx[RX_SIZE];
static volatile unsigned rx_in, rx_out;
static volatile bool rx_fault;

static void fatal(void)
{
    /* 不在错误时静默退回 HSI，防止输出看似正确但频率错误的波形。 */
    __disable_irq();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    GPIO_InitTypeDef led = {.Pin=GPIO_PIN_13, .Mode=GPIO_MODE_OUTPUT_PP,
                            .Speed=GPIO_SPEED_FREQ_LOW};
    HAL_GPIO_Init(GPIOC,&led);
    for (;;) {
        HAL_GPIO_TogglePin(GPIOC,GPIO_PIN_13);
        for (volatile uint32_t i=0;i<400000u;i++) __NOP();
    }
}

void SysTick_Handler(void) { HAL_IncTick(); }

/* 使用 ST 的 Reset_Handler，省去通用 CRT 的文件 I/O 启动代码。
 * newlib 的 __libc_init_array 会调用 _init；本工程没有额外构造步骤。 */
void _init(void) {}

static void clock_init(void)
{
    /* 小蓝板常见 8 MHz 外部晶体，PLL ×9 => SYSCLK=HCLK=72 MHz。
     * APB1 /2 得 36 MHz；APB1 分频不为 1 时，该总线定时器时钟为 2×PCLK1。
     * APB2 /1 得 72 MHz 供 USART1 使用。72 MHz Flash 需要两个等待周期。 */
    RCC_OscInitTypeDef osc = {.OscillatorType=RCC_OSCILLATORTYPE_HSE,
        .HSEState=RCC_HSE_ON, .HSEPredivValue=RCC_HSE_PREDIV_DIV1,
        .PLL={.PLLState=RCC_PLL_ON, .PLLSource=RCC_PLLSOURCE_HSE, .PLLMUL=RCC_PLL_MUL9}};
    RCC_ClkInitTypeDef clk = {
        .ClockType=RCC_CLOCKTYPE_SYSCLK|RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2,
        .SYSCLKSource=RCC_SYSCLKSOURCE_PLLCLK, .AHBCLKDivider=RCC_SYSCLK_DIV1,
        .APB1CLKDivider=RCC_HCLK_DIV2, .APB2CLKDivider=RCC_HCLK_DIV1};
    if (HAL_RCC_OscConfig(&osc)!=HAL_OK || HAL_RCC_ClockConfig(&clk,FLASH_LATENCY_2)!=HAL_OK ||
        HAL_RCC_GetPCLK1Freq()!=36000000u || HAL_RCC_GetPCLK2Freq()!=72000000u) fatal();
    __HAL_RCC_AFIO_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
}

static void uart_init(void)
{
    __HAL_RCC_USART1_CLK_ENABLE();
    GPIO_InitTypeDef g = {.Pin=GPIO_PIN_9,.Mode=GPIO_MODE_AF_PP,.Speed=GPIO_SPEED_FREQ_HIGH};
    HAL_GPIO_Init(GPIOA,&g);
    g.Pin=GPIO_PIN_10; g.Mode=GPIO_MODE_INPUT; g.Pull=GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA,&g);
    uart.Instance=USART1;
    uart.Init=(UART_InitTypeDef){.BaudRate=115200, .WordLength=UART_WORDLENGTH_8B,
        .StopBits=UART_STOPBITS_1,.Parity=UART_PARITY_NONE,.Mode=UART_MODE_TX_RX,
        .HwFlowCtl=UART_HWCONTROL_NONE,.OverSampling=UART_OVERSAMPLING_16};
    if (HAL_UART_Init(&uart)!=HAL_OK) fatal();
    HAL_NVIC_SetPriority(USART1_IRQn,2,0);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    __HAL_UART_ENABLE_IT(&uart,UART_IT_RXNE);
}

/* F1 按 SR -> DR 顺序读以清除接收/错误标志。环形缓冲单生产者、单消费者。
 * 不在 RX 中断里回显、解析或阻塞。若出现硬件错误或溢出，整行作废。 */
void USART1_IRQHandler(void)
{
    uint32_t sr=USART1->SR;
    uint8_t ch=(uint8_t)USART1->DR;
    unsigned next=(rx_in+1u)%RX_SIZE;
    if ((sr & (USART_SR_ORE|USART_SR_NE|USART_SR_FE|USART_SR_PE)) || next==rx_out) {
        rx_errors++; rx_fault=true;
    } else if (sr & USART_SR_RXNE) {
        rx[rx_in]=ch;
        __DMB();
        rx_in=next;
    }
}

/* 仅处理协议中的 %s、%c、%u、%lu，用静态上限的栈缓冲，避免依赖堆及文件系统。
 * GCC 同时检查调用点的格式和参数类型。发送被 TIM3、USB 和 USART1 中断正常抢占。 */
static void say(const char *fmt, ...) __attribute__((format(printf,1,2)));
static void say(const char *fmt, ...)
{
    char buf[256];
    unsigned n=0;
    va_list ap;
    va_start(ap,fmt);
    while (*fmt && n<sizeof buf) {
        if (*fmt!='%') { buf[n++]=*fmt++; continue; }
        fmt++;
        if (*fmt=='s') {
            const char *str=va_arg(ap,const char *);
            while (*str && n<sizeof buf) buf[n++]=*str++;
        } else if (*fmt=='c') {
            buf[n++]=(char)va_arg(ap,int);
        } else {
            uint32_t num;
            if (*fmt=='l') { fmt++; num=va_arg(ap,unsigned long); }
            else num=va_arg(ap,unsigned);
            char reverse[10];
            unsigned k=0;
            do { reverse[k++]=(char)('0'+num%10u); num/=10u; } while (num);
            while (k && n<sizeof buf) buf[n++]=reverse[--k];
        }
        fmt++;
    }
    va_end(ap);
    if (n) {
        /* CDC 主机已连接（DTR 有效或已收到命令）时优先走 USB；否则保留 USART1 调试口。
         * USB 写入只进入 TinyUSB FIFO，实际传输由主循环的 usb_cdc_task() 推进。 */
        if (usb_cdc_connected()) {
            (void)usb_cdc_write(buf,n);
        } else {
            (void)HAL_UART_Transmit(&uart,(uint8_t *)buf,(uint16_t)n,100);
        }
    }
}

static void preload(Frame f)
{
    /* CNT=0..ARR，一周期共有 ARR+1 个计数。CCR=n 导出 n µs 的有效电平。
     * 四个通道共用计数器，连阶段标志也在 UEV 锁存，没有 GPIO 中断延时。
     * PA7 每帧标记，PB0 标记丢失，PB1 标记恢复、周期输出的 ON 段或单帧注入。 */
    TIM3->ARR  = f.period-1u;
    TIM3->CCR1 = f.ccr;
    TIM3->CCR2 = MARK_US;
    TIM3->CCR3 = (f.stage==LOST || f.stage==DROP || f.stage==OFF) ? f.period : 0;
    TIM3->CCR4 = (f.stage==RECOVER || f.stage==ON ||
                  f.stage==SINGLE || f.stage==SHIFT) ? f.period : 0;
}

static void timer_init(bool scan)
{
    __HAL_RCC_TIM3_CLK_ENABLE();
    engine_init(&engine,&settings.wave);
    active=engine_next(&engine);
    tim.Instance=TIM3;
    tim.Init=(TIM_Base_InitTypeDef){.Prescaler=71,.CounterMode=TIM_COUNTERMODE_UP,
        .Period=active.period-1u,.ClockDivision=TIM_CLOCKDIVISION_DIV1,
        .AutoReloadPreload=TIM_AUTORELOAD_PRELOAD_ENABLE};
    /* PSC=71 => CK_CNT=72 MHz/(71+1)=1 MHz。ARPE 缓冲 ARR。
     * HAL_TIM_PWM_ConfigChannel 同时置 OCxPE，CCR 也将按周期更新。 */
    if (HAL_TIM_PWM_Init(&tim)!=HAL_OK) fatal();
    TIM_OC_InitTypeDef oc={.OCMode=TIM_OCMODE_PWM1,.Pulse=0,
        .OCPolarity=active.low ? TIM_OCPOLARITY_LOW : TIM_OCPOLARITY_HIGH,
        .OCFastMode=TIM_OCFAST_DISABLE};
    if (HAL_TIM_PWM_ConfigChannel(&tim,&oc,TIM_CHANNEL_1)!=HAL_OK) fatal();
    oc.OCPolarity=TIM_OCPOLARITY_HIGH;
    if (HAL_TIM_PWM_ConfigChannel(&tim,&oc,TIM_CHANNEL_2)!=HAL_OK ||
        HAL_TIM_PWM_ConfigChannel(&tim,&oc,TIM_CHANNEL_3)!=HAL_OK ||
        HAL_TIM_PWM_ConfigChannel(&tim,&oc,TIM_CHANNEL_4)!=HAL_OK) fatal();
    /* 只在 CEN=0 时产生软件更新，把初值一次性装入影子寄存器。
     * 第 0 帧四通道的 CCR 均为 0，避免初始化时间拉长第一根脉冲。
     * 从第 1 帧才出现 PA7 标记。先配置预装载，再一次性使能四路输出。 */
    TIM3->EGR=TIM_EGR_UG;
    TIM3->SR=0;
    /* PB12 悬空时，首个自然溢出就输出完整的基准脉冲。此时尚未打开
     * TIM3 中断，可直接装入运行任务，无需电脑、串口命令或模组反馈。
     * PB12 接地时保持初始空闲，交给下方的自动测试计划启动。 */
    if (!scan) {
        Request boot = {.wave=settings.wave, .start=RUN};
        engine_submit(&engine,&boot);
        settings.base=RUN;
    }
    armed=engine_next(&engine);
    preload(armed);
    TIM3->CCER |= TIM_CCER_CC1E|TIM_CCER_CC2E|TIM_CCER_CC3E|TIM_CCER_CC4E;
    GPIO_InitTypeDef g={.Pin=GPIO_PIN_6|GPIO_PIN_7,.Mode=GPIO_MODE_AF_PP,
                        .Speed=GPIO_SPEED_FREQ_HIGH};
    HAL_GPIO_Init(GPIOA,&g);
    g.Pin=GPIO_PIN_0|GPIO_PIN_1;
    HAL_GPIO_Init(GPIOB,&g);
    HAL_NVIC_SetPriority(TIM3_IRQn,0,0);
    HAL_NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->DIER=TIM_DIER_UIE;
    TIM3->CR1 |= TIM_CR1_CEN;
}

void TIM3_IRQHandler(void)
{
    if (!(TIM3->SR & TIM_SR_UIF)) return;
    TIM3->SR=(uint16_t)~TIM_SR_UIF;
    /* 硬件已在溢出时把上一轮写入的 ARR/CCR 一起生效，此处不能再次产生 UG。
     * active 为本帧，armed 为下一帧。帧号计的是更新事件，非串口时刻或毫秒。
     * CC1P 没有普通 ARR 式预装载，只在新旧 CCR1 均为 0 的保护段切换。 */
    Frame cur=armed;
    if (cur.low != active.low) {
        if (cur.low) TIM3->CCER |= TIM_CCER_CC1P;
        else TIM3->CCER &= ~TIM_CCER_CC1P;
    }
    active=cur;
    frame_id++;
    if (pending) {
        __DMB();
        engine_submit(&engine,&mailbox);
        pending=false;
    }
    Frame f=engine_next(&engine);
    preload(f);
    armed=f;
    /* 迟到诊断仅作为报警，不能证明调试器暂停期间没有漏中断。 */
    if (TIM3->CNT >= cur.period/2u || (TIM3->SR & TIM_SR_UIF)) late++;
    if (cur.first && verbose) {
        unsigned i=(ev_in+1u)%EVENTS;
        if (i==ev_out) log_lost++;
        else {
            events[ev_in]=(Event){frame_id,cur};
            __DMB();
            ev_in=i;
        }
    }
}

/* 状态快照只屏蔽中断一次结构复制所需的时间；格式化和串口发送期间不屏蔽中断。 */
static View snapshot(void)
{
    __disable_irq();
    View v={active,armed,frame_id,late,log_lost,rx_errors,pending};
    __enable_irq();
    return v;
}

static void show_status(const View *v)
{
    const Frame *f=&v->active;
    const Wave *w=&settings.wave;
    say("NOW f=%lu %s T=%lu us CCR=%lu pol=%c left=%lu point=%lu rep=%lu target=%lu next=%s pending=%u\r\n",
        v->id,stage_name(f->stage),f->period,f->ccr,f->low?'L':'H',f->left,f->point,
        f->rep,f->target,stage_name(v->armed.stage),v->pending);
    say("SET mHz=%lu floor_us=%lu width_us=%lu duty_0.01pct=%lu pol=%c base=%s log=%u late=%lu log_lost=%lu rx_errors=%lu\r\n",
        w->mhz,w->period,w->duty?0ul:w->width,w->duty,w->low?'L':'H',
        stage_name(settings.base),verbose,v->late,v->log_lost,v->rx_errors);
}

static void handle(char *line)
{
    View v=snapshot();
    static Request req;
    Reply q=command(&settings,&v,line,&req);
    const Plan *p=&settings.plan;
    switch (q.action) {
    case CMD_ERROR: say("ERR %s\r\n",q.error); break;
    case HELP:
        say("status | show | log 0|1 | start | stop | high | low | abort\r\n"
            "config Hz us H|L | freq Hz | period us | width us | duty pct | pol H|L\r\n"
            "drop N | single us | interval us | cycle on off [times]\r\n");
        say("plan normal lost recover reps wait_ms | list us ... | range lo hi step\r\n"
            "preset | case us | auto | help\r\n");
        break;
    case STATUS: show_status(&v); break;
    case SHOW:
        say("PLAN %lu %lu %lu %lu %lu count=%lu valid=%u\r\nLIST",
            p->normal,p->lost,p->recover,p->reps,p->wait_ms,p->count,valid_plan(p,&settings.wave));
        for (unsigned i=0;i<p->count;i++) say(" %u",(unsigned)p->widths[i]);
        say("\r\n");
        break;
    case QUIET: case VERBOSE:
        verbose=(q.action==VERBOSE); say("OK log=%u\r\n",verbose); break;
    case SAVED: say("OK saved in RAM\r\n"); break;
    case QUEUE:
        /* 只有主循环写邮箱，pending 为真期间拒绝再次提交，ISR 只读取发布后的内容。 */
        mailbox=req;
        __DMB();
        pending=true;
        say("OK queued %s\r\n",stage_name(req.start));
        break;
    }
}

static void poll_line(void)
{
    static char line[LINE_BYTES];
    static unsigned used;
    static bool discard;
    if (rx_fault) {
        __disable_irq();
        rx_out=rx_in;
        rx_fault=false;
        __enable_irq();
        discard=true; used=0;
        say("ERR UART RX overrun/noise; send newline, retry\r\n");
    }
    uint8_t c;
    if (rx_out!=rx_in) {
        __DMB();
        c=rx[rx_out];
        rx_out=(rx_out+1u)%RX_SIZE;
    } else if (usb_cdc_available()) {
        if (usb_cdc_read(&c,1u)!=1u) return;
    } else {
        return;
    }
    if (c=='\r' || c=='\n') {
        if (discard) say("ERR line discarded\r\n");
        else if (used) { line[used]=0; handle(line); }
        discard=false; used=0;
    } else if (c==8 || c==127) {
        if (used) used--;
    } else if (used>=sizeof line-1 || ((c<32 || c>126) && c!='\t')) {
        discard=true;
    } else line[used++]=(char)c;
}

int main(void)
{
    if (HAL_Init()!=HAL_OK) fatal();
    clock_init();
    defaults(&settings);
    GPIO_InitTypeDef strap={.Pin=GPIO_PIN_12,.Mode=GPIO_MODE_INPUT,.Pull=GPIO_PULLUP};
    HAL_GPIO_Init(GPIOB,&strap);
    uart_init();
    bool usb_ok=usb_cdc_init();
    bool standalone=HAL_GPIO_ReadPin(GPIOB,GPIO_PIN_12)==GPIO_PIN_RESET;
    timer_init(standalone);
    say("FSYNC F103C8 TIM3 PA6 1us | %s | USB CDC + USART1 | help\r\n",standalone?"AUTO":"PWM RUN");
    if (!usb_ok) say("WARN USB CDC init failed; USART1 remains available\r\n");
    if (standalone) {
        char run[]="auto";
        handle(run);
    }
    for (;;) {
        usb_cdc_task();
        poll_line();
        /* 先取出日志副本再发送。高帧率下允许丢日志并计数，绝不让控制台输出拖慢 PWM。 */
        if (ev_out!=ev_in && rx_in==rx_out && usb_cdc_available()==0u) {
            __DMB();
            Event e=events[ev_out];
            __DMB();
            ev_out=(ev_out+1u)%EVENTS;
            Frame *f=&e.frame;
            if (verbose) say("EV f=%lu %s%s T=%lu CCR=%lu %c n=%lu p=%lu rep=%lu target=%lu\r\n",
                e.id,stage_name(f->stage),f->done?" DONE":"",f->period,f->ccr,
                f->low?'L':'H',f->left,f->point,f->rep,f->target);
        }
    }
}
