/* A parameter shadows a global of the same name inside its function. */
int x = 5;

int f(int x) {
    return x;
}

int main(void) {
    return f(3) + x;
}
