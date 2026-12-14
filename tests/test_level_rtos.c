/* Execute the real task loops on host fibers. This tests application scheduling,
 * not the ARM context-switch port or the actual I2C bandwidth. Reuse lab 3's
 * simulated sensor/OLED/UART and its assertions about data and rendering. */
#define main BareMetalTests
#include "test_level.c"
#undef main
#include "level_rtos.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <setjmp.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <ucontext.h>
#endif

typedef struct {
    StaticTask_t *tcb;
    TaskFunction_t entry;
    void *argument;
    const char *name;
    unsigned priority;
    TickType_t wake;
#ifdef _WIN32
    void *fiber;
#else
    ucontext_t context;
    unsigned char stack[65536];
#endif
} HostTask;
static HostTask tasks[3], *current;
static unsigned task_count;
static TickType_t end_tick;
static jmp_buf finished;
#ifdef _WIN32
static void *scheduler;
#else
static ucontext_t scheduler;
#endif
static void (*tick_hook)(void);
static unsigned completed_frames;
static uint32_t previous_frame, max_frame_gap;
static const uint8_t counter_glyphs[10][5]={
    {0x3e,0x51,0x49,0x45,0x3e},{0,0x42,0x7f,0x40,0},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},
    {0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},
    {0x3c,0x4a,0x49,0x49,0x30},{1,0x71,9,5,3},
    {0x36,0x49,0x49,0x49,0x36},{6,0x49,0x49,0x29,0x1e}
};

static void HostYield(void)
{
#ifdef _WIN32
    SwitchToFiber(scheduler);
#else
    swapcontext(&current->context,&scheduler);
#endif
}
#ifdef _WIN32
static VOID WINAPI Entry(void *argument)
{
    HostTask *task=argument;
    task->entry(task->argument);
    abort();
}
#else
static void Entry(int index)
{
    tasks[index].entry(tasks[index].argument);
    abort();
}
#endif
TaskHandle_t xTaskCreateStatic(TaskFunction_t entry, const char *name,
                              uint32_t depth, void *argument, unsigned priority,
                              StackType_t *stack, StaticTask_t *tcb)
{
    assert(task_count<3 && depth>=384 && stack && tcb);
    unsigned index=task_count++;
    HostTask *task=&tasks[index];
    task->tcb=tcb; task->entry=entry; task->argument=argument;
    task->name=name; task->priority=priority; task->wake=fake_tick;
    tcb->context=task;
#ifdef _WIN32
    task->fiber=CreateFiber(65536,Entry,task);
    assert(task->fiber);
#else
    getcontext(&task->context);
    task->context.uc_stack.ss_sp=task->stack;
    task->context.uc_stack.ss_size=sizeof(task->stack);
    task->context.uc_link=&scheduler;
    makecontext(&task->context,(void (*)(void))Entry,1,(int)index);
#endif
    return tcb;
}
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *storage)
{
    storage->owner=NULL;
    return storage;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t timeout)
{
    (void)timeout;
    /* Shared-state critical sections must contain no blocking/yielding call. */
    assert(current && !mutex->owner);
    mutex->owner=current->tcb;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex)
{
    assert(current && mutex->owner==current->tcb);
    mutex->owner=NULL;
    return pdTRUE;
}
TickType_t xTaskGetTickCount(void) { return fake_tick; }
void vTaskDelay(TickType_t delay)
{
    assert(delay>0);
    current->wake=fake_tick+delay;
    HostYield();
}
void vTaskDelayUntil(TickType_t *wake, TickType_t period)
{
    *wake+=period;
    if ((int32_t)(*wake-fake_tick)>0) vTaskDelay(*wake-fake_tick);
}
void Error_Handler(void) { assert(!"Error_Handler called"); abort(); }
static void ObserveFrame(void)
{
    unsigned frames=pages/8;
    if (frames==completed_frames) return;
    assert(frames==completed_frames+1);
    if (completed_frames) {
        uint32_t gap=fake_tick-previous_frame;
        if (gap>max_frame_gap) max_frame_gap=gap;
    }
    previous_frame=fake_tick;
    /* Read actual OLED memory, independently compare the two font glyphs. */
    unsigned value=completed_frames%100;
    for (unsigned i=0;i<5;++i) {
        assert(display_pixels[7*128+112+i]==counter_glyphs[value/10][i]);
        assert(display_pixels[7*128+118+i]==counter_glyphs[value%10][i]);
    }
    ++completed_frames;
}
void vTaskStartScheduler(void)
{
    assert(task_count==3);
    while (fake_tick<end_tick) {
        HostTask *next=NULL;
        for (unsigned i=0;i<task_count;++i)
            if ((int32_t)(fake_tick-tasks[i].wake)>=0 &&
                (!next || tasks[i].priority>next->priority)) next=&tasks[i];
        if (!next) {
            ++fake_tick;
            Drain();
            if (tick_hook) tick_hook();
            continue;
        }
        current=next;
#ifdef _WIN32
        SwitchToFiber(next->fiber);
#else
        swapcontext(&scheduler,&next->context);
#endif
        ObserveFrame();
    }
    Drain();
    longjmp(finished,1);
}
static void Receive(const char *text)
{
    for (;*text;++text) Fake_Receive((uint8_t)*text);
}
static void BusyClient(void)
{
    /* Commands arrive while the display is flushing its pages. */
    if (fake_tick%50==10) Receive("MODE ARROW\nGET\n");
    if (fake_tick%50==30) Receive("MODE HORIZ\nPING\n");
}
static void SensorOutage(void)
{
    if (fake_tick==100) data_ready=false;
    if (fake_tick==700) Receive("GET\n");
    if (fake_tick==800) data_ready=true;
    if (fake_tick==1700) Receive("GET\n");
}
static void CorruptClient(void)
{
    if (fake_tick==10) Receive("MODE ARROW\n");
    if (fake_tick==20) Receive("MODE HORIZ\1\nGET\n");
    if (fake_tick==30) {
        for (unsigned i=0;i<300;++i) Fake_Receive('A');
        Receive("\nMODE HORIZ\n");
    }
    if (fake_tick==40) Receive("\nPING\nGET\n");
}
static void Run(unsigned duration, void (*hook)(void))
{
#ifdef _WIN32
    if (!scheduler) { scheduler=ConvertThreadToFiber(NULL); assert(scheduler); }
    for (unsigned i=0;i<task_count;++i) DeleteFiber(tasks[i].fiber);
#endif
    memset(tasks,0,sizeof(tasks)); task_count=0;
    Fake_Reset(); ResetBus(1);
    current=NULL; end_tick=duration; tick_hook=hook;
    completed_frames=previous_frame=max_frame_gap=0;
    if (!setjmp(finished)) LevelRtos_Start();
    assert(completed_frames>0);
}
int main(void)
{
    Run(4200,BusyClient);
    assert(completed_frames>=104 && max_frame_gap<=50);
    assert(Output("OK MODE ARROW") && Output("OK MODE HORIZ"));
    assert(Output("PONG LEVEL3 1 LSM9DS0"));
    assert(Output(" ARROW ") && Output(" HORIZ "));
    assert(Output("OLED 1000 25\r\n"));
    assert(Output("OLED 2000 50\r\n"));
    puts("PASS three task loops, UART commands during OLED transfer, 00..99..00 glyphs");
    printf("PASS simulated OLED cadence: %u frames / 4200 ms, max gap %lu ms\n",
           completed_frames,(unsigned long)max_frame_gap);
    Run(1800,SensorOutage);
    assert(Output(" HORIZ 0 0 0 0 0 0 1"));
    assert(Output(" HORIZ 0 0 1000 18 0 1 1"));
    assert(max_frame_gap<=50);
    puts("PASS stale sensor invalidation/retry while OLED counter continues");
    Run(300,CorruptClient);
    assert(Output("ERR BAD_LINE") && Output("ERR UART_RX"));
    assert(Output("PONG LEVEL3") && Output(" ARROW "));
    puts("PASS corrupt/overflowed UART commands do not change the mode");
    return 0;
}
