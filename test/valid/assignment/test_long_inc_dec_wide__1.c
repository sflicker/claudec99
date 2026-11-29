/* ++/-- on long values outside the 32-bit range: local, global,
 * block-scope static, prefix and postfix (result value and stored value). */
long g = 5000000000L;

long bump(void) {
    static long s = 4294967295L;   /* 2^32 - 1 */
    return ++s;
}

int main(void) {
    long v = 5000000000L;
    long old = v++;
    if (old != 5000000000L || v != 5000000001L) return 2;
    if (--v != 5000000000L) return 3;
    if (g-- != 5000000000L || g != 4999999999L) return 4;
    if (++g != 5000000000L) return 5;
    if (bump() != 4294967296L) return 6;
    long n = -1;
    n++;
    if (n != 0) return 7;
    return 1;
}
