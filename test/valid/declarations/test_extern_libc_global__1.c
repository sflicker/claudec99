/* optind is defined by the C library, not in this file, so the ARM64
 * backend reaches it through the GOT.  Its initial value is 1. */
extern int optind;

int main(void) {
    return optind;
}
