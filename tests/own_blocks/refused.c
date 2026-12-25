/* Libraries that the engine must refuse, for own_blocks_test.cpp. In C, which the interface also allows. */
#include <stddef.h>

#include "react2ap/block_library.h"

#if defined(OTHER_INTERFACE)
static const react2ap_block_library library = {REACT2AP_BLOCK_INTERFACE + 1, 0, NULL};
#else
static void* create(int32_t version) { (void)version; return NULL; }
static void destroy(void* block) { (void)block; }
static int32_t prepare(void* block, const react2ap_prepare_info* info) { (void)block; (void)info; return 0; }
static int32_t latency(void* block) { (void)block; return 0; }
static void reset(void* block, const react2ap_value* values) { (void)block; (void)values; }
static void process(void* block, const react2ap_process_info* info) { (void)block; (void)info; }
static int64_t tail(void* block) { (void)block; return 0; }

static const int32_t versions[] = {1};
static const react2ap_setting settings[] = {{"level", REACT2AP_FLOAT, "volts", 0, 1, 2, 0, NULL, 0, 0}};
/* The first name is taken, and the setting has an unknown unit and a default out of range. */
static const react2ap_block blocks[] = {
    {"gain", versions, 1, NULL, 0, 0, 0, create, destroy, prepare, latency, reset, process, tail},
    {"odd", versions, 1, settings, 1, 0, 0, create, destroy, prepare, latency, reset, process, tail}};
static const react2ap_block_library library = {REACT2AP_BLOCK_INTERFACE, 2, blocks};
#endif

const react2ap_block_library* react2ap_blocks(void) { return &library; }
