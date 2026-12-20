// The pinned FreeRTOS kernel calls this hook after selecting the next task.
void decoder_selected(const void *task);

// Only core 1 can run the decoder. Do not touch its counters on core 0.
#define traceTASK_SWITCHED_IN() do { \
    if (portGET_CORE_ID() == 1) decoder_selected(pxCurrentTCBs[1]); \
} while (0)
