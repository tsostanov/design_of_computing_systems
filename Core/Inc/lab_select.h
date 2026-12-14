#ifndef LAB_SELECT_H
#define LAB_SELECT_H
/* 2: UART/Morse, 3: bare-metal level, 4: FreeRTOS level. */
#ifndef LAB_NUMBER
#define LAB_NUMBER 4
#endif
#if LAB_NUMBER != 2 && LAB_NUMBER != 3 && LAB_NUMBER != 4
#error Unsupported laboratory number
#endif
#endif
