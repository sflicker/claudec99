/* An int argument to a long parameter is sign-extended. */
long id(long x) {
    return x;
}

int main(void) {
    int a = -1;
    return id(a) < 0;
}
