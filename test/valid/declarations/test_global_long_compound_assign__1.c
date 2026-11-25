/* A long global needs 64-bit loads and stores; an int global is updated
 * with ++, -- and compound assignment. */
long big = 5000000000L;
int count;

int main(void) {
    big = big + 1;
    big -= 2;
    count += 3;
    count--;
    ++count;
    return big == 4999999999L && count == 3;
}
