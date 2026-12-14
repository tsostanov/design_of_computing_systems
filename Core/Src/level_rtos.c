#include "lab_select.h"
#if LAB_NUMBER == 4
#include "level_rtos.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "level_bus.h"
#include "level_config.h"
#include "level_display.h"
#include "level_protocol.h"
#include "level_sensor.h"
#include "uart_driver.h"
#include "usart.h"
#include <stdio.h>
#include <string.h>

/* State is copied under a short mutex; I2C and formatting run outside it.
 * SerialTask alone owns the UART driver. DisplayTask alone owns the OLED. */
static LevelFrame frame;
static const char *sensor_name;
static StaticSemaphore_t state_storage;
static SemaphoreHandle_t state_mutex;
static StaticTask_t sensor_tcb, display_tcb, serial_tcb, idle_tcb;
static StackType_t sensor_stack[384], display_stack[768], serial_stack[768];
static StackType_t idle_stack[configMINIMAL_STACK_SIZE];
static uint8_t pixels[LEVEL_SCREEN_BYTES];
static uint32_t oled_frames;

static void LockState(void)
{
    BaseType_t taken=xSemaphoreTake(state_mutex,portMAX_DELAY);
    configASSERT(taken==pdTRUE);
}
static LevelFrame Snapshot(const char **name)
{
    LockState();
    LevelFrame copy=frame;
    if (name) *name=sensor_name;
    xSemaphoreGive(state_mutex);
    Level_ComputePointer(&copy);
    return copy;
}
static void SensorTask(void *argument)
{
    (void)argument;
    bool ready=false, valid=false;
    uint32_t received=HAL_GetTick(), retried=received-LEVEL_RETRY_MS;
    TickType_t wake=xTaskGetTickCount();
    for (;;) {
        uint32_t now=HAL_GetTick();
        if (!ready && (uint32_t)(now-retried)>=LEVEL_RETRY_MS) {
            retried=now;
            ready=LevelSensor_Init();
            if (ready) received=HAL_GetTick();
        }
        int32_t mg[3]={0};
        bool fresh=false;
        if (ready) {
            LevelSensorResult result=LevelSensor_Read(mg);
            now=HAL_GetTick();
            if (result==LEVEL_SENSOR_DATA) {
                received=now; valid=fresh=true;
            } else if (result==LEVEL_SENSOR_ERROR ||
                       (uint32_t)(now-received)>=LEVEL_STALE_MS) {
                ready=valid=false; retried=now;
            }
        }
        LockState();
        if (fresh) {
            frame.mg[0]=mg[LEVEL_X_AXIS]*LEVEL_X_SIGN;
            frame.mg[1]=mg[LEVEL_Y_AXIS]*LEVEL_Y_SIGN;
            frame.mg[2]=mg[LEVEL_Z_AXIS]*LEVEL_Z_SIGN;
        }
        frame.sensor_ok=valid;
        if (!valid) memset(frame.mg,0,sizeof(frame.mg));
        sensor_name=ready ? LevelSensor_Name() : "NONE";
        xSemaphoreGive(state_mutex);
        vTaskDelayUntil(&wake,pdMS_TO_TICKS(LEVEL_SAMPLE_MS));
    }
}
static void DisplayTask(void *argument)
{
    (void)argument;
    TickType_t wake=xTaskGetTickCount();
    unsigned counter=0;
    for (;;) {
        if (!LevelDisplay_Ready()) {
            LevelDisplay_Update(HAL_GetTick());
            LockState(); frame.oled_ok=LevelDisplay_Ready();
            xSemaphoreGive(state_mutex);
            vTaskDelay(pdMS_TO_TICKS(2));
            wake=xTaskGetTickCount();
            continue;
        }
        LevelFrame copy=Snapshot(NULL);
        LevelGraphics_Render(pixels,&copy);
        LevelGraphics_Counter(pixels,counter);
        LevelDisplay_Submit(pixels);
        do {
            LevelDisplay_Update(HAL_GetTick());
            /* Each page costs about 3 ms on I2C. Blocking for 1 ms between
             * pages lets the sensor and UART run without busy waiting. */
            if (LevelDisplay_Ready() && !LevelDisplay_Idle())
                vTaskDelay(pdMS_TO_TICKS(1));
        } while (LevelDisplay_Ready() && !LevelDisplay_Idle());
        /* Count completed frames, including a visible 00 after 99. */
        LockState();
        frame.oled_ok=LevelDisplay_Ready();
        if (LevelDisplay_Idle()) {
            ++oled_frames;
            counter=(counter+1U)%100U;
        }
        xSemaphoreGive(state_mutex);
        vTaskDelayUntil(&wake,pdMS_TO_TICKS(LEVEL_RTOS_FRAME_MS));
    }
}
static bool Send(const char *text)
{
    return UART_DriverWrite((const uint8_t *)text,strlen(text));
}
static void SerialTask(void *argument)
{
    (void)argument;
    char line[64], reply[160]={0};
    size_t used=0;
    bool discard=false;
    uint32_t rx_lost=0, line_errors=0, sent=HAL_GetTick();
    uint32_t stats_sent=sent;
    TickType_t wake=xTaskGetTickCount();
    for (;;) {
        UART_DriverService();
        UART_Diagnostics diagnostics=UART_DriverDiagnostics();
        if (diagnostics.rx_overflow!=rx_lost || diagnostics.line_errors!=line_errors) {
            rx_lost=diagnostics.rx_overflow; line_errors=diagnostics.line_errors;
            used=0; discard=true;
            if (!reply[0]) (void)snprintf(reply,sizeof(reply),"ERR UART_RX %lu %lu\r\n",
                (unsigned long)rx_lost,(unsigned long)line_errors);
        }
        if (reply[0] && Send(reply)) reply[0]=0;
        uint8_t byte;
        for (unsigned budget=0; !reply[0] && budget<64 &&
             UART_DriverRead(&byte)==UART_DATA_READY; ++budget) {
            if (byte=='\r' || byte=='\n') {
                if (discard) { discard=false; used=0; }
                else if (used) {
                    line[used]=0; used=0;
                    const char *name;
                    LevelFrame copy=Snapshot(&name);
                    copy.ms=HAL_GetTick();
                    LevelProtocol_Command(line,&copy,name,reply,sizeof(reply));
                    LockState(); frame.mode=copy.mode;
                    xSemaphoreGive(state_mutex);
                    break;
                }
            } else if (!discard) {
                if (byte<32 || byte>126 || used>=sizeof(line)-1) {
                    used=0; discard=true;
                    (void)snprintf(reply,sizeof(reply),"ERR BAD_LINE\r\n");
                    break;
                }
                line[used++]=(char)byte;
            }
        }
        uint32_t now=HAL_GetTick();
        if ((uint32_t)(now-sent)>=LEVEL_FRAME_MS) {
            sent=now;
            LockState(); ++frame.sequence;
            xSemaphoreGive(state_mutex);
            LevelFrame copy=Snapshot(NULL);
            copy.ms=now;
            if (!reply[0]) {
                char data[160];
                LevelProtocol_Data(&copy,data,sizeof(data));
                (void)Send(data);
            }
        }
        if (!reply[0] && (uint32_t)(now-stats_sent)>=1000U) {
            /* Separate from DATA: count actual complete OLED transfers, not
             * UART messages or attempts to render a frame. Snapshot time and
             * count together so host scheduling does not affect the rate. */
            LockState();
            uint32_t measured=HAL_GetTick(), completed=oled_frames;
            xSemaphoreGive(state_mutex);
            char stats[64];
            (void)snprintf(stats,sizeof(stats),"OLED %lu %lu\r\n",
                (unsigned long)measured,(unsigned long)completed);
            if (Send(stats)) stats_sent=now;
        }
        UART_DriverService();
        vTaskDelayUntil(&wake,pdMS_TO_TICKS(1));
    }
}
void LevelRtos_Start(void)
{
    memset(&frame,0,sizeof(frame));
    frame.mode=LEVEL_HORIZ; sensor_name="NONE";
    oled_frames=0;
    state_mutex=xSemaphoreCreateMutexStatic(&state_storage);
    configASSERT(state_mutex);
    UART_BoardStart();
    LevelBus_Init();
    LevelDisplay_Init(HAL_GetTick());
    /* Static stacks are in words: 1.5 KiB sensor, 3 KiB display and serial. */
    TaskHandle_t sensor=xTaskCreateStatic(SensorTask,"sensor",384,NULL,2,
                                         sensor_stack,&sensor_tcb);
    TaskHandle_t display=xTaskCreateStatic(DisplayTask,"oled",768,NULL,3,
                                          display_stack,&display_tcb);
    TaskHandle_t serial=xTaskCreateStatic(SerialTask,"uart",768,NULL,2,
                                         serial_stack,&serial_tcb);
    configASSERT(sensor && display && serial);
    vTaskStartScheduler();
    Error_Handler();
}
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack,
                                   uint32_t *size)
{
    *tcb=&idle_tcb; *stack=idle_stack; *size=configMINIMAL_STACK_SIZE;
}
void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task; (void)name;
    Error_Handler();
}
#endif
