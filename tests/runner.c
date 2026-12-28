#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char* const environment[] = {(char*) "PATH=/bin", NULL};

/* ukify reads its stub from a fixed system path; the smoke points it at the
 * initrd's writable tmpfs instead. */
static char* const ukify_environment[] = {
    (char*) "PATH=/bin", (char*) "UKIFY_STUB=/tmp/ukify/uki-stub.efi", NULL};

static int wait_child(int pid) {
    int status = 0;

    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;

    return WEXITSTATUS(status);
}

static int run(const char* path, char* const argv[]) {
    const int pid = spawnve(path, argv, environment);
    if (pid < 0) {
        printf("runner: spawn %s failed\n", path);

        return -1;
    }

    return wait_child(pid);
}

static int run_ukify(char* const argv[]) {
    const int pid = spawnve("/bin/ukify", argv, ukify_environment);
    if (pid < 0) {
        printf("runner: spawn ukify failed\n");

        return -1;
    }

    return wait_child(pid);
}

static int write_bytes(const char* path, const void* data, size_t size) {
    const int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0)
        return -1;

    const char* cursor = data;

    while (size != 0) {
        const long written = write(fd, cursor, size);
        if (written <= 0) {
            close(fd);

            return -1;
        }

        cursor += written;
        size -= (size_t) written;
    }

    return close(fd);
}

static long read_bytes(const char* path, void* data, size_t capacity) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    size_t used = 0;

    while (used < capacity) {
        const long got = read(fd, (char*) data + used, capacity - used);
        if (got < 0) {
            close(fd);

            return -1;
        }

        if (got == 0)
            break;

        used += (size_t) got;
    }

    close(fd);

    return (long) used;
}

static void put16(unsigned char* bytes, unsigned value) {
    bytes[0] = (unsigned char) (value & 0xff);
    bytes[1] = (unsigned char) ((value >> 8) & 0xff);
}

static void put32(unsigned char* bytes, unsigned long value) {
    bytes[0] = (unsigned char) (value & 0xff);
    bytes[1] = (unsigned char) ((value >> 8) & 0xff);
    bytes[2] = (unsigned char) ((value >> 16) & 0xff);
    bytes[3] = (unsigned char) ((value >> 24) & 0xff);
}

static unsigned get16(const unsigned char* bytes) {
    return bytes[0] | ((unsigned) bytes[1] << 8);
}

static unsigned long get32(const unsigned char* bytes) {
    return (unsigned long) bytes[0] | ((unsigned long) bytes[1] << 8) |
           ((unsigned long) bytes[2] << 16) | ((unsigned long) bytes[3] << 24);
}

/* A minimal PE32+ image with one .text section, enough for ukify to append
 * payloads the way it does to the real EFI stub. */
static size_t make_stub(unsigned char* image, size_t capacity) {
    memset(image, 0, capacity);

    const size_t pe_offset       = 0x80;
    const size_t optional_offset = pe_offset + 24;
    const size_t table_offset    = optional_offset + 0xf0;

    put16(image, 0x5a4d);
    put32(image + 0x3c, pe_offset);
    put32(image + pe_offset, 0x00004550);
    put16(image + pe_offset + 6, 1);
    put16(image + pe_offset + 20, 0xf0);

    unsigned char* optional = image + optional_offset;

    put16(optional, 0x20b);
    put32(optional + 16, 0x1000);
    put32(optional + 32, 0x1000);
    put32(optional + 36, 0x200);
    put32(optional + 56, 0x2000);
    put32(optional + 60, 0x200);
    put16(optional + 68, 10);
    put32(optional + 108, 16);

    unsigned char* section = image + table_offset;

    memcpy(section, ".text", 6);
    put32(section + 8, 0x20);
    put32(section + 12, 0x1000);
    put32(section + 16, 0x200);
    put32(section + 20, 0x200);
    put32(section + 36, 0x60000020);

    memcpy(image + 0x200, "STUB-TEXT", 9);

    return 0x400;
}

struct uki_section {
    char          name[9];
    unsigned long address;
    unsigned long raw_size;
    unsigned long raw_offset;
    int           count;
};

static int check_uki(const char* path, const unsigned char* kernel, size_t kernel_size,
                     const unsigned char* initrd, size_t initrd_size,
                     const char* cmdline) {
    static unsigned char image[0x10000];

    const long size = read_bytes(path, image, sizeof image);
    if (size < 0)
        return -1;

    if (size < 0x40 || get16(image) != 0x5a4d)
        return -1;

    const size_t pe_offset = get32(image + 0x3c);

    if (pe_offset + 24 > (size_t) size || get32(image + pe_offset) != 0x00004550)
        return -1;

    const unsigned section_count = get16(image + pe_offset + 6);
    const size_t   table         = pe_offset + 24 + get16(image + pe_offset + 20);

    struct uki_section sections[16] = {0};

    unsigned found = 0;

    if (section_count == 0 || section_count > 16 ||
        table + section_count * 40 > (size_t) size)
        return -1;

    for (unsigned index = 0; index < section_count; ++index) {
        const unsigned char* header = image + table + index * 40;

        struct uki_section* section = &sections[found++];

        memcpy(section->name, header, 8);

        section->address    = get32(header + 12);
        section->raw_size   = get32(header + 16);
        section->raw_offset = get32(header + 20);

        if (section->raw_offset + section->raw_size > (unsigned long) size)
            return -1;
    }

    struct uki_section* text            = NULL;
    struct uki_section* astia           = NULL;
    struct uki_section* initrd_section  = NULL;
    struct uki_section* cmdline_section = NULL;

    for (unsigned index = 0; index < found; ++index) {
        struct uki_section* section = &sections[index];

        if (!strcmp(section->name, ".text"))
            text = section;
        else if (!strcmp(section->name, ".astia"))
            astia = section;
        else if (!strcmp(section->name, ".initrd"))
            initrd_section = section;
        else if (!strcmp(section->name, ".cmdline"))
            cmdline_section = section;
    }

    if (text == NULL || text->address != 0x1000 ||
        memcmp(image + text->raw_offset, "STUB-TEXT", 9) != 0)
        return -1;

    if (found != 4 || astia == NULL || initrd_section == NULL || cmdline_section == NULL)
        return -1;

    if (astia->raw_size < kernel_size ||
        memcmp(image + astia->raw_offset, kernel, kernel_size) != 0)
        return -1;

    if (initrd_section->raw_size < initrd_size ||
        memcmp(image + initrd_section->raw_offset, initrd, initrd_size) != 0)
        return -1;

    const size_t cmdline_size = strlen(cmdline) + 1;

    if (cmdline_section->raw_size < cmdline_size ||
        memcmp(image + cmdline_section->raw_offset, cmdline, cmdline_size) != 0)
        return -1;

    return 0;
}

static int make_directory(const char* path) {
    struct stat info;

    if (stat(path, &info) == 0) {
        if (S_ISDIR(info.st_mode))
            return 1;

        printf("runner: ukify: %s is not a directory\n", path);

        return 0;
    }

    if (mkdir(path, 0755) == 0)
        return 1;

    printf("runner: ukify: mkdir %s failed: errno=%d\n", path, errno);

    return 0;
}

static int ukify_require(int condition, const char* message) {
    if (condition)
        return 1;

    printf("runner: ukify: %s\n", message);

    return 0;
}

static int ukify_ready(void) {
    static unsigned char stub[0x400];
    static unsigned char image[0x10000];

    static const char kernel[]  = "SYNTHETIC-KERNEL-IMAGE";
    static const char initrd[]  = "SYNTHETIC-INITRD-IMAGE";
    static const char cmdline[] = "--console-mirror=on --init /sbin/init";

    const char* config = "# ukify smoke\n"
                         "kernel: /tmp/ukify/kernel.elf\n"
                         "initrd: /tmp/ukify/initrd.cpio\n"
                         "args:\n"
                         "  - --console-mirror=on\n"
                         "  - --init /sbin/init\n"
                         "output: /tmp/ukify/astia.efi\n";

    const char* bad_config = "kernel: /tmp/ukify/kernel.elf\n"
                             "unknown-key: 1\n";

    if (!ukify_require(make_directory("/tmp/ukify"), "cannot create the test directory"))
        return 0;

    const size_t stub_size = make_stub(stub, sizeof stub);

    if (!ukify_require(
            write_bytes("/tmp/ukify/uki-stub.efi", stub, stub_size) == 0 &&
                write_bytes("/tmp/ukify/kernel.elf", kernel, sizeof kernel) == 0 &&
                write_bytes("/tmp/ukify/initrd.cpio", initrd, sizeof initrd) == 0 &&
                write_bytes("/tmp/ukify/uki.yaml", config, strlen(config)) == 0 &&
                write_bytes("/tmp/ukify/bad.yaml", bad_config, strlen(bad_config)) == 0,
            "cannot write the test inputs"))
        return 0;

    char* build[] = {(char*) "ukify", (char*) "-c", (char*) "/tmp/ukify/uki.yaml", NULL};

    if (!ukify_require(run_ukify(build) == 0, "first build failed"))
        return 0;

    if (!ukify_require(check_uki("/tmp/ukify/astia.efi", (const unsigned char*) kernel,
                                 sizeof kernel, (const unsigned char*) initrd,
                                 sizeof initrd, cmdline) == 0,
                       "first build produced an unexpected image"))
        return 0;

    /* Rebuilding from a previous UKI must replace the payload sections, not
     * duplicate them, and must keep the stub's own sections where they are. */
    const long uk_size = read_bytes("/tmp/ukify/astia.efi", image, sizeof image);

    if (!ukify_require(uk_size > 0 && write_bytes("/tmp/ukify/uki-stub.efi", image,
                                                  (size_t) uk_size) == 0,
                       "cannot stage the previous UKI"))
        return 0;

    if (!ukify_require(run_ukify(build) == 0, "rebuild failed"))
        return 0;

    if (!ukify_require(check_uki("/tmp/ukify/astia.efi", (const unsigned char*) kernel,
                                 sizeof kernel, (const unsigned char*) initrd,
                                 sizeof initrd, cmdline) == 0,
                       "rebuild did not replace the payload sections"))
        return 0;

    /* Without UKIFY_STUB the tool must find the installed stub path. */
    if (!ukify_require(make_directory("/lib/astia"), "cannot create /lib/astia"))
        return 0;

    if (!ukify_require(write_bytes("/lib/astia/uki-stub.efi", stub, stub_size) == 0,
                       "cannot stage the default stub"))
        return 0;

    char* default_build[] = {(char*) "ukify",
                             (char*) "-c",
                             (char*) "/tmp/ukify/uki.yaml",
                             (char*) "-o",
                             (char*) "/tmp/ukify/default.efi",
                             NULL};

    if (!ukify_require(run("/bin/ukify", default_build) == 0,
                       "default stub build failed"))
        return 0;

    if (!ukify_require(check_uki("/tmp/ukify/default.efi", (const unsigned char*) kernel,
                                 sizeof kernel, (const unsigned char*) initrd,
                                 sizeof initrd, cmdline) == 0,
                       "default stub build produced an unexpected image"))
        return 0;

    printf("runner: ukify used the default stub path\n");

    char* bad[] = {(char*) "ukify", (char*) "-c", (char*) "/tmp/ukify/bad.yaml", NULL};

    if (!ukify_require(run("/bin/ukify", bad) != 0, "accepted an unknown config key"))
        return 0;

    printf("runner: ukify assembled and rebuilt the UKI\n");

    return 1;
}

static int mount_tmpfs(const char* target) {
    const long result = astia_mount("tmpfs", target, NULL);
    if (result < 0) {
        printf("runner: mount tmpfs on %s failed: %ld\n", target, result);

        return 0;
    }

    return 1;
}

int main(void) {
    if (!mount_tmpfs("/tmp") || !mount_tmpfs("/lib/astia"))
        return 40;

    if (!ukify_ready())
        return 41;

    printf("UKIFY_OK\n");

    return 0;
}
