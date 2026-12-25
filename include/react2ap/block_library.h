/* The interface between the engine and a library with a plugin's own blocks. Plain C, so that the two may
   come from different compilers. Blocks in C++ are easier to write with react2ap/block.h. */
#ifndef REACT2AP_BLOCK_LIBRARY_H
#define REACT2AP_BLOCK_LIBRARY_H

#include <stdint.h>

#if defined(_WIN32)
#define REACT2AP_EXPORT __declspec(dllexport)
#else
#define REACT2AP_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Rises with every change to this file. The engine refuses libraries made for another number. */
#define REACT2AP_BLOCK_INTERFACE 1

/* Settings change on a grid of this many samples, counted from activation. */
#define REACT2AP_CONTROL_INTERVAL 16

/* The tail of a block that never falls silent by itself. */
#define REACT2AP_ENDLESS_TAIL INT64_MAX

enum react2ap_setting_kind {
    REACT2AP_FLOAT = 0, /* Parameters, tempo (with the unit Hz, ms or s) and modulation can move it. */
    REACT2AP_INT = 1,
    REACT2AP_BOOL = 2,  /* 0 or 1. */
    REACT2AP_CHOICE = 3 /* The index of an option. */
};

typedef struct react2ap_setting {
    const char* name; /* A lower-case letter, then up to 63 letters, digits or underscores. */
    int32_t kind;     /* react2ap_setting_kind */
    const char* unit; /* Numbers only: Hz, dB, ms, s, %, semitones, cents, ratio, samples, bpm or null. */
    double minimum;   /* Numbers only. */
    double maximum;
    double default_value;
    int32_t is_log;   /* REACT2AP_FLOAT only: a logarithmic scale. The minimum must be above 0. */
    const char* const* options; /* REACT2AP_CHOICE only. */
    uint32_t option_count;
    int32_t changes_latency; /* Holds still between activations. Not for REACT2AP_FLOAT. */
} react2ap_setting;

/* One setting during one call. */
typedef struct react2ap_value {
    /* The value at each grid point around the call when moving, otherwise only points[0]. The first is the
       grid point at or before the first sample. Values between two points lie on a straight line. */
    const double* points;
    int32_t is_moving; /* Never for whole numbers, switches and choices. */
    double maximum;    /* The largest value it can take until the next activation, for sizing buffers. */
} react2ap_value;

typedef struct react2ap_prepare_info {
    double sample_rate;
    int32_t max_frames;
    int32_t input_channels; /* 1 or 2. */
    int32_t output_channels;
    int32_t has_sidechain;        /* Whether anything is connected to it. */
    const react2ap_value* values; /* In the order of the settings. */
} react2ap_prepare_info;

typedef struct react2ap_process_info {
    /* Both pointers are the same when there is one channel. An output may be the same memory as its input. */
    const float* input[2];
    const float* sidechain[2]; /* Silence when nothing is connected. */
    float* output[2];
    int32_t input_channels;
    int32_t sidechain_channels;
    int32_t output_channels;
    int32_t frames;
    int32_t phase;    /* Samples from the last grid point to the first sample. */
    int64_t position; /* Samples from activation to the first sample. */
    int32_t is_offline;
    double tempo;     /* In beats per minute. */
    int32_t is_playing;
    double beat;      /* The song position at the first sample, in quarter notes. 0 while not playing. */
    const react2ap_value* values;
} react2ap_process_info;

/* The functions get what create returned. None may let a C++ exception out. */
typedef struct react2ap_block {
    const char* name; /* As in react2ap_setting. The names of the engine's blocks are taken. */
    const int32_t* versions; /* All that the library still has. A version keeps its sound for good. */
    uint32_t version_count;
    const react2ap_setting* settings;
    uint32_t setting_count;
    int32_t has_sidechain;
    int32_t is_stereo; /* Always gives two channels. Otherwise as many as it gets. */

    /* Message thread. */
    void* (*create)(int32_t version); /* Null when it fails. */
    void (*destroy)(void* block);
    /* Allocates everything that process needs. Returns 0 when it fails. */
    int32_t (*prepare)(void* block, const react2ap_prepare_info* info);
    int32_t (*latency)(void* block); /* In samples, fixed by prepare. */

    /* Audio thread: no allocation, locks, files or waiting. */
    void (*reset)(void* block, const react2ap_value* values); /* Forgets all sound. */
    void (*process)(void* block, const react2ap_process_info* info);
    /* How many samples the output goes on after the input fell silent, without the latency. */
    int64_t (*tail)(void* block);
} react2ap_block;

typedef struct react2ap_block_library {
    uint32_t interface_version; /* REACT2AP_BLOCK_INTERFACE. Stays the first field. */
    uint32_t block_count;
    const react2ap_block* blocks;
} react2ap_block_library;

/* What the library exports. The result stays valid while the library is loaded. */
typedef const react2ap_block_library* (*react2ap_blocks_function)(void);
REACT2AP_EXPORT const react2ap_block_library* react2ap_blocks(void);

#ifdef __cplusplus
}
#endif

#endif
