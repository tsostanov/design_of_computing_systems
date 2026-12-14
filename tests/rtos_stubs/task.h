#ifndef TEST_TASK_H
#define TEST_TASK_H
#include "FreeRTOS.h"
typedef void (*TaskFunction_t)(void *);
TaskHandle_t xTaskCreateStatic(TaskFunction_t, const char *, uint32_t, void *,
                              UBaseType_t, StackType_t *, StaticTask_t *);
TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t);
void vTaskDelayUntil(TickType_t *, TickType_t);
void vTaskStartScheduler(void);
#endif
