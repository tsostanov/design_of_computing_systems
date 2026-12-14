# FreeRTOS kernel used by laboratory 4

FreeRTOS V10.3.1 from the locally installed ST package
`STM32Cube_FW_F4_V1.27.1/Middlewares/Third_Party/FreeRTOS/Source`.
The original license and ST release notes are included. Kernel sources are unmodified.

Only tasks, queues/mutexes, lists, headers and the GCC ARM_CM4F port are needed.
All application tasks and mutexes are statically allocated; no heap allocator,
software timers, CMSIS-RTOS adapter or network download is needed to build.

Configuration: `Core/Inc/FreeRTOSConfig.h`.
Integration and hardware checks: `docs/LAB4.md`.
