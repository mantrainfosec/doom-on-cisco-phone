//
// Copyright(C) 2026 Phone DOOM project
//
// Minimal OPL API compatible with chocolate-doom's i_oplmusic.c, implemented
// in opl_shim.c on top of Nuked-OPL3 (opl3.c). Unlike chocolate's opl/ library
// there is no timer thread: the phone sound mixer drives virtual time and
// calls phone_opl_render() to produce samples and fire due callbacks.
//

#ifndef OPL_PHONE_H
#define OPL_PHONE_H

#include <inttypes.h>

typedef void (*opl_callback_t)(void *data);

typedef enum
{
    OPL_INIT_NONE,
    OPL_INIT_OPL2,
    OPL_INIT_OPL3,
} opl_init_result_t;

typedef enum
{
    OPL_REGISTER_PORT = 0,
    OPL_DATA_PORT = 1,
    OPL_REGISTER_PORT_OPL3 = 2
} opl_port_t;

#define OPL_NUM_OPERATORS   21
#define OPL_NUM_VOICES      9

#define OPL_REG_WAVEFORM_ENABLE   0x01
#define OPL_REG_TIMER1            0x02
#define OPL_REG_TIMER2            0x03
#define OPL_REG_TIMER_CTRL        0x04
#define OPL_REG_FM_MODE           0x08
#define OPL_REG_NEW               0x105

// Operator registers (21 of each):

#define OPL_REGS_TREMOLO          0x20
#define OPL_REGS_LEVEL            0x40
#define OPL_REGS_ATTACK           0x60
#define OPL_REGS_SUSTAIN          0x80
#define OPL_REGS_WAVEFORM         0xE0

// Voice registers (9 of each):

#define OPL_REGS_FREQ_1           0xA0
#define OPL_REGS_FREQ_2           0xB0
#define OPL_REGS_FEEDBACK         0xC0

#define OPL_SECOND ((uint64_t) 1000 * 1000)
#define OPL_MS     ((uint64_t) 1000)
#define OPL_US     ((uint64_t) 1)

opl_init_result_t OPL_Init(unsigned int port_base);
void OPL_Shutdown(void);
void OPL_SetSampleRate(unsigned int rate);
void OPL_WritePort(opl_port_t port, unsigned int value);
void OPL_WriteRegister(int reg, int value);
void OPL_InitRegisters(int opl3);

void OPL_SetCallback(uint64_t us, opl_callback_t callback, void *data);
void OPL_SetPaused(int paused);
void OPL_AdjustCallbacks(float factor);
void OPL_ClearCallbacks(void);

void OPL_Lock(void);
void OPL_Unlock(void);

// Phone-specific: called by the mixer thread. Renders nsamples mono int16
// at the mixer rate, advancing the callback clock and firing due callbacks.
void phone_opl_render(int16_t *mono, int nsamples);
int phone_opl_active(void);

#endif
