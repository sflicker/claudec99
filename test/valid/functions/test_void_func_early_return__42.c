void check(int x) {
    if (x > 0)
        return;
    x = x + 1;
}

int main(void) {
    check(1);
    check(-1);
    return 42;
}
