/* ?: with an unsigned int branch and a long branch: the common type is
 * long, and the unsigned int value must be zero-extended, not sign-extended. */
int main(void) {
    int c = 1;
    unsigned int u = 4294967295U;
    long a = c ? 4294967295U : 9L;
    long b = c ? u : 9L;
    return (a == 4294967295L) + 2 * (b == 4294967295L);
}
