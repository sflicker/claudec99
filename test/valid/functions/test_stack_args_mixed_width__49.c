/* Arguments 9..12 go on the stack.  Apple ARM64 packs them by natural
 * size and alignment: i at +0, j at +4, k at +8, l at +16. */
long mix(int a, int b, int c, int d, int e, int f, int g, int h,
         int i, int j, long k, int l) {
    return i + j * 2 + k * 4 + l * 8;
}

int main(void) {
    return mix(0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3L, 4);
}
