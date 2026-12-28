/*
 * No-op second lifecycle image for the ukify smoke.
 *
 * The stock boot initrd pairs /sbin/init with /bin/init_libc, a full libc
 * regression suite.  This smoke only exercises ukify, so it replaces the
 * second image with an immediate success to keep the run short and
 * independent of that suite's timing.
 */

int main(void) {
    return 0;
}
