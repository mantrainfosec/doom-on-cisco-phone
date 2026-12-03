/* vc_dispmanx_min.h — minimal VideoCore IV DispmanX client ABI for the CP-8845.
 *
 * The phone ships /usr/lib/libdispmanx.so (+ libvchiq, libvcos) with the
 * Pi-compatible DispmanX client API. The declarations below are the subset
 * phdoom8845 needs; the init sequence and struct layouts were verified on a
 * live 65.11-7-1-17 device against the working reference caller inside
 * /usr/lib/libsnapshot.so (vcos_init -> vchi_initialise -> vchi_connect ->
 * vc_vchi_dispmanx_init -> display_open), and vc_dispmanx_display_get_info
 * returned the expected 800x480.
 */
#ifndef VC_DISPMANX_MIN_H
#define VC_DISPMANX_MIN_H

#include <stdint.h>

typedef int32_t DISPMANX_DISPLAY_HANDLE_T;
typedef int32_t DISPMANX_UPDATE_HANDLE_T;
typedef int32_t DISPMANX_RESOURCE_HANDLE_T;
typedef int32_t DISPMANX_ELEMENT_HANDLE_T;

typedef struct { int32_t left, top, width, height; } VC_RECT_T;

/* Layout verified live: width first (800), height second (480). */
typedef struct {
    int32_t width;
    int32_t height;
    int32_t display_num;
    int32_t transform;
    int32_t aspect_ratio_num;
    int32_t aspect_ratio_den;
} DISPMANX_MODEINFO_T;

/* DISPMANX_ALPHA_T: {type, opacity, red, green, blue} (BCM/Pi SDK layout). */
typedef struct {
    uint32_t type;
    uint8_t  opacity;
    uint8_t  red;
    uint8_t  green;
    uint8_t  blue;
    uint8_t  pad[3];
} DISPMANX_ALPHA_T;
#define DISPMANX_FLAGS_ALPHA_FIXED_ALL_PIXELS 0u

/* Image formats (Pi vc_dispmanx_types.h numbering). */
#define DISPMANX_FORMAT_RGB565   3
#define DISPMANX_FORMAT_RGB888   4
#define DISPMANX_FORMAT_ARGB8888 5

typedef enum { DISPMANX_NO_ROTATE = 0 } DISPMANX_TRANSFORM_T;
typedef enum { DISPMANX_IMPROGRESSIVE = 0, DISPMANX_PROGRESSIONAL = 1 }
    DISPMANX_SRC_INTERLACE_T;

/* --- vchiq/dispmanx bring-up (order matters; see libsnapshot.so) --- */
void vcos_init(void);
int  vchi_initialise(uint32_t *instance_out);
int  vchi_connect(uint32_t a, uint32_t b, uint32_t instance);
int  vc_vchi_dispmanx_init(uint32_t instance, uint32_t *conn_args,
                           uint32_t max_conn);
int  vc_dispmanx_stop(void);

/* --- display / resources / elements --- */
DISPMANX_DISPLAY_HANDLE_T vc_dispmanx_display_open(int32_t device);
int  vc_dispmanx_display_get_info(DISPMANX_DISPLAY_HANDLE_T d,
                                  DISPMANX_MODEINFO_T *info);
int  vc_dispmanx_display_close(DISPMANX_DISPLAY_HANDLE_T d);

DISPMANX_UPDATE_HANDLE_T vc_dispmanx_update_start(int32_t priority);
int  vc_dispmanx_update_submit_sync(DISPMANX_UPDATE_HANDLE_T u);

void vc_dispmanx_rect_set(VC_RECT_T *r, int32_t x, int32_t y,
                          int32_t w, int32_t h);

DISPMANX_RESOURCE_HANDLE_T vc_dispmanx_resource_create(uint32_t format,
        uint32_t width, uint32_t height, uint32_t *aligned_width);
int  vc_dispmanx_resource_delete(DISPMANX_RESOURCE_HANDLE_T r);
int  vc_dispmanx_resource_write_data(DISPMANX_RESOURCE_HANDLE_T r,
        int32_t src_format, int32_t src_pitch, const void *src,
        const VC_RECT_T *rect);

/* OLD BCM2708 argument order (verified by disassembling the device's
 * libdispmanx.so): dest_rect BEFORE src, and the 9th arg is dereferenced as
 * a pointer when non-zero -> must be 0 (NULL). */
DISPMANX_ELEMENT_HANDLE_T vc_dispmanx_element_add(
        DISPMANX_UPDATE_HANDLE_T update, DISPMANX_DISPLAY_HANDLE_T display,
        int32_t layer, VC_RECT_T *dest_rect, DISPMANX_RESOURCE_HANDLE_T src,
        VC_RECT_T *src_rect, DISPMANX_TRANSFORM_T transform,
        DISPMANX_ALPHA_T *alpha, uint32_t interlace_flags, uint32_t flags);
int  vc_dispmanx_element_remove(DISPMANX_UPDATE_HANDLE_T update,
                                DISPMANX_ELEMENT_HANDLE_T e);

#endif /* VC_DISPMANX_MIN_H */
