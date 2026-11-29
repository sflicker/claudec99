int main(void) {
    long v = 4294967296L + 7;   /* 2^32 + 7 */
    switch (v) {
    case 7:           return 1;   /* would match if v were truncated */
    case 4294967303L: return 7;
    default:          return 2;
    }
}
