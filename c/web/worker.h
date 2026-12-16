#ifndef EXPLORER_WORKER_H
#define EXPLORER_WORKER_H
#include "store.h"
void worker_start(void);
void worker_error(const char *reason);
enum Job { READY, OPEN, LIST_NAMES, ATTRS, META, ERROR_NOTICE, DONE, PAUSE, RESUME,
           CANCEL, PRIORITY, CANCELLED, PAUSED, CHECKPOINT, SEARCH, MATCHES, SCANNED };
#endif
