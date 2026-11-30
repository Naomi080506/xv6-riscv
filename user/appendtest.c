// appendtest: large O_APPEND writes must land as one contiguous piece.
// usage: appendtest            run all tests
//        appendtest <name>     run tests whose name starts with <name>
//
// Every record is filled with one letter and ends with '\n'.
// Uppercase letter = big record (BIG bytes), lowercase = small (SMALL bytes).
// The checker walks the file record by record: if a big record was split
// by someone else's append, it finds a different letter in the middle.

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

#define BIG   8192      // big record: more than 2 filewrite chunks (3072)
#define SMALL 16
#define NBIG  10        // big records per process
#define NSMALL 1000     // small records per process
#define HDR   16        // test 3: header that a plain writer keeps rewriting

static char rec[BIG];
static char buf[BIG];
static int failures;

static void
fail(char *test, char *msg, int pos)
{
  printf("  FAIL %s: %s (at offset %d)\n", test, msg, pos);
  failures++;
}

// Append n records of size sz filled with letter c, each in ONE write().
static void
appender(char *path, char c, int sz, int n)
{
  int fd = open(path, O_WRONLY | O_APPEND);
  if (fd < 0)
    exit(1);
  memset(rec, c, sz);
  rec[sz - 1] = '\n';
  for (int i = 0; i < n; i++)
    if (write(fd, rec, sz) != sz)
      exit(1);
  close(fd);
  exit(0);
}

static int
readfull(int fd, char *b, int n)
{
  int got = 0, r;
  while (got < n && (r = read(fd, b + got, n - got)) > 0)
    got += r;
  return got;
}

// Walk the file from offset skip. count[] is indexed by letter - 'A'
// (big) or letter - 'a' + 26 (small). Returns 0 if every record is whole.
static int
check(char *test, char *path, int skip, int *count)
{
  int fd = open(path, O_RDONLY);
  int pos = skip;
  if (fd < 0) {
    fail(test, "cannot open file", 0);
    return -1;
  }
  if (skip && readfull(fd, buf, skip) != skip) {
    fail(test, "short header", 0);
    close(fd);
    return -1;
  }
  for (;;) {
    int r = readfull(fd, buf, 1);
    if (r == 0)
      break;
    char c = buf[0];
    int sz, idx;
    if (c >= 'A' && c <= 'Z') {
      sz = BIG;
      idx = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      sz = SMALL;
      idx = c - 'a' + 26;
    } else {
      fail(test, "garbage byte at start of a record", pos);
      close(fd);
      return -1;
    }
    if (readfull(fd, buf + 1, sz - 1) != sz - 1) {
      fail(test, "file ends inside a record", pos);
      close(fd);
      return -1;
    }
    for (int j = 1; j < sz - 1; j++) {
      if (buf[j] != c) {
        fail(test, "record split by another append", pos + j);
        close(fd);
        return -1;
      }
    }
    if (buf[sz - 1] != '\n') {
      fail(test, "record has no newline at its end", pos + sz - 1);
      close(fd);
      return -1;
    }
    count[idx]++;
    pos += sz;
  }
  close(fd);
  return 0;
}

static int
mkempty(char *path)
{
  int fd = open(path, O_CREATE | O_TRUNC | O_WRONLY);
  if (fd < 0)
    return -1;
  close(fd);
  return 0;
}

static int
waitall(int n)
{
  int st, bad = 0;
  for (int i = 0; i < n; i++) {
    wait(&st);
    if (st != 0)
      bad = 1;
  }
  return bad;
}

// Test 1: two processes append 8 KB records to the same file at once.
static void
big_big(void)
{
  char *t = "big_big";
  int count[52] = {0};
  if (mkempty("apt_f") < 0) {
    fail(t, "create", 0);
    return;
  }
  if (fork() == 0)
    appender("apt_f", 'A', BIG, NBIG);
  if (fork() == 0)
    appender("apt_f", 'B', BIG, NBIG);
  if (waitall(2))
    fail(t, "a child's write failed", 0);
  if (check(t, "apt_f", 0, count) == 0 &&
      (count[0] != NBIG || count[1] != NBIG))
    fail(t, "wrong number of records", 0);
  unlink("apt_f");
}

// Test 2: one process appends 8 KB records while another appends 16-byte ones.
static void
big_small(void)
{
  char *t = "big_small";
  int count[52] = {0};
  if (mkempty("apt_f") < 0) {
    fail(t, "create", 0);
    return;
  }
  if (fork() == 0)
    appender("apt_f", 'A', BIG, NBIG);
  if (fork() == 0)
    appender("apt_f", 'x', SMALL, NSMALL);
  if (waitall(2))
    fail(t, "a child's write failed", 0);
  if (check(t, "apt_f", 0, count) == 0 &&
      (count[0] != NBIG || count['x' - 'a' + 26] != NSMALL))
    fail(t, "wrong number of records", 0);
  unlink("apt_f");
}

// Test 3: big appenders plus an ORDINARY (non-append) writer on the same
// file. The plain writer keeps rewriting a 16-byte header at offset 0.
// Must finish (no deadlock) and the appended records must still be whole.
static void
big_plain(void)
{
  char *t = "big_plain";
  int count[52] = {0};
  int fd = open("apt_f", O_CREATE | O_TRUNC | O_WRONLY);
  if (fd < 0) {
    fail(t, "create", 0);
    return;
  }
  memset(rec, 'H', HDR);
  write(fd, rec, HDR);
  close(fd);
  if (fork() == 0)
    appender("apt_f", 'A', BIG, NBIG);
  if (fork() == 0)
    appender("apt_f", 'B', BIG, NBIG);
  if (fork() == 0) {
    char h[HDR];
    memset(h, 'H', HDR);
    for (int i = 0; i < 200; i++) {
      int f = open("apt_f", O_WRONLY);  // offset 0, no O_APPEND
      if (f < 0 || write(f, h, HDR) != HDR)
        exit(1);
      close(f);
    }
    exit(0);
  }
  if (waitall(3))
    fail(t, "a child's write failed", 0);
  if (check(t, "apt_f", HDR, count) == 0 &&
      (count[0] != NBIG || count[1] != NBIG))
    fail(t, "wrong number of records", 0);
  unlink("apt_f");
}

struct test {
  void (*f)(void);
  char *name;
} tests[] = {
  {big_big, "big_big"},
  {big_small, "big_small"},
  {big_plain, "big_plain"},
  {0, 0},
};

static int
hasprefix(char *s, char *p)
{
  while (*p)
    if (*s++ != *p++)
      return 0;
  return 1;
}

int
main(int argc, char *argv[])
{
  char *prefix = argc > 1 ? argv[1] : "";
  int ran = 0;
  for (struct test *t = tests; t->name; t++) {
    if (!hasprefix(t->name, prefix))
      continue;
    int before = failures;
    printf("test %s: ", t->name);
    t->f();
    if (failures == before)
      printf("OK\n");
    ran++;
  }
  if (ran == 0)
    printf("appendtest: no test matches %s\n", prefix);
  else if (failures == 0)
    printf("appendtest: ALL %d TESTS PASSED\n", ran);
  else
    printf("appendtest: %d FAILURE(S)\n", failures);
  exit(failures != 0);
}
