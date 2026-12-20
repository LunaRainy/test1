#pragma once
#include "engine.h"

#define LINE_BYTES 800
typedef struct {
    Frame active, armed;    /* 当前正在输出、已写预装载的下一帧 */
    uint32_t id, late, log_lost, rx_errors;
    bool pending;
} View;

typedef enum { CMD_ERROR, HELP, STATUS, SHOW, SAVED, QUEUE, QUIET, VERBOSE } Action;
typedef struct { Action action; const char *error; } Reply;

Reply command(Settings *s, const View *v, char *line, Request *r);
