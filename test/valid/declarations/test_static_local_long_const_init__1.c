/* A long block-scope static with a constant-expression initializer is
 * evaluated at compile time and keeps its value between calls. */
long next(void) {
    static long n = (1L << 40) + 2 * 3;
    n = n + 1;
    return n;
}

int main(void) {
    next();
    return next() == (1L << 40) + 8;
}
