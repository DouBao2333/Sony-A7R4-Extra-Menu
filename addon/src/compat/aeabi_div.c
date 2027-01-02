/* Minimal ARM EABI integer division helpers (firmware libc doesn't export them).
 * Implemented with shift-subtract so the compiler can't turn them into recursion. */
unsigned __aeabi_uidiv(unsigned num, unsigned den)
{
    unsigned q = 0, r = 0;
    int i;
    if (den == 0u)
        return 0xffffffffu;
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> (unsigned)i) & 1u);
        if (r >= den) {
            r -= den;
            q |= (1u << (unsigned)i);
        }
    }
    return q;
}

int __aeabi_idiv(int num, int den)
{
    unsigned un, ud, uq;
    int neg = 0;
    if (den == 0)
        return (num >= 0) ? 0x7fffffff : (int)0x80000000;
    if (num < 0) { un = (unsigned)(-(num + 1)) + 1u; neg = !neg; } else un = (unsigned)num;
    if (den < 0) { ud = (unsigned)(-(den + 1)) + 1u; neg = !neg; } else ud = (unsigned)den;
    uq = __aeabi_uidiv(un, ud);
    return neg ? -(int)uq : (int)uq;
}
