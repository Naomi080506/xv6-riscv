#define SBRK_ERROR ((char *)-1)

struct stat;
struct rusage; // Add struct rusage to hold the cputime of the child process
struct pstat; // Add to tell the compiler struct pstat exists so the getprocs prototype can use it

// system calls
int fork(void);
int exit(int) __attribute__((noreturn));
int wait(int *);
int wait2(int*, struct rusage*); //Add wait2 to get the cputime of the child process
int getprocs(struct pstat*); //Add getprocs to get the info of all the processes for ps
int getpriority(void); // Add getpriority to get the priority of the current process
int setpriority(int);  // Add setpriority to set the priority of the current process
int rename(const char*, const char*); // Add rename
int pipe(int *);
int write(int, const void *, int);
int read(int, void *, int);
int close(int);
int kill(int);
int exec(const char *, char **);
int open(const char *, int);
int mknod(const char *, short, short);
int unlink(const char *);
int fstat(int fd, struct stat *);
int link(const char *, const char *);
int mkdir(const char *);
int chdir(const char *);
int dup(int);
int getpid(void);
char *sys_sbrk(int, int);
int pause(int);
int uptime(void);
int sync(void);

// ulib.c
int stat(const char *, struct stat *);
char *strcpy(char *, const char *);
void *memmove(void *, const void *, int);
char *strchr(const char *, char c);
int strcmp(const char *, const char *);
char *gets(char *, int max);
uint strlen(const char *);
void *memset(void *, int, uint);
int atoi(const char *);
int memcmp(const void *, const void *, uint);
void *memcpy(void *, const void *, uint);
char *sbrk(int);
char *sbrklazy(int);

// printf.c
void fprintf(int, const char *, ...) __attribute__((format(printf, 2, 3)));
void printf(const char *, ...) __attribute__((format(printf, 1, 2)));

// umalloc.c
void *malloc(uint);
void free(void *);
