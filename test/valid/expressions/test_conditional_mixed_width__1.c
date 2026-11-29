int main(void) {
    int  c = 1;
    int  m = -1;
    long r = c ? -1 : 5L;   /* result type is long; -1 must become -1L */
    long s = c ? 5L : m;    /* int operand on the false side */
    long t = !c ? 5L : m;
    return r == -1 && s == 5 && t == -1;
}
