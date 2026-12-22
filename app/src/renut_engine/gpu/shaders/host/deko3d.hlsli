#pragma once

uint BanjoUDiv(uint a, uint b)
{
    const float below = 0.99999;
    uint q = uint(float(a) / float(b) * below);
    uint r = a - q * b;
    q += uint(float(r) / float(b) * below);
    r = a - q * b;
    [loop] while (r >= b)
    {
        q += 1u;
        r -= b;
    }
    return q;
}

uint BanjoUMod(uint a, uint b)
{
    return a - BanjoUDiv(a, b) * b;
}

#ifdef BANJO_DEKO3D
#define BANJO_UDIV(a, b) BanjoUDiv((a), (b))
#define BANJO_UMOD(a, b) BanjoUMod((a), (b))
#else
#define BANJO_UDIV(a, b) ((a) / (b))
#define BANJO_UMOD(a, b) ((a) % (b))
#endif
