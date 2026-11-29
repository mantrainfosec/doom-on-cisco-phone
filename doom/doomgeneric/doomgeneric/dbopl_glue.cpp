// C glue for the DOSBox dbopl OPL3 emulator (dbopl.cpp), used by opl_shim.c
// in place of the cycle-accurate Nuked-OPL3, which is far too heavy for the
// phone's ARM9. Output is downmixed to mono int16.

#include <cstring>
#include "dbopl.h"

static DBOPL::Handler *g_chip = 0;

extern "C" void phone_opl_emu_reset(unsigned rate)
{
    if (!g_chip)
        g_chip = new DBOPL::Handler();
    g_chip->Init(rate);
}

extern "C" void phone_opl_emu_write(int reg, int val)
{
    if (g_chip)
        g_chip->WriteReg((Bit32u) reg, (Bit8u) val);
}

extern "C" void phone_opl_emu_gen(int16_t *mono, int n)
{
    int32_t buf[128 * 2];
    if (!g_chip)
    {
        memset(mono, 0, (size_t) n * sizeof(int16_t));
        return;
    }
    while (n > 0)
    {
        int s = n > 128 ? 128 : n;
        int i;
        // Handler::Generate writes mono (1 int32/sample) while the chip is in
        // OPL2 mode and interleaved stereo only once reg 0x105 enables OPL3.
        // Reading stereo unconditionally would consume uninitialized stack
        // above the mono data — a constant 500 Hz buzz through the mixer.
        const bool stereo = g_chip->chip.opl3Active != 0;
        g_chip->Generate(buf, (Bitu) s);
        for (i = 0; i < s; i++)
        {
            // dbopl's raw output is already int16-ish (wave tables peak at
            // ~4084 per note, full 9-channel mix ~30k); shift 1 keeps peaks
            // ~10k so the mixer's MUSIC_GAIN can balance it against sfx.
            int32_t m = (stereo ? (buf[2 * i] + buf[2 * i + 1]) / 2 : buf[i]) >> 1;
            if (m > 32767) m = 32767;
            if (m < -32768) m = -32768;
            mono[i] = (int16_t) m;
        }
        mono += s;
        n -= s;
    }
}
