/* Support code for compiled Kurz programs. Clang turns it into LLVM code, which is joined to each program. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#ifdef EXTRAS /* JSON, tables and the web, at the end of this file, are only there for the programs that use them */
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

typedef const char *Text;

#define RARE __attribute__((noreturn, cold, noinline))

/* snprintf. On Windows this calls the function underneath it, from the library the other output uses. */
static int write_text(char *buffer, size_t size, Text format, ...) {
    va_list values;
    va_start(values, format);
#ifdef _WIN32
    /* 2: behave like standard C; 32: and round like it, so that 1.25 with one decimal is 1.2 on every system */
    int length = __stdio_common_vsprintf(2 | 32, buffer, size, format, NULL, values);
#else
    int length = vsnprintf(buffer, size, format, values);
#endif
    va_end(values);
    return length;
}

static void (*end_screen)(void); /* gives the terminal back, in a program that has a screen */
static void (*end_sending)(void); /* stops requests that nobody waited for */
static Text test_name; /* the test that is running, or NULL */
RARE static void test_failed(Text message, int line);

/* try: the code inside it is a function of its own. If something fails there, the program jumps back to rt_try.
   On Windows, NULL stands for a plain jump, which needs no information about the functions it leaves. */
#ifdef _WIN32
#define REMEMBER_PLACE(place) _setjmp(place, NULL)
#else
#define REMEMBER_PLACE(place) _setjmp(place)
#define longjmp _longjmp
#endif

typedef struct Try {
    struct Try *outer;
    jmp_buf place;
} Try;

static Try *trying;     /* the innermost try that is running, or NULL */
static Text problem;    /* what went wrong last */
static int problem_line;
/* What a web server answers: 400 for a wrong request, 404 for something that is not there, 500 for other problems */
static int problem_status, next_status = 500;
static Text file_names; /* a line for each file: its name, a tab and how many lines come before it */
Text rt_copy(Text text);

/* Gives back 1 if it failed, and otherwise what the code itself gives: how it wants to go on. */
__attribute__((noinline)) int64_t rt_try(int64_t (*code)(void *), void *variables) {
    Try own;
    own.outer = trying;
    trying = &own;
    if (REMEMBER_PLACE(own.place)) {
        trying = own.outer;
        return 1;
    }
    int64_t result = code(variables);
    trying = own.outer;
    return result;
}

Text rt_problem(void) {
    return problem;
}

void rt_files(Text names) {
    file_names = names;
}

RARE void rt_fail(Text message, int line);

/* fail(404, "...") also chooses what a web server answers. */
RARE void rt_fail_status(int64_t status, Text message, int line) {
    if (status < 400 || status > 599) rt_fail("the status in fail is a number from 400 to 599", line);
    next_status = (int)status;
    rt_fail(message, line);
}

Text rt_join(Text a, Text b);

/* A model that may be nothing, before one of its fields or functions is used */
void rt_not_nothing(void *item, Text name, int line) {
    if (!item) rt_fail(rt_join(rt_join("this is nothing, so it has no \"", name), "\""), line);
}

/* A model that may be nothing, given to a function that needs one */
void rt_not_missing(void *item, Text name, int line) {
    if (!item) rt_fail(rt_join(rt_join("\"", name), "\" is nothing here, but it needs a value"), line);
}

/* Where a line is: " on line 3", or " in bank.kurz on line 3" if it is not in the main file */
static void write_place(char *buffer, size_t size, int line) {
    int best = 0, length = 0;
    Text name = "";
    for (Text file = file_names; file && *file; file = strchr(file, '\n') + 1) {
        int before = atoi(strchr(file, '\t') + 1);
        if (before >= line) break;
        best = before;
        name = file;
        length = (int)strcspn(file, "\t");
    }
    if (best) write_text(buffer, size, " in %.*s on line %d", length, name, line - best);
    else write_text(buffer, size, " on line %d", line);
}

RARE void rt_fail(Text message, int line) {
    if (trying) {
        problem = rt_copy(message);
        problem_line = line;
        problem_status = next_status;
        next_status = 500;
        longjmp(trying->place, 1);
    }
    if (test_name) test_failed(message, line);
    if (end_sending) end_sending();
    if (end_screen) end_screen();
    fflush(stdout);
    char place[300];
    write_place(place, sizeof place, line);
    fputs("error", stderr);
    fputs(place, stderr);
    fputs(": ", stderr);
    fputs(message, stderr);
    fputs("\n", stderr);
    _Exit(1);
}

static void find_stack(void);
void rt_root(void **variable);

void rt_start(void) {
    find_stack();
    rt_root((void **)&problem);
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

void rt_end(void) {
    if (end_sending) end_sending();
    if (end_screen) end_screen();
    fflush(stdout);
}

/* Whole numbers: every operation is checked, so a result is never silently wrong. */
int64_t rt_add(int64_t a, int64_t b, int line) {
    int64_t result;
    if (__builtin_add_overflow(a, b, &result)) rt_fail("the number is too large", line);
    return result;
}

int64_t rt_sub(int64_t a, int64_t b, int line) {
    int64_t result;
    if (__builtin_sub_overflow(a, b, &result)) rt_fail("the number is too large", line);
    return result;
}

int64_t rt_mul(int64_t a, int64_t b, int line) {
    int64_t result;
    if (__builtin_mul_overflow(a, b, &result)) rt_fail("the number is too large", line);
    return result;
}

__attribute__((noinline, cold)) void rt_too_large(int64_t is_too_large, int line) {
    if (is_too_large) rt_fail("the number is too large", line);
}

int64_t rt_shift_left(int64_t a, int64_t b, int line) {
    if (b < 0) rt_fail("cannot shift by a number below 0", line);
    int64_t result = b > 63 ? 0 : (int64_t)((uint64_t)a << b);
    if (a && (b > 62 || result >> b != a)) rt_fail("the number is too large", line);
    return result;
}

/* a << b where only the lowest bits are used, as in a << b & 255 */
int64_t rt_shift_low_bits(int64_t a, int64_t b, int line) {
    if (b < 0) rt_fail("cannot shift by a number below 0", line);
    return b > 63 ? 0 : (int64_t)((uint64_t)a << b);
}

int64_t rt_shift_right(int64_t a, int64_t b, int line) {
    if (b < 0) rt_fail("cannot shift by a number below 0", line);
    return a >> (b > 63 ? 63 : b);
}

/* // and % round down, so -7 // 2 is -4 and -7 % 2 is 1. */
int64_t rt_floordiv(int64_t a, int64_t b, int line) {
    if (b == 0) rt_fail("cannot divide by zero", line);
    if (b == -1) return rt_sub(0, a, line);
    return a / b - (a % b != 0 && (a % b < 0) != (b < 0));
}

int64_t rt_mod(int64_t a, int64_t b, int line) {
    if (b == 0) rt_fail("cannot divide by zero", line);
    if (b == -1) return 0;
    int64_t rest = a % b;
    return rest != 0 && (rest < 0) != (b < 0) ? rest + b : rest;
}

double rt_div(double a, double b, int line) {
    if (b == 0) rt_fail("cannot divide by zero", line);
    return a / b;
}

/* Memory. Unused memory is found and reused automatically: anything that can still be reached from the
   stack, the shared variables or another reachable object is kept, and the rest is free again.
   All of it is in one range of addresses, divided into units of 64 KB, so that finding out what an address belongs to
   takes one look in a table. Small objects live in blocks of one unit, with cells of the same size. Large objects get
   units of their own. After a collection, new objects go into the cells that were not marked, in the order of their
   addresses, so nothing has to be done for the free cells in advance. */
#define UNIT 65536
#define SMALL 8256
#define FIRST_COLLECTION (256 * 1024) /* little enough to stay in the processor's cache */
#define MOST_EXTRA (2 * 1024 * 1024)

typedef struct Block {
    struct Block *next;   /* the next one of this size with free cells */
    uint64_t inverse;     /* 2^32 / size, rounded up: multiplying by it is faster than dividing. 0 for a large object. */
    size_t size;          /* of each object */
    size_t count;         /* of objects */
    size_t units;
    size_t tried;         /* the cells before this one are in use, or were given out since the last collection */
    bool pointers;        /* the objects can refer to other objects */
    char *start;
} Block;

typedef struct Cell {
    struct Cell *next;
} Cell;

/* Free cells beside each other, which new objects are taken from */
typedef struct Run {
    char *at, *end;
    Block *block;   /* where they are */
    Block *others;  /* blocks that may have more */
    Cell *returned; /* single cells that were given back before a collection */
} Run;

/* The larger sizes are a little above a power of two. That keeps neighbouring lists out of the same few places of the
   processor's cache. */
static const uint16_t class_sizes[] = {16,  24,  32,  40,  48,  56,  64,  72,  80,   96,   112,  128,  144,  168,  200, 240,
                                       272, 336, 400, 528, 656, 784, 936, 1088, 1536, 2112, 3072, 4160, 6144, SMALL};
#define CLASSES (sizeof class_sizes / sizeof *class_sizes)

static Run runs[CLASSES][2];
static uint8_t class_of[SMALL / 8 + 1];
static char *heap;            /* where the range starts */
static size_t heap_units;     /* how many units it can have */
static size_t top;            /* units from here on were never used */
static size_t ready;          /* the table has room for this many units */
static size_t first_free;     /* no unit before this one is free */
static Block **table;         /* the block that each unit belongs to, or NULL */
/* What is known about the blocks is kept outside of them. At the start of each unit it would compete for the same few
   places of the processor's cache. */
static Block *blocks;         /* one for each unit; a large object uses the one of its first unit */
#define MARK_WORDS 64
static uint64_t *marks;       /* 64 words for each unit, with one bit for each object: still in use */
static unsigned char *usable; /* whether the system has given the unit its memory; 2: and a large object left it */
static size_t left_end;       /* units from here on were not left by a large object */
static size_t allocated, next_collection = FIRST_COLLECTION;
static void **roots[4096];
static size_t root_count;
static struct { char *object; size_t size; } *pending; /* objects whose contents still need checking */
static size_t pending_count, pending_size;
static char *stack_base;

/* The last long texts whose letters were counted: going through a text by position asks for the same one many times.
   A collection forgets them, because other texts can come to the same addresses. */
typedef struct Known {
    Text text;
    int64_t length;
    bool plain; /* each letter is one byte */
    int64_t *places; /* otherwise: where every 64th letter starts, once a letter far from the start is asked for */
} Known;

static Known known[16];

/* Which of them belongs to a text. Large texts start at multiples of 64, and others at multiples of 8. */
static inline Known *known_for(Text text) {
    return &known[((uintptr_t)text >> 4 ^ (uintptr_t)text >> 6) & 15];
}

RARE static void out_of_memory(void) {
    if (end_screen) end_screen();
    fflush(stdout);
    fputs("error: out of memory\n", stderr);
    _Exit(1);
}

/* Addresses without memory, or NULL */
static void *reserve(size_t size) {
#ifdef _WIN32
    return VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_READWRITE);
#else
    void *place = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    return place == MAP_FAILED ? NULL : place;
#endif
}

/* Memory for reserved addresses. It starts out as zeros. */
static void supply(void *place, size_t size) {
#ifdef _WIN32
    if (!VirtualAlloc(place, size, MEM_COMMIT, PAGE_READWRITE)) out_of_memory();
#else
    if (mprotect(place, size, PROT_READ | PROT_WRITE)) out_of_memory();
#endif
}

/* Gives the memory back to the system, and keeps the addresses */
static void withdraw(size_t unit, size_t count) {
#ifdef _WIN32
    VirtualFree(heap + unit * UNIT, count * UNIT, MEM_DECOMMIT);
#else
    mmap(heap + unit * UNIT, count * UNIT, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
    memset(usable + unit, 0, count);
}

static void start_heap(void) {
    if (heap) return; /* each test has a thread of its own, and they share the memory */
    /* The heap and its tables share one range of addresses: Windows can need 2 MB more for its own tables when there are
       several large ranges. */
    size_t each = UNIT + sizeof *table + sizeof *usable + sizeof *blocks + MARK_WORDS * sizeof *marks;
    char *place = NULL;
    for (heap_units = (size_t)1 << 24; !place; heap_units /= 2) { /* 1 TB, or less if the system has a limit */
        if (heap_units < 8192) out_of_memory();
        place = reserve(heap_units * each + UNIT);
        if (place) break;
    }
    heap = (char *)(((uintptr_t)place + UNIT - 1) & ~(uintptr_t)(UNIT - 1));
    marks = (uint64_t *)(heap + heap_units * UNIT); /* each table starts at a whole unit, as heap_units is a power of two */
    blocks = (Block *)(marks + heap_units * MARK_WORDS);
    table = (Block **)(blocks + heap_units);
    usable = (unsigned char *)(table + heap_units);
}

static bool are_free(size_t unit, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (unit + i < top && table[unit + i]) return false;
    return true;
}

static void own(Block *block, size_t unit, size_t count) {
    if (unit + count > heap_units) out_of_memory();
    while (unit + count > ready) { /* 64 KB of the table is enough for 512 MB */
        supply(table + ready, UNIT);
        supply(usable + ready, UNIT / sizeof *table);
        supply(blocks + ready, UNIT / sizeof *table * sizeof *blocks);
        supply(marks + ready * MARK_WORDS, UNIT / sizeof *table * MARK_WORDS * sizeof *marks);
        ready += UNIT / sizeof *table;
    }
    for (size_t i = 0; i < count; i++) {
        size_t from = i;
        while (i < count && !usable[unit + i]) i++;
        if (i > from) supply(heap + (unit + from) * UNIT, (i - from) * UNIT);
    }
    memset(usable + unit, 1, count);
    for (size_t i = 0; i < count; i++) table[unit + i] = block;
    if (unit + count > top) top = unit + count;
}

/* The first place with this many free units. is_new: all of the memory is zeros */
static Block *take_units(size_t count, bool *is_new) {
    while (first_free < top && table[first_free]) first_free++;
    size_t unit = first_free;
    for (size_t i = 0; i < count && unit < top; i++) {
        if (unit + i < top && table[unit + i]) {
            unit += i + 1;
            while (unit < top && table[unit]) unit++;
            i = (size_t)-1;
        }
    }
    if (unit > top) unit = top;
    *is_new = true;
    for (size_t i = 0; i < count && unit + i < ready; i++) *is_new &= !usable[unit + i];
    Block *block = blocks + unit;
    own(block, unit, count);
    return block;
}

static uint64_t *marks_of(Block *block) {
    return marks + (block - blocks) * MARK_WORDS;
}

static size_t unit_of(void *address) {
    return (size_t)((char *)address - heap) / UNIT;
}

/* keeping: the system gets the memory back only if nothing uses it until the next collection. Asking for it again takes
   much longer than using it, and a program that makes large objects goes on doing so. */
static void free_units(Block *block, bool keeping) {
    size_t unit = (size_t)(block - blocks), count = block->units;
    memset(table + unit, 0, count * sizeof *table);
    if (count > 1 && !keeping) withdraw(unit, count);
    else if (count > 1) {
        memset(usable + unit, 2, count);
        if (unit + count > left_end) left_end = unit + count;
    }
    if (unit < first_free) first_free = unit;
}

/* What large objects left before the last collection, and nothing has used since */
static void withdraw_unused(void) {
    for (size_t unit = 0; unit < left_end; unit++) {
        size_t from = unit;
        while (unit < left_end && usable[unit] == 2) unit++;
        if (unit > from) withdraw(from, unit - from);
    }
    left_end = 0;
}

static inline void mark(uintptr_t address) {
    uintptr_t place = address - (uintptr_t)heap;
    if (place >= top * UNIT) return;
    Block *block = table[place / UNIT];
    if (!block || address < (uintptr_t)block->start) return;
    size_t i = (address - (uintptr_t)block->start) * block->inverse >> 32;
    if (i >= block->count) return;
    uint64_t *word = marks_of(block) + i / 64, bit = (uint64_t)1 << i % 64;
    if (*word & bit) return;
    *word |= bit;
    if (!block->pointers) return;
    if (pending_count == pending_size) {
        pending_size = pending_size ? pending_size * 2 : 4096;
        pending = realloc(pending, pending_size * sizeof *pending);
        if (!pending) out_of_memory();
    }
    pending[pending_count].object = block->start + i * block->size;
    pending[pending_count++].size = block->size;
}

static void mark_range(char *from, char *to) {
    from = (char *)(((uintptr_t)from + 7) & ~(uintptr_t)7);
    for (; from + 8 <= to; from += 8) mark(*(uintptr_t *)from);
}

static void sweep(void) {
    size_t live = 0;
    withdraw_unused();
    memset(runs, 0, sizeof runs);
    memset(known, 0, sizeof known);
    for (size_t unit = top; unit-- > 0;) { /* backwards, so that the lists of blocks start with the lowest */
        Block *block = table[unit];
        if (block != blocks + unit) continue;
        size_t used = 0;
        for (size_t i = 0; i < block->count; i += 64) used += (size_t)__builtin_popcountll(marks_of(block)[i / 64]);
        if (!used) {
            free_units(block, true);
            continue;
        }
        live += used * block->size;
        block->tried = 0;
        if (block->inverse && used < block->count) {
            Run *run = &runs[class_of[block->size / 8]][block->pointers];
            block->next = run->others;
            run->others = block;
        }
    }
    while (top && !table[top - 1]) top--;
    allocated = 0;
    /* A small program can use as much again before the next one, and a large program half as much again. */
    next_collection = live / 2 + (live < FIRST_COLLECTION ? FIRST_COLLECTION : live < MOST_EXTRA ? live : MOST_EXTRA);
}

__attribute__((noinline)) static void collect_from(char *stack_top) {
    memset(marks, 0, top * MARK_WORDS * sizeof *marks);
    for (size_t i = 0; i < root_count; i++) mark((uintptr_t)*roots[i]);
    mark_range(stack_top, stack_base);
    /* An object waits here for a moment, while the processor fetches it from memory. */
    struct { char *object; size_t size; } soon[8] = {0};
    size_t waiting = 0;
    for (size_t i = 0; pending_count || waiting; i = (i + 1) % 8) {
        char *object = soon[i].object;
        size_t size = soon[i].size;
        soon[i].object = NULL;
        if (pending_count) {
            soon[i].object = pending[--pending_count].object;
            soon[i].size = pending[pending_count].size;
            __builtin_prefetch(soon[i].object);
            waiting++;
        }
        if (!object) continue;
        waiting--;
        mark_range(object, object + size);
    }
    sweep();
}

__attribute__((noinline)) static void collect(void) {
    __builtin_unwind_init(); /* puts values held in registers on the stack, where they can be found */
    char *volatile here = __builtin_frame_address(0);
    void *volatile low[1];
    collect_from((char *)low < here ? (char *)low : here);
}

/* A function that calls itself without end fills the stack. The system reports that as a broken memory access, which is
   shown as a clear message instead. The handler needs some room of its own to run in. */
RARE static void stack_full(void) {
    Text message = "a function calls itself too many times; check that it stops";
    if (test_name) test_failed(message, 0);
    if (end_screen) end_screen();
    fflush(stdout);
    fputs("error: ", stderr);
    fputs(message, stderr);
    fputs("\n", stderr);
    _Exit(1);
}

#ifdef _WIN32
static LONG CALLBACK broken_access(EXCEPTION_POINTERS *problem) {
    if (problem->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) stack_full();
    return EXCEPTION_CONTINUE_SEARCH;
}

static void watch_stack(char *low) {
    static bool watching;
    ULONG room = 65536;
    (void)low;
    SetThreadStackGuarantee(&room);
    if (!watching) AddVectoredExceptionHandler(1, broken_access);
    watching = true;
}
#else
static char *stack_low;

static void broken_access(int sign, siginfo_t *details, void *state) {
    char *place = details->si_addr;
    (void)state;
    if (place < stack_base && place > stack_low - 1024 * 1024) stack_full();
    signal(sign, SIG_DFL); /* something else: it happens again and ends the program */
}

static void watch_stack(char *low) {
    stack_t room = {.ss_sp = malloc(65536), .ss_size = 65536};
    struct sigaction action = {.sa_flags = SA_SIGINFO | SA_ONSTACK};
    stack_low = low;
    if (!room.ss_sp || sigaltstack(&room, NULL)) return;
    action.sa_sigaction = broken_access;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL); /* what a Mac reports */
}
#endif

static void find_stack(void) {
#ifdef _WIN32
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    stack_base = (char *)high;
    watch_stack((char *)low);
#elif defined(__APPLE__)
    stack_base = pthread_get_stackaddr_np(pthread_self());
    watch_stack(stack_base - pthread_get_stacksize_np(pthread_self()));
#else
    pthread_attr_t attributes;
    void *low;
    size_t size;
    pthread_getattr_np(pthread_self(), &attributes);
    pthread_attr_getstack(&attributes, &low, &size);
    pthread_attr_destroy(&attributes);
    stack_base = (char *)low + size;
    watch_stack(low);
#endif
    for (size_t i = 0, class = 0; i <= SMALL / 8; i++) {
        if (i * 8 > class_sizes[class]) class++;
        class_of[i] = (uint8_t)class;
    }
    start_heap();
}

#define ASIDE 2048 /* large objects start at different places in their unit, for the same reason */

static void *large_object(size_t size, bool pointers) {
    size_t units = (size + ASIDE + UNIT - 1) / UNIT;
    bool is_new;
    Block *block = take_units(units, &is_new);
    size_t unit = (size_t)(block - blocks);
    *block = (Block){.size = size, .count = 1, .units = units, .pointers = pointers};
    *marks_of(block) = 0;
    block->start = heap + unit * UNIT + unit * 5 % 32 * 64;
    if (pointers && !is_new) memset(block->start, 0, size);
    return block->start;
}

/* The first cell from i onwards that is marked, or that is not, or count */
static inline size_t next_marked(uint64_t *words, size_t i, size_t count, bool marked) {
    while (i < count) {
        uint64_t word = (marked ? words[i / 64] : ~words[i / 64]) >> i % 64;
        if (word) {
            i += (size_t)__builtin_ctzll(word);
            return i < count ? i : count;
        }
        i = (i / 64 + 1) * 64;
    }
    return count;
}

/* Finds the next free cells beside each other, for when a run is used up. */
__attribute__((noinline)) static void *next_cell(Run *run, size_t size, bool pointers) {
    if (run->returned) {
        Cell *cell = run->returned;
        run->returned = cell->next;
        return cell;
    }
    while (true) {
        Block *block = run->block;
        if (block) {
            size_t from = next_marked(marks_of(block), block->tried, block->count, false);
            if (from < block->count) {
                block->tried = next_marked(marks_of(block), from, block->count, true);
                run->at = block->start + from * size;
                run->end = block->start + block->tried * size;
                break;
            }
        }
        if (run->others) {
            run->block = run->others;
            run->others = run->others->next;
            continue;
        }
        bool is_new;
        block = take_units(1, &is_new);
        *block = (Block){.size = size, .count = UNIT / size, .units = 1, .pointers = pointers, .inverse = ((1ull << 32) + size - 1) / size};
        memset(marks_of(block), 0, MARK_WORDS * sizeof *marks);
        block->start = heap + (size_t)(block - blocks) * UNIT;
        run->block = block;
    }
    void *object = run->at;
    run->at += size;
    return object;
}

/* Most objects and texts are small. For those, a few moves here are faster than calling memset or memcpy: the last one
   can overlap the one before it. The size of a cell is at least 16. */
static inline void clear_cell(char *cell, size_t size) {
    if (size > 64) {
        if (size > 256) {
            memset(cell, 0, size);
            return;
        }
        for (size_t i = 0; i < size - 32; i += 32) memset(cell + i, 0, 32);
        memset(cell + size - 32, 0, 32);
        return;
    }
    memset(cell, 0, 16);
    if (size > 32) {
        memset(cell + 16, 0, 16);
        memset(cell + size - 32, 0, 16);
    }
    memset(cell + size - 16, 0, 16);
}

static inline void copy_short(char *to, const char *from, size_t size) {
    if (size > 128) memcpy(to, from, size);
    else if (size > 32) { /* the last 32 are read first: writing the others may already change them if they overlap */
        char end[32];
        memcpy(end, from + size - 32, 32);
        for (size_t i = 0; i < size - 32; i += 32) memcpy(to + i, from + i, 32);
        memcpy(to + size - 32, end, 32);
    } else if (size >= 16) {
        char start[16], end[16];
        memcpy(start, from, 16), memcpy(end, from + size - 16, 16);
        memcpy(to, start, 16), memcpy(to + size - 16, end, 16);
    } else if (size >= 8) {
        uint64_t start, end;
        memcpy(&start, from, 8), memcpy(&end, from + size - 8, 8);
        memcpy(to, &start, 8), memcpy(to + size - 8, &end, 8);
    } else if (size >= 4) {
        uint32_t start, end;
        memcpy(&start, from, 4), memcpy(&end, from + size - 4, 4);
        memcpy(to, &start, 4), memcpy(to + size - 4, &end, 4);
    } else if (size) {
        char middle = from[size / 2], end = from[size - 1];
        to[0] = from[0], to[size / 2] = middle, to[size - 1] = end;
    }
}

/* An object that no address just past its end is used for, such as a model. Memory that can refer to other objects
   starts out as zeros. */
__attribute__((always_inline)) static inline void *exact_object(size_t size, bool pointers) {
    if (allocated > next_collection) collect();
    if (size > SMALL) {
        allocated += size;
        return large_object(size, pointers);
    }
    size_t class = class_of[(size + 7) / 8];
    size = class_sizes[class]; /* the whole cell is searched for references, so none may be left over */
    allocated += size;
    Run *run = &runs[class][pointers];
    void *object = run->at;
    if (run->at < run->end) run->at += size;
    else object = next_cell(run, size, pointers);
    if (pointers) clear_cell(object, size);
    return object;
}

/* New memory. One byte more is asked for, so that an address just past the end still belongs to this object. */
__attribute__((noinline)) static void *rt_alloc(size_t size, bool pointers) {
    return exact_object(size + 1, pointers);
}


/* A new model. The compiler tells LLVM that this gives new memory and changes nothing else, so that LLVM can leave out a
   model that is only used where it is made. That needs this function to stay one call. */
__attribute__((noinline)) void *rt_new(int64_t fields, int64_t pointers) {
    return exact_object((size_t)fields * 8, pointers);
}

/* Memory from rt_alloc that nothing refers to any more, such as the old items of a list that grew */
__attribute__((noinline)) static void give_back(void *object) {
    if (!object) return;
    Block *block = table[unit_of(object)];
    if (!block->inverse) {
        allocated -= block->size < allocated ? block->size : allocated;
        free_units(block, false);
        return;
    }
    Run *run = &runs[class_of[block->size / 8]][block->pointers];
    ((Cell *)object)->next = run->returned;
    run->returned = object;
    allocated -= block->size < allocated ? block->size : allocated;
}

/* Makes room for more at the end of an object, by copying it if it cannot stay where it is. used: the bytes to keep */
__attribute__((noinline)) static void *enlarge(void *object, size_t used, size_t size, bool pointers) {
    if (object && size > SMALL) {
        Block *block = table[unit_of(object)];
        size_t units = (size + 1 + ASIDE + UNIT - 1) / UNIT, unit = (size_t)(block - blocks);
        if (!block->inverse && are_free(unit + block->units, units - block->units)) {
            size_t more = units - block->units;
            bool is_new = true;
            for (size_t i = 0; i < more && unit + block->units + i < ready; i++) is_new &= !usable[unit + block->units + i];
            own(block, unit + block->units, more);
            char *end = heap + (unit + block->units) * UNIT;
            if (pointers && !is_new) memset(end, 0, more * UNIT);
            if (pointers) memset(block->start + block->size, 0, (size_t)(end - block->start) - block->size);
            allocated += size + 1 - block->size;
            block->units = units;
            block->size = size + 1;
            return object;
        }
    }
    void *result = rt_alloc(size, pointers);
    if (used) copy_short(result, object, used);
    return result;
}

/* A shared variable that refers to an object */
void rt_root(void **variable) {
    if (root_count == sizeof roots / sizeof *roots) out_of_memory();
    roots[root_count++] = variable;
}

/* Text */

/* A text for each letter, so that single letters need no memory. A text of one letter in the source is one of these too,
   so two of them are the same letter exactly when they are at the same address. */
#define FOUR(i) {i, 0}, {i + 1, 0}, {i + 2, 0}, {i + 3, 0}
#define SIXTEEN(i) FOUR(i), FOUR(i + 4), FOUR(i + 8), FOUR(i + 12)
const char rt_single[128][2] = {SIXTEEN(0),  SIXTEEN(16), SIXTEEN(32), SIXTEEN(48),
                                    SIXTEEN(64), SIXTEEN(80), SIXTEEN(96), SIXTEEN(112)};

/* Most texts are short, and going through those here is faster than calling strlen and memcpy. */
static inline size_t short_length(Text text) {
    for (size_t i = 0; i < 16; i++)
        if (!text[i]) return i;
    return 16 + strlen(text + 16);
}

/* Copies a text without its end mark. Gives back where the next one goes. */
static inline char *put_short(char *to, Text text) {
    for (size_t i = 0; i < 16; i++) {
        if (!text[i]) return to + i;
        to[i] = text[i];
    }
    size_t rest = strlen(text + 16);
    memcpy(to + 16, text + 16, rest);
    return to + 16 + rest;
}

Text rt_join(Text a, Text b) {
    size_t first = short_length(a), second = short_length(b);
    char *result = rt_alloc(first + second + 1, false);
    copy_short(result, a, first);
    copy_short(result + first, b, second);
    result[first + second] = '\0';
    return result;
}

/* The bytes that a text can have without moving. Its end mark and the address after that stay inside the object. */
static inline int64_t room_of(Text text) {
    return (int64_t)table[unit_of((void *)text)]->size - 2;
}

__attribute__((noinline)) static void extend_far(Text *variable, Text text, Text more, size_t added, int64_t *length, int64_t *room) {
    size_t used = *length < 0 ? strlen(text) : (size_t)*length, all = used + added;
    char *result = (char *)text;
    if (*length < 0) {
        result = rt_alloc(all + 1, false);
        memcpy(result, text, used);
    } else {
        result = enlarge(result, used, all + all / 2 + 16, false);
    }
    memcpy(result + used, more, added);
    result[all] = '\0';
    if (*length >= 0 && result != text) give_back((void *)text);
    *length = (int64_t)all;
    *room = room_of(result);
    *variable = result;
}

/* A text that changes where it is may not keep what is known about it. */
static inline void forget(Text text) {
    Known *place = known_for(text);
    if (place->text == text) place->text = NULL;
}

/* text += more, for a variable that is the only one with this text: more goes behind it if there is room. length: how
   many bytes the text has, or -1 if something else can have it too, so that it has to stay as it is. room: how many it
   can have where it is, once length is known. */
void rt_grow_text(Text *variable, Text text, Text more, int64_t *length, int64_t *room) {
    size_t added = short_length(more);
    int64_t used = *length;
    if (used >= 0) forget(text);
    if (__builtin_expect(used < 0 || used + (int64_t)added > *room, false)) {
        extend_far(variable, text, more, added, length, room);
        return;
    }
    char *end = (char *)text + used;
    copy_short(end, more, added);
    end[added] = '\0';
    *length = used + (int64_t)added;
}

static Text copy_part(Text text, size_t length) {
    char *result = rt_alloc(length + 1, false);
    copy_short(result, text, length);
    result[length] = '\0';
    return result;
}

Text rt_copy(Text text) {
    return copy_part(text, strlen(text));
}

/* Writes a whole number without an end mark. Gives back its length. */
static size_t write_int(char *buffer, int64_t x) {
    char digits[20];
    size_t count = 0, length = 0;
    uint64_t rest = x < 0 ? -(uint64_t)x : (uint64_t)x;
    do digits[count++] = (char)('0' + rest % 10);
    while (rest /= 10);
    if (x < 0) buffer[length++] = '-';
    while (count) buffer[length++] = digits[--count];
    return length;
}

/* Decimals are written with whole numbers of 128 bits, which is exact, and many times faster than the C library. */
static const uint64_t tens[20] = {1u, 10u, 100u, 1000u, 10000u, 100000u, 1000000u, 10000000u, 100000000u, 1000000000u,
    10000000000u, 100000000000u, 1000000000000u, 10000000000000u, 100000000000000u, 1000000000000000u, 10000000000000000u,
    100000000000000000u, 1000000000000000000u, 10000000000000000000u};

/* Shifts of 128 bits by 0 to 127, in halves. With << and >>, Clang can call a function of its own for them, which is
   not in the C library, so that programs would need Clang on Linux. */
static inline unsigned __int128 shift_up(unsigned __int128 x, int bits) {
    uint64_t low = (uint64_t)x, high = (uint64_t)(x >> 64);
    if (bits >= 64) high = low << (bits - 64), low = 0;
    else if (bits) high = high << bits | low >> (64 - bits), low <<= bits;
    return (unsigned __int128)high << 64 | low;
}

static inline unsigned __int128 shift_down(unsigned __int128 x, int bits) {
    uint64_t low = (uint64_t)x, high = (uint64_t)(x >> 64);
    if (bits >= 64) low = high >> (bits - 64), high = 0;
    else if (bits) low = low >> bits | high << (64 - bits), high >>= bits;
    return (unsigned __int128)high << 64 | low;
}

/* x is parts * 2^power, without its sign. false for infinity and nan */
static bool take_apart(double x, uint64_t *parts, int *power) {
    uint64_t bits;
    memcpy(&bits, &x, 8);
    int exponent = (int)(bits >> 52 & 2047);
    *parts = (bits & (((uint64_t)1 << 52) - 1)) | (uint64_t)(exponent > 0) << 52;
    *power = (exponent ? exponent : 1) - 1075;
    return exponent != 2047;
}

/* How many units of 0.1, 0.01 ... x has (without its sign), rounded to the nearest, and to an even one in the middle.
   false if there are too many for this. */
static bool count_units(double x, int64_t places, uint64_t *units) {
    uint64_t parts;
    int power;
    if (places < 0 || places > 19 || !take_apart(x, &parts, &power) || power > 10) return false;
    unsigned __int128 all = (unsigned __int128)parts * tens[places];
    if (power >= 0) {
        all = shift_up(all, power);
    } else if (power <= -128) {
        all = 0;
    } else {
        unsigned __int128 rest = all & (shift_up(1, -power) - 1), half = shift_up(1, -power - 1);
        all = shift_down(all, -power);
        all += rest > half || (rest == half && (all & 1));
    }
    *units = (uint64_t)all;
    return all >> 64 == 0;
}

static size_t write_digits(char *buffer, uint64_t number, int64_t least) {
    char digits[20];
    int64_t count = 0;
    for (; number || count < least; number /= 10) digits[count++] = (char)('0' + number % 10);
    for (int64_t i = 0; i < count; i++) buffer[i] = digits[count - 1 - i];
    return (size_t)count;
}

/* x with this many decimals, without an end mark. Gives back its length, or 0 if it has to be done another way. */
__attribute__((noinline)) static size_t write_fixed(char *buffer, double x, int64_t places) {
    uint64_t units;
    if (!count_units(x, places, &units)) return 0;
    char *end = buffer;
    if (__builtin_signbit(x)) *end++ = '-';
    end += write_digits(end, units / tens[places], 1);
    if (places) *end++ = '.';
    end += write_digits(end, units % tens[places], places);
    return (size_t)(end - buffer);
}

/* The fewest of 15, 16 or 17 digits that read back as x, which is from 0.0001 up to 10^15 */
static bool write_shortest(char *buffer, double x) {
    uint64_t parts, first;
    int power, more = 16; /* x * 10^more has 17 digits */
    double positive = x < 0 ? -x : x;
    if (!(positive >= 1e-4 && positive < 1e15)) return false;
    take_apart(x, &parts, &power);
    for (double least = 1; positive >= least * 10; least *= 10) more--;
    for (double most = 1; positive < most; most /= 10) more++;
    unsigned __int128 scale, all;
    while (true) {
        scale = more > 19 ? (unsigned __int128)tens[19] * tens[more - 19] : tens[more];
        all = parts * scale;
        first = (uint64_t)shift_down(all, -power);
        if (first >= tens[17]) more--;
        else if (first < tens[16]) more++;
        else break;
    }
    unsigned __int128 rest = all & (shift_up(1, -power) - 1);
    for (int digits = 15; digits <= 17; digits++) {
        uint64_t left_out = tens[17 - digits], number = first / left_out, over = first % left_out;
        bool up = left_out > 1 ? over > left_out / 2 || (over == left_out / 2 && (rest || (number & 1)))
                               : rest > shift_up(1, -power - 1) || (rest == shift_up(1, -power - 1) && (number & 1));
        number += up;
        uint64_t closest = number * left_out;
        unsigned __int128 distance = closest > first ? shift_up(closest - first, -power) - rest : shift_up(first - closest, -power) + rest;
        /* the numbers halfway to the next double, or a quarter below a power of two, still read back as x */
        unsigned __int128 twice = shift_up(distance, parts == (uint64_t)1 << 52 && closest <= first ? 2 : 1);
        if (twice > scale || (twice == scale && (parts & 1))) continue;
        int64_t before = 17 - more; /* digits before the point */
        if (number == tens[digits]) number /= 10, before++;
        int64_t count = digits;
        while (number % 10 == 0) number /= 10, count--;
        char *end = buffer, text[20];
        if (x < 0) *end++ = '-';
        write_digits(text, number, 1);
        if (before <= 0) {
            *end++ = '0', *end++ = '.';
            for (; before < 0; before++) *end++ = '0';
            for (int64_t i = 0; i < count; i++) *end++ = text[i];
        } else {
            for (int64_t i = 0; i < before || i < count; i++) {
                if (i == before) *end++ = '.';
                *end++ = i < count ? text[i] : '0';
            }
            if (count <= before) *end++ = '.', *end++ = '0';
        }
        *end = '\0';
        return true;
    }
    return false;
}

/* The shortest form that reads back as the same number. A number with a few decimals, such as 12.5 or 0.075, is that
   many whole tenths, hundredths ... exactly when dividing them gives the number back. */
__attribute__((noinline)) static void write_dec(char *buffer, size_t size, double x) {
    double positive = x < 0 ? -x : x, scale = 1;
    for (int decimals = 0; positive >= 0.001 && positive < 1e9 && decimals <= 6; decimals++, scale *= 10) {
        int64_t parts = (int64_t)(positive * scale + 0.5);
        if ((double)parts / scale != positive) continue;
        char *end = buffer;
        if (x < 0) *end++ = '-';
        end += write_int(end, parts / (int64_t)scale);
        *end++ = '.';
        int64_t rest = parts % (int64_t)scale;
        if (!decimals) *end++ = '0';
        for (int64_t place = (int64_t)scale / 10; place; place /= 10) *end++ = (char)('0' + rest / place % 10);
        *end = '\0';
        return;
    }
    if (write_shortest(buffer, x)) return;
    for (int digits = 15; digits <= 17; digits++) {
        write_text(buffer, size, "%.*g", digits, x);
        if (strtod(buffer, NULL) == x) break;
    }
    if (__builtin_isfinite(x) && !strpbrk(buffer, ".e")) strcat(buffer, ".0");
}

Text rt_int_text(int64_t x) {
    char buffer[32];
    return copy_part(buffer, write_int(buffer, x));
}

/* text += "{number}", without making a text of the number first */
void rt_grow_int(Text *variable, Text text, int64_t number, int64_t *length, int64_t *room) {
    int64_t used = *length;
    if (__builtin_expect(used < 0 || used + 20 > *room, false)) {
        rt_grow_text(variable, text, rt_int_text(number), length, room);
        return;
    }
    forget(text);
    char *end = (char *)text + used;
    size_t added = 1;
    if ((uint64_t)number < 10) end[0] = (char)('0' + number);
    else added = write_int(end, number);
    end[added] = '\0';
    *length = used + (int64_t)added;
}

Text rt_dec_text(double x) {
    char buffer[40];
    write_dec(buffer, sizeof buffer, x);
    return rt_copy(buffer);
}

/* format: %.2f, or %+.2f for a + in front of numbers that have no - */
Text rt_format(Text format, double x) {
    bool plus = format[1] == '+';
    Text digits = format + 2 + plus;
    int64_t places = digits[0] - '0';
    if (digits[1] != 'f') places = places * 10 + digits[1] - '0';
    char buffer[48];
    size_t length = write_fixed(buffer + 1, x, places);
    if (length) {
        plus &= buffer[1] != '-';
        buffer[0] = '+';
        return copy_part(buffer + !plus, length + plus);
    }
    int size = write_text(NULL, 0, format, x) + 1;
    char *result = rt_alloc(size, false);
    write_text(result, size, format, x);
    return result;
}

/* "{x:>5}": text made as wide as width, with spaces on the left (side 1), right (0) or both (2), or with zeros after
   the sign of a number (3). Letters are counted, not bytes, so that é takes one place. */
Text rt_pad(Text text, int64_t width, int64_t side) {
    int64_t letters = 0;
    for (Text c = text; *c; c++) letters += (*c & 0xC0) != 0x80;
    if (letters >= width) return text;
    int64_t space = width - letters, before = side == 1 || side == 3 ? space : side == 2 ? space / 2 : 0;
    size_t length = strlen(text);
    char *result = rt_alloc(length + (size_t)space + 1, false);
    memset(result, side == 3 ? '0' : ' ', (size_t)before);
    memcpy(result + before, text, length);
    if (side == 3 && (*text == '-' || *text == '+')) {
        result[before] = '0';
        result[0] = *text;
    }
    memset(result + before + length, ' ', (size_t)(space - before));
    result[length + (size_t)space] = '\0';
    return result;
}

/* One text from several pieces. kinds has a letter for each: t for text, i for int, f for float. */
Text rt_build(int64_t count, Text kinds, int64_t *pieces) {
    char small[512];
    size_t size = 1;
    for (int64_t i = 0; i < count; i++) size += kinds[i] == 't' ? short_length((Text)pieces[i]) : 40;
    char *result = size <= sizeof small ? small : rt_alloc(size, false), *end = result;
    for (int64_t i = 0; i < count; i++) {
        if (kinds[i] == 'i') {
            end += write_int(end, pieces[i]);
        } else if (kinds[i] == 'f') {
            double x;
            memcpy(&x, &pieces[i], 8);
            write_dec(end, 40, x);
            end += strlen(end);
        } else {
            end = put_short(end, (Text)pieces[i]);
        }
    }
    *end = '\0';
    return result == small ? copy_part(small, end - small) : result;
}

Text rt_repeat(Text text, int64_t times) {
    size_t length = strlen(text);
    if (times <= 0 || !length) return "";
    if ((uint64_t)times > (uint64_t)PTRDIFF_MAX / length) out_of_memory();
    char *result = rt_alloc(length * (size_t)times + 1, false);
    for (int64_t i = 0; i < times; i++) memcpy(result + i * length, text, length);
    result[length * (size_t)times] = '\0';
    return result;
}

/* The first 8 bytes of a text, and how many of them come before its end mark. That needs no branch that depends on the
   length, which is hard to guess for texts of a few letters. Memory is only there or not there in pages of 4096 bytes
   or more, so reading behind the end is safe inside a page. */
typedef struct Beginning {
    uint64_t bytes, length;
} Beginning;

static inline Beginning start_of(Text text) {
    Beginning start = {0, 8};
    if (__builtin_expect(((uintptr_t)text & 4095) > 4088, false)) {
        for (start.length = 0; start.length < 8 && text[start.length]; start.length++)
            start.bytes |= (uint64_t)(unsigned char)text[start.length] << start.length * 8;
        return start;
    }
    __asm__("" : "+r"(text)); /* keeps the compiler from reasoning about a text it knows, which can be shorter */
    memcpy(&start.bytes, text, 8);
    uint64_t ends = (start.bytes - 0x0101010101010101u) & ~start.bytes & 0x8080808080808080u;
    if (ends) start.length = (uint64_t)__builtin_ctzll(ends) / 8;
    return start;
}

/* Only the bytes before the end mark; the others are 0 */
static inline uint64_t bytes_of(Beginning start) {
    return start.length == 8 ? start.bytes : start.bytes & (((uint64_t)1 << start.length * 8) - 1);
}

/* Whether two texts are the same, without a branch for each letter */
static inline bool same_texts(Text a, Text b) {
    if (a == b) return true;
    while (true) {
        Beginning one = start_of(a), two = start_of(b);
        if (one.length != two.length || bytes_of(one) != bytes_of(two)) return false;
        if (one.length < 8) return true;
        a += 8, b += 8;
    }
}

/* Short texts are compared here, which is faster than calling strcmp. */
__attribute__((noinline)) static int compare_rest(Text a, Text b) {
    for (int i = 0; i < 16; i++) {
        int now = (unsigned char)a[i] - (unsigned char)b[i];
        if (now || !b[i]) return now;
    }
    return strcmp(a + 16, b + 16);
}

/* Most texts differ in their first two letters, and a letter in the source has no more: neither needs a call. */
static inline int compare_texts(Text a, Text b) {
    if (a == b) return 0;
    int first = (unsigned char)a[0] - (unsigned char)b[0];
    if (first || !b[0]) return first;
    int second = (unsigned char)a[1] - (unsigned char)b[1];
    if (second || !b[1]) return second;
    return compare_rest(a + 2, b + 2);
}

int64_t rt_compare(Text a, Text b) {
    return compare_texts(a, b);
}

/* Whether a text is this one from the source, which has size bytes with its end mark. The compiler of the program knows
   size, so for a short one only a few comparisons are left. No byte after the first difference is read. */
int64_t rt_is(Text a, Text b, int64_t size) {
    if (size > 9) return same_texts(a, b);
    for (int64_t i = 0; i < size; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

static inline bool is_single(Text text) {
    return (uintptr_t)text - (uintptr_t)rt_single < sizeof rt_single;
}

/* a == b. Letters are compared by where they are, without a branch that depends on which letter it is. */
int64_t rt_equal(Text a, Text b) {
    if (is_single(a) && is_single(b)) return a == b;
    return compare_texts(a, b) == 0;
}

/* Positions count characters, not bytes. A character after the first 128 takes 2 to 4 bytes. */
static bool continues(char c) {
    return ((unsigned char)c & 0xC0) == 0x80;
}

static Text skip(Text text, int64_t characters) {
    while (characters-- > 0 && *text) {
        text++;
        while (continues(*text)) text++;
    }
    return text;
}

/* How many letters start in these bytes */
static int64_t letters_in(Text text, size_t size) {
    int64_t length = 0;
    for (size_t i = 0; i < size; i++) length += !continues(text[i]);
    return length;
}

__attribute__((noinline)) static Known count_letters(Text text) {
    size_t size = strlen(text);
    int64_t length = letters_in(text, size);
    Known result = {text, length, length == (int64_t)size, NULL};
    if (length > 16) *known_for(text) = result;
    return result;
}

static inline Known about(Text text) {
    Known *place = known_for(text);
    return place->text == text ? *place : count_letters(text);
}

#define APART 64 /* letters */

/* Where letter i starts, in a text that about() knows and that has letters of several bytes. Going there from the start
   each time would take very long for a program that goes through a long text by position. */
static Text letter_place(Text text, int64_t i) {
    if (i < 2 * APART) return skip(text, i);
    Known *all = known_for(text);
    if (!all->places) {
        int64_t length = all->length, *places = rt_alloc((size_t)(length / APART + 1) * sizeof *places, false);
        Text at = text;
        for (int64_t j = 0; j <= length / APART; j++) {
            places[j] = at - text;
            at = skip(at, APART);
        }
        *all = (Known){text, length, false, places}; /* again, as new memory can mean a collection */
    }
    return skip(text + all->places[i / APART], i % APART);
}

/* A short text is not kept in known. Its length is the place of its end mark, unless a letter takes more bytes. */
int64_t rt_text_length(Text text) {
    Known *place = known_for(text);
    if (place->text == text) return place->length;
    Beginning start = start_of(text);
    if (__builtin_expect(!(bytes_of(start) & 0x8080808080808080u), true)) {
        if (start.length < 8) return (int64_t)start.length;
        Beginning next = start_of(text + 8);
        if (next.length < 8 && !(bytes_of(next) & 0x8080808080808080u)) return 8 + (int64_t)next.length;
    }
    return count_letters(text).length;
}

/* The letter that starts here */
static inline Text letter_at(Text text) {
    if ((unsigned char)*text < 128) return rt_single[(unsigned char)*text];
    return copy_part(text, skip(text, 1) - text);
}

RARE static void no_item(int64_t i, int64_t length, int line) {
    char message[96];
    write_text(message, sizeof message, "there is no item %" PRId64 "; there are %" PRId64, i, length);
    rt_fail(message, line);
}

/* A place that counts from the end is rare, unless it is written as -1. So it has a branch of its own: otherwise reading
   the item would always wait until the place is worked out. */
static inline int64_t position(int64_t i, int64_t length, int line) {
    if (__builtin_expect((uint64_t)i < (uint64_t)length, true)) return i;
    if (i >= 0 || i + length < 0) no_item(i, length, line);
    return i + length;
}

/* Ranges count from the end when negative, and stop at the ends. */
static int64_t limit(int64_t i, int64_t length) {
    if (i < 0) i += length;
    return i < 0 ? 0 : i > length ? length : i;
}

__attribute__((noinline)) static Text other_letter(Text text, int64_t i, int line) {
    if ((uint64_t)i < 16) { /* only what comes before the letter matters */
        int64_t before = 0;
        while (before <= i && (unsigned char)(text[before] - 1) < 127) before++;
        if (before > i) return rt_single[(unsigned char)text[i]];
    }
    Known all = about(text);
    i = position(i, all.length, line);
    return letter_at(all.plain ? text + i : letter_place(text, i));
}

/* Small enough to become part of the code that uses it, for what is nearly always the case */
Text rt_text_get(Text text, int64_t i, int line) {
    Known *all = known_for(text);
    if (__builtin_expect(all->text == text && all->plain && (uint64_t)i < (uint64_t)all->length, true)) return rt_single[(unsigned char)text[i]];
    return other_letter(text, i, line);
}

Text rt_text_slice(Text text, int64_t from, int64_t to) {
    Known all = about(text);
    from = limit(from, all.length);
    to = limit(to, all.length);
    if (to <= from) return "";
    if (all.plain) return to - from == 1 ? rt_single[(int)text[from]] : copy_part(text + from, (size_t)(to - from));
    Text start = letter_place(text, from), end = to - from < APART ? skip(start, to - from) : letter_place(text, to);
    return copy_part(start, (size_t)(end - start));
}

static inline char *find_text(Text text, Text part) {
    return part[0] && !part[1] ? strchr(text, part[0]) : strstr(text, part);
}

/* The next place of a part of size bytes, in a text that may have it many times. A single letter, such as a comma, is often
   only a few letters away, and then looking at those takes less time than calling strchr. */
static inline Text next_part(Text text, Text part, size_t size) {
    if (size > 1) return strstr(text, part);
    for (size_t i = 0; i < 8; i++, text++) {
        if (*text == *part) return text;
        if (!*text) return NULL;
    }
    return strchr(text, *part);
}

int64_t rt_text_has(Text text, Text part) {
    return find_text(text, part) != NULL;
}

/* Whether there is something in the text, and all of it is 0 to 9, letters (also é and 日) or spaces and new lines */
int64_t rt_is_digit(Text text) {
    if (!*text) return false;
    for (; *text; text++)
        if (*text < '0' || *text > '9') return false;
    return true;
}

int64_t rt_is_letter(Text text) {
    if (!*text) return false;
    for (; *text; text++)
        if (!((*text | 32) >= 'a' && (*text | 32) <= 'z') && !(*text & 0x80)) return false;
    return true;
}

int64_t rt_is_space(Text text) {
    if (!*text) return false;
    for (; *text; text++)
        if (*text != ' ' && !(*text >= '\t' && *text <= '\r')) return false;
    return true;
}

int64_t rt_starts_with(Text text, Text part) {
    return strncmp(text, part, strlen(part)) == 0;
}

int64_t rt_ends_with(Text text, Text part) {
    size_t length = strlen(text), end = strlen(part);
    return end <= length && strcmp(text + length - end, part) == 0;
}

/* The text up to the first place where a part is, or all of it */
Text rt_before(Text text, Text part) {
    Text found = find_text(text, part);
    return found ? copy_part(text, (size_t)(found - text)) : text;
}

/* The text after the first place where a part is, or an empty one */
Text rt_after(Text text, Text part) {
    Text found = find_text(text, part);
    return found ? rt_copy(found + strlen(part)) : "";
}

int64_t rt_find(Text text, Text part) {
    Text found = strstr(text, part);
    if (!found) return -1;
    if (about(text).plain) return found - text;
    return letters_in(text, (size_t)(found - text));
}

/* The first place from start onwards */
int64_t rt_find_from(Text text, Text part, int64_t start) {
    Known all = about(text);
    start = limit(start, all.length);
    Text from = all.plain ? text + start : letter_place(text, start), found = strstr(from, part);
    if (!found) return -1;
    if (all.plain) return found - text;
    return start + letters_in(from, (size_t)(found - from));
}

int64_t rt_text_count(Text text, Text part, int line) {
    size_t length = strlen(part);
    if (!length) rt_fail("count needs some text to look for", line);
    int64_t count = 0;
    while ((text = next_part(text, part, length))) count++, text += length;
    return count;
}

/* The letters from the last to the first */
Text rt_text_reverse(Text text) {
    size_t length = strlen(text);
    char *result = rt_alloc(length + 1, false), *end = result + length;
    *end = '\0';
    if (letters_in(text, length) == (int64_t)length) {
        for (size_t i = 0; i < length; i++) result[i] = text[length - 1 - i];
        return result;
    }
    while (*text) {
        Text next = skip(text, 1);
        end -= next - text;
        memcpy(end, text, (size_t)(next - text));
        text = next;
    }
    return result;
}

/* The number of the first letter in Unicode, such as 65 for A, and the letter with a number */
int64_t rt_code(Text text, int line) {
    unsigned char first = (unsigned char)*text;
    if (!first) rt_fail("an empty text has no first letter", line);
    if (first < 128) return first;
    int more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : 1;
    int64_t code = first & (0x3F >> more);
    while (more-- && continues(*++text)) code = code << 6 | (*text & 0x3F);
    return code;
}

Text rt_char(int64_t code, int line) {
    if (code < 1 || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) rt_fail("there is no letter with this number", line);
    if (code < 128) return rt_single[code];
    char letter[4];
    size_t length = code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    for (size_t i = length; --i; code >>= 6) letter[i] = (char)(0x80 | (code & 0x3F));
    letter[0] = (char)((0xF00 >> length & 0xF0) | code);
    return copy_part(letter, length);
}

Text rt_replace(Text text, Text old, Text new) {
    size_t old_length = strlen(old), new_length = strlen(new), count = 0;
    if (!old_length) return text;
    for (Text found = text; (found = next_part(found, old, old_length)); found += old_length) count++;
    if (!count) return text;
    char *result = rt_alloc(strlen(text) + count * new_length - count * old_length + 1, false), *end = result;
    for (Text found; (found = next_part(text, old, old_length)); text = found + old_length) {
        memcpy(end, text, found - text);
        end += found - text;
        memcpy(end, new, new_length);
        end += new_length;
    }
    strcpy(end, text);
    return result;
}

static bool is_space(char c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

Text rt_trim(Text text) {
    while (is_space(*text)) text++;
    size_t length = strlen(text);
    while (length && is_space(text[length - 1])) length--;
    return copy_part(text, length);
}

/* Letters after z: Latin ones with accents, Greek, Cyrillic and Armenian. These take two bytes, as a capital and as
   a small letter. Gives back the letter itself if it has no other form. */
static unsigned other_case(unsigned c, bool capital) {
    static const struct { uint16_t first, last, distance; } steps[] = { /* of the small letters */
        {0xE0, 0xF6, 32}, {0xF8, 0xFE, 32}, {0x3AD, 0x3AF, 37}, {0x3B1, 0x3C1, 32}, {0x3C3, 0x3CB, 32}, {0x3CC, 0x3CC, 64},
        {0x3CD, 0x3CE, 63}, {0x3AC, 0x3AC, 38}, {0x430, 0x44F, 32}, {0x450, 0x45F, 80}, {0x561, 0x586, 48}};
    static const struct { uint16_t first, last; } pairs[] = { /* capital, small, capital, small ... */
        {0x100, 0x12F}, {0x132, 0x137}, {0x139, 0x148}, {0x14A, 0x177}, {0x179, 0x17E}, {0x1A0, 0x1A5}, {0x1AF, 0x1B0}, {0x1CD, 0x1DC}, {0x1DE, 0x1EF},
        {0x1F8, 0x21F}, {0x222, 0x233}, {0x370, 0x373}, {0x3D8, 0x3EF}, {0x460, 0x481}, {0x48A, 0x4BF}, {0x4C1, 0x4CE},
        {0x4D0, 0x52F}};
    if (c == 0xFF && capital) return 0x178;
    if (c == 0x178 && !capital) return 0xFF;
    if (c == 0x3C2 && capital) return 0x3A3; /* the s at the end of a Greek word */
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        unsigned small = capital ? c : c + steps[i].distance;
        if (small >= steps[i].first && small <= steps[i].last) return capital ? c - steps[i].distance : small;
    }
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; i++) {
        if (c < pairs[i].first || c > pairs[i].last) continue;
        bool is_small = (c - pairs[i].first) % 2;
        return is_small == capital ? (capital ? c - 1 : c + 1) : c;
    }
    return c;
}

/* Changes the letter of several bytes that starts here. Gives back how many bytes after the first belong to it. */
static size_t change_letter(char *c, bool capital) {
    unsigned char x = (unsigned char)c[0], y = (unsigned char)c[1];
    if (x == 0xE1 && y >= 0xB8 && y <= 0xBB && c[2]) { /* mostly Vietnamese: capital, small, capital, small ... */
        unsigned letter = (y & 63u) << 6 | ((unsigned char)c[2] & 63u);
        if (letter < 0xE96 || letter >= 0xEA0) c[2] = (char)(capital ? c[2] & ~1 : c[2] | 1);
        return 2;
    }
    if ((x & 0xE0) != 0xC0 || (y & 0xC0) != 0x80) return 0;
    unsigned from = ((unsigned char)c[0] & 31u) << 6 | ((unsigned char)c[1] & 63u), to = other_case(from, capital);
    c[0] = (char)(0xC0 | to >> 6);
    c[1] = (char)(0x80 | (to & 63));
    return 1;
}

static Text change_case(Text text, char first, char last, int change) {
    size_t length = strlen(text);
    char *result = rt_alloc(length + 1, false), all = 0;
    for (size_t i = 0; i < length; i++) {
        char c = text[i];
        all |= c;
        result[i] = (char)(c >= first && c <= last ? c + change : c);
    }
    result[length] = '\0';
    if (all & 0x80) {
        for (char *c = result; *c; c++) c += change_letter(c, change < 0);
    }
    return result;
}

Text rt_lower(Text text) {
    return change_case(text, 'A', 'Z', 'a' - 'A');
}

Text rt_upper(Text text) {
    return change_case(text, 'a', 'z', 'A' - 'a');
}

/* Each word with a capital first letter: "hello wORLD" gives "Hello World", and "don't" gives "Don't". */
Text rt_title(Text text) {
    char *result = (char *)rt_copy(text);
    bool in_word = false;
    for (char *c = result; *c; c++) {
        unsigned char x = (unsigned char)*c;
        bool letter = (x >= 'a' && x <= 'z') || (x >= 'A' && x <= 'Z');
        if (letter && in_word && x <= 'Z') *c = (char)(x + 'a' - 'A');
        if (letter && !in_word && x >= 'a') *c = (char)(x - 'a' + 'A');
        c += change_letter(c, !in_word);
        in_word = letter || x >= 0x80 || (x >= '0' && x <= '9') || x == '\'';
    }
    return result;
}

int64_t rt_text_to_int(Text text, int line) {
    /* up to 18 digits always fit */
    Text digit = text + (*text == '-');
    int64_t value = 0, count = 0;
    for (; count < 18 && *digit >= '0' && *digit <= '9'; count++) value = value * 10 + (*digit++ - '0');
    if (count && !*digit) return *text == '-' ? -value : value;
    char *end;
    errno = 0;
    long long number = strtoll(text, &end, 10);
    if (end == text || errno || end[strspn(end, " \t")]) {
        rt_fail(rt_join(rt_join("\"", text), "\" is not a whole number"), line);
    }
    return number;
}

double rt_text_to_dec(Text text, int line) {
    /* A number of up to 15 digits and a power of ten up to 22 both fit a double exactly, so dividing them gives the
       nearest double, just as strtod does. */
    static const double powers[] = {1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
    Text digit = text + (*text == '-');
    int64_t value = 0, count = 0, decimals = -1;
    for (; count < 15; digit++) {
        if (*digit >= '0' && *digit <= '9') value = value * 10 + (*digit - '0'), count++, decimals += decimals >= 0;
        else if (*digit == '.' && decimals < 0) decimals = 0;
        else break;
    }
    if (count && !*digit) {
        double number = (double)value / powers[decimals < 0 ? 0 : decimals];
        return *text == '-' ? -number : number;
    }
    char *end;
    double number = strtod(text, &end);
    if (end == text || end[strspn(end, " \t")]) rt_fail(rt_join(rt_join("\"", text), "\" is not a number"), line);
    return number;
}

int64_t rt_dec_to_int(double x, int line) {
    if (!(x > -9223372036854775808.0 && x < 9223372036854775808.0)) rt_fail("the number is too large", line);
    return (int64_t)x;
}

/* Lists. The items are kept as small as they allow: whole numbers take 4 bytes until one does not fit, and bytes, true
   and false take 1. So do the characters of a text without accents. Other items take 8 bytes: a decimal, or the address
   of something larger. The numbers in the list itself have a type that the items never have, which tells Clang that
   changing an item leaves them as they are. */
#ifdef __linux__
typedef unsigned long long Count;
#else
typedef unsigned long Count;
#endif
enum { DECIMALS, REFERENCES, NUMBERS, BYTES, LETTERS }; /* the first four are also in kurz.kurz, as list_kind */
#define WIDE_NUMBERS DECIMALS

typedef struct List {
    void *items;
    Count length, capacity, kind;
} List;

#define LONGEST ((int64_t)(sizeof(Count) == 4 ? UINT32_MAX : INT64_MAX / 16))

enum { WHOLE_ITEMS, DECIMAL_ITEMS, TEXT_ITEMS };

static double as_decimal(int64_t item) {
    double x;
    memcpy(&x, &item, 8);
    return x;
}

typedef int64_t Compare(int64_t a, int64_t b);

/* Tuples of two or three whole numbers. When the numbers are not too large, all of them are in the value itself: the
   first at the top, and 1 in the last bit, which no address has. Each is moved up so that it is never below 0, so that
   comparing two such values compares the tuples, and so that few of them look like an address in the heap. */
#define SPREAD(bits) ((int64_t)1 << ((bits) - 1))

static inline bool in_bits(int64_t a, int bits) {
    return (uint64_t)a + (uint64_t)SPREAD(bits) < (uint64_t)1 << bits;
}

static inline bool is_packed(int64_t tuple) {
    return tuple & 1;
}

static void *boxed(int64_t a, int64_t b, int64_t c, int64_t count) {
    int64_t *tuple = rt_new((size_t)count, false);
    tuple[0] = a, tuple[1] = b;
    if (count > 2) tuple[2] = c;
    return __builtin_assume_aligned(tuple, 8);
}

void *rt_pair(int64_t a, int64_t b) {
    if (__builtin_expect(in_bits(a, 32) && in_bits(b, 31), true)) {
        return (void *)((uint64_t)(a + SPREAD(32)) << 32 | (uint64_t)(b + SPREAD(31)) << 1 | 1);
    }
    return boxed(a, b, 0, 2);
}

void *rt_triple(int64_t a, int64_t b, int64_t c) {
    if (__builtin_expect(in_bits(a, 31) && in_bits(b, 16) && in_bits(c, 16), true)) {
        return (void *)((uint64_t)(a + SPREAD(31)) << 33 | (uint64_t)(b + SPREAD(16)) << 17 | (uint64_t)(c + SPREAD(16)) << 1 | 1);
    }
    return boxed(a, b, c, 3);
}

int64_t rt_of_pair(int64_t *tuple, int64_t place) {
    uint64_t value = (uint64_t)tuple;
    if (__builtin_expect(is_packed((int64_t)value), true)) return place ? (int64_t)((uint32_t)value >> 1) - SPREAD(31) : (int64_t)(value >> 32) - SPREAD(32);
    return tuple[place];
}

int64_t rt_of_triple(int64_t *tuple, int64_t place) {
    uint64_t value = (uint64_t)tuple;
    if (__builtin_expect(is_packed((int64_t)value), true)) {
        return place == 0 ? (int64_t)(value >> 33) - SPREAD(31) : (int64_t)(value >> (place == 1 ? 17 : 1) & 0xFFFF) - SPREAD(16);
    }
    return tuple[place];
}

__attribute__((noinline)) static int64_t order_boxed(int64_t a, int64_t b, int64_t count) {
    for (int64_t j = 0; j < count; j++) {
        int64_t one = count == 2 ? rt_of_pair((int64_t *)a, j) : rt_of_triple((int64_t *)a, j);
        int64_t two = count == 2 ? rt_of_pair((int64_t *)b, j) : rt_of_triple((int64_t *)b, j);
        if (one != two) return one < two ? -1 : 1;
    }
    return 0;
}

int64_t rt_order_packed(int64_t a, int64_t b, int64_t count) {
    if (__builtin_expect(a & b & 1, true)) return ((uint64_t)a > (uint64_t)b) - ((uint64_t)a < (uint64_t)b);
    return order_boxed(a, b, count);
}

/* The values of a tuple, which are in room if they were packed */
static int64_t *unpack(int64_t tuple, int64_t count, int64_t *room) {
    if (!is_packed(tuple)) return (int64_t *)tuple;
    for (int64_t j = 0; j < count; j++) room[j] = count == 2 ? rt_of_pair((int64_t *)tuple, j) : rt_of_triple((int64_t *)tuple, j);
    return room;
}

/* For tuples, the kind is the address of the function that compares them. */
static int compare_items(int64_t a, int64_t b, int64_t kind) {
    if (kind > TEXT_ITEMS) return (int)((Compare *)kind)(a, b);
    if (kind == TEXT_ITEMS) return compare_texts((Text)a, (Text)b);
    if (kind == DECIMAL_ITEMS) return (as_decimal(a) > as_decimal(b)) - (as_decimal(a) < as_decimal(b));
    return (a > b) - (a < b);
}

/* The same for the functions that the compiler writes: below 0 if a comes first */
int64_t rt_order(int64_t a, int64_t b, int64_t kind) {
    return compare_items(a, b, kind);
}

static inline size_t width_of(Count kind) {
    return kind <= REFERENCES ? 8 : kind == NUMBERS ? 4 : 1;
}

/* Items of any kind that takes 8 bytes. Clang knows that a whole number and a decimal are never in the same place, so
   code for both needs this type. The functions for one type of item use their own, which lets LLVM keep what it knows
   about a list of lists while a decimal in it changes. */
typedef int64_t __attribute__((may_alias)) Any;

static inline Any *slots(List *list) {
    return list->items;
}

static inline int64_t *addresses(List *list) {
    return list->items;
}

/* An item, whatever kind of list it is */
static inline int64_t item_at(List *list, int64_t i) {
    if (list->kind <= REFERENCES) return slots(list)[i];
    if (list->kind == NUMBERS) return ((int *)list->items)[i];
    unsigned char byte = ((unsigned char *)list->items)[i];
    return list->kind == BYTES ? byte : (int64_t)rt_single[byte];
}

static inline void put_at(List *list, int64_t i, int64_t item) {
    if (list->kind <= REFERENCES) slots(list)[i] = item;
    else if (list->kind == NUMBERS) ((int *)list->items)[i] = (int)item;
    else ((unsigned char *)list->items)[i] = list->kind == BYTES ? (unsigned char)item : (unsigned char)*(Text)item;
}

static inline bool fits(Count kind, int64_t item) {
    if (kind <= REFERENCES) return true;
    if (kind == NUMBERS) return item == (int)item;
    if (kind == BYTES) return (uint64_t)item < 256;
    Text letter = (Text)item;
    return *letter > 0 && !letter[1];
}

List *rt_list(int64_t capacity, int64_t kind) {
    if (capacity > LONGEST) out_of_memory();
    size_t size = (size_t)capacity * width_of((Count)kind);
    bool together = capacity > 0 && size <= 64; /* a few items are kept right behind the list itself */
    List *list = together ? rt_alloc(sizeof(List) + size, true) : rt_new(sizeof(List) / 8, true);
    list->kind = (Count)kind;
    if (together) list->items = list + 1;
    else if (capacity) list->items = rt_alloc(size, kind == REFERENCES);
    list->capacity = (Count)capacity;
    return list;
}

int64_t rt_length(List *list) {
    return (int64_t)list->length;
}

/* Gives the list other room for its items, and maybe another kind. The old room is free at once. */
static void move_items(List *list, int64_t capacity, Count kind) {
    if (capacity > LONGEST) out_of_memory();
    void *old = list->items;
    size_t size = (size_t)capacity * width_of(kind);
    int64_t length = rt_length(list);
    bool alone = old && old != (void *)(list + 1);
    if (kind == list->kind) {
        size_t used = (size_t)length * width_of(kind);
        list->items = alone ? enlarge(old, used, size, kind == REFERENCES) : rt_alloc(size, kind == REFERENCES);
        if (!alone && used) copy_short(list->items, old, used);
    } else {
        List from = *list;
        list->items = rt_alloc(size, kind == REFERENCES);
        list->kind = kind;
        for (int64_t i = 0; i < length; i++) put_at(list, i, item_at(&from, i));
    }
    list->capacity = (Count)capacity;
    if (alone && list->items != old) give_back(old);
}

__attribute__((noinline)) static void grow(List *list) {
    int64_t capacity = (int64_t)list->capacity;
    move_items(list, capacity < 4 ? 4 : capacity < 65536 ? capacity * 2 : capacity + capacity / 2, list->kind);
}

/* Makes the items wide enough for this one. */
__attribute__((noinline)) static void widen(List *list, int64_t item) {
    Count kind = list->kind == LETTERS ? REFERENCES : item == (int)item ? NUMBERS : WIDE_NUMBERS;
    move_items(list, list->capacity ? (int64_t)list->capacity : 4, kind);
}

/* For a function in C: gives every item of a list the size that C knows. They stay that way, so this is done once. */
void rt_items_for_c(List *list, int64_t kind, int line) {
    if (list->kind == (Count)kind) return;
    int64_t length = rt_length(list);
    for (int64_t i = 0; kind == BYTES && i < length; i++) {
        int64_t item = item_at(list, i);
        if (!fits(BYTES, item)) rt_fail(rt_join("a list of bytes for C needs numbers from 0 to 255, not ", rt_int_text(item)), line);
    }
    move_items(list, length < 4 ? 4 : length, (Count)kind);
}

/* The items themselves, just before the call */
void *rt_items_of(List *list, int64_t kind, int line) {
    if (list->kind != (Count)kind) rt_fail("the same list cannot be both [byte] and [int] in one call to C", line);
    return list->items;
}

/* An empty list can be made before the type of its items is known. */
static inline void settle(List *list, Count kind) {
    if (list->kind == REFERENCES && !list->length) {
        if (list->items != (void *)(list + 1)) give_back(list->items);
        list->items = NULL;
        list->capacity = 0;
        list->kind = kind;
    }
}

static inline void append(List *list, int64_t item) {
    if (!fits(list->kind, item)) widen(list, item);
    if (list->length == list->capacity) grow(list);
    put_at(list, rt_length(list), item);
    list->length++;
}

/* Changes an item that the kind of the list may not fit. */
__attribute__((noinline)) static void put_other(List *list, int64_t i, int64_t item) {
    if (!fits(list->kind, item)) widen(list, item);
    put_at(list, i, item);
}

__attribute__((noinline)) static void add_other(List *list, int64_t item, Count kind) {
    settle(list, kind);
    append(list, item);
}

/* The compiler knows the type of the items, so each type has its own way in: _int, _bool and _text, and the plain ones
   for decimals and everything that is an address but not a text. Everything is read before the check, so that LLVM can
   move it out of a loop that does not change the list. */
int64_t rt_item(List *list, int64_t i) {
    return addresses(list)[i];
}

int64_t rt_item_decimal(List *list, int64_t i) {
    int64_t item;
    memcpy(&item, &(double){((double *)list->items)[i]}, 8);
    return item;
}

int64_t rt_item_int(List *list, int64_t i) {
    if (__builtin_expect(list->kind == NUMBERS, true)) return ((int *)list->items)[i];
    return list->kind == BYTES ? ((unsigned char *)list->items)[i] : addresses(list)[i];
}

int64_t rt_item_bool(List *list, int64_t i) {
    return ((unsigned char *)list->items)[i];
}

int64_t rt_item_text(List *list, int64_t i) {
    if (list->kind == LETTERS) return (int64_t)rt_single[((unsigned char *)list->items)[i]];
    return addresses(list)[i];
}

int64_t rt_get(List *list, int64_t i, int line) {
    return rt_item(list, position(i, rt_length(list), line));
}

int64_t rt_get_decimal(List *list, int64_t i, int line) {
    return rt_item_decimal(list, position(i, rt_length(list), line));
}

int64_t rt_get_int(List *list, int64_t i, int line) {
    return rt_item_int(list, position(i, rt_length(list), line));
}

int64_t rt_get_bool(List *list, int64_t i, int line) {
    return rt_item_bool(list, position(i, rt_length(list), line));
}

int64_t rt_get_text(List *list, int64_t i, int line) {
    return rt_item_text(list, position(i, rt_length(list), line));
}

void rt_set(List *list, int64_t i, int64_t item, int line) {
    addresses(list)[position(i, rt_length(list), line)] = item;
}

void rt_set_decimal(List *list, int64_t i, int64_t item, int line) {
    ((double *)list->items)[position(i, rt_length(list), line)] = as_decimal(item);
}

void rt_set_int(List *list, int64_t i, int64_t item, int line) {
    i = position(i, rt_length(list), line);
    if (__builtin_expect(list->kind == NUMBERS && item == (int)item, true)) {
        ((int *)list->items)[i] = (int)item;
    } else if (list->kind == WIDE_NUMBERS) {
        addresses(list)[i] = item;
    } else {
        put_other(list, i, item);
    }
}

void rt_set_bool(List *list, int64_t i, int64_t item, int line) {
    ((unsigned char *)list->items)[position(i, rt_length(list), line)] = (unsigned char)item;
}

void rt_set_text(List *list, int64_t i, int64_t item, int line) {
    i = position(i, rt_length(list), line);
    if (!fits(list->kind, item)) widen(list, item);
    put_at(list, i, item);
}

/* For loops that checked their lists before they started; see quicken in kurz.kurz */
void *rt_items(List *list) {
    return list->items;
}

int64_t rt_kind(List *list) {
    return (int64_t)list->kind;
}

void rt_drop(List *list, int64_t i, int64_t item) {
    addresses(list)[i] = item;
}

void rt_drop_decimal(List *list, int64_t i, int64_t item) {
    ((double *)list->items)[i] = as_decimal(item);
}

void rt_drop_bool(List *list, int64_t i, int64_t item) {
    ((unsigned char *)list->items)[i] = (unsigned char)item;
}

void rt_drop_int(List *list, int64_t i, int64_t item) {
    if (__builtin_expect(list->kind == NUMBERS && item == (int)item, true)) ((int *)list->items)[i] = (int)item;
    else if (list->kind == WIDE_NUMBERS) addresses(list)[i] = item;
    else put_other(list, i, item);
}

void rt_drop_text(List *list, int64_t i, int64_t item) {
    if (!fits(list->kind, item)) widen(list, item);
    put_at(list, i, item);
}

/* The same for a place that is never below 0 */
static inline int64_t inside(List *list, int64_t i, int line) {
    if ((uint64_t)i >= list->length) no_item(i, rt_length(list), line);
    return i;
}

int64_t rt_at(List *list, int64_t i, int line) {
    return rt_item(list, inside(list, i, line));
}

int64_t rt_at_decimal(List *list, int64_t i, int line) {
    return rt_item_decimal(list, inside(list, i, line));
}

int64_t rt_at_int(List *list, int64_t i, int line) {
    return rt_item_int(list, inside(list, i, line));
}

int64_t rt_at_bool(List *list, int64_t i, int line) {
    return rt_item_bool(list, inside(list, i, line));
}

int64_t rt_at_text(List *list, int64_t i, int line) {
    return rt_item_text(list, inside(list, i, line));
}

void rt_put(List *list, int64_t i, int64_t item, int line) {
    addresses(list)[inside(list, i, line)] = item;
}

void rt_put_decimal(List *list, int64_t i, int64_t item, int line) {
    ((double *)list->items)[inside(list, i, line)] = as_decimal(item);
}

void rt_put_int(List *list, int64_t i, int64_t item, int line) {
    rt_set_int(list, inside(list, i, line), item, line);
}

void rt_put_bool(List *list, int64_t i, int64_t item, int line) {
    ((unsigned char *)list->items)[inside(list, i, line)] = (unsigned char)item;
}

void rt_put_text(List *list, int64_t i, int64_t item, int line) {
    rt_set_text(list, inside(list, i, line), item, line);
}

void rt_list_add(List *list, int64_t item) {
    if (list->length == list->capacity) grow(list);
    addresses(list)[list->length++] = item;
}

void rt_list_add_int(List *list, int64_t item) {
    if (__builtin_expect(list->kind == NUMBERS && item == (int)item && list->length < list->capacity, true)) {
        ((int *)list->items)[list->length++] = (int)item;
    } else if (list->kind == WIDE_NUMBERS && list->length < list->capacity) {
        addresses(list)[list->length++] = item;
    } else {
        add_other(list, item, NUMBERS);
    }
}

void rt_list_add_bool(List *list, int64_t item) {
    settle(list, BYTES);
    if (list->length == list->capacity) grow(list);
    ((unsigned char *)list->items)[list->length++] = (unsigned char)item;
}

void rt_list_add_decimal(List *list, int64_t item) {
    settle(list, DECIMALS);
    if (list->length == list->capacity) grow(list);
    ((double *)list->items)[list->length++] = as_decimal(item);
}

void rt_list_add_text(List *list, int64_t item) {
    if (list->kind == LETTERS) append(list, item);
    else rt_list_add(list, item);
}

void rt_list_add_all(List *list, List *other) {
    int64_t length = rt_length(list), count = rt_length(other);
    if (!count) return;
    settle(list, other->kind);
    if (list->kind == other->kind) {
        if (length + count > (int64_t)list->capacity) {
            int64_t twice = (int64_t)list->capacity * 2;
            move_items(list, length + count > twice ? length + count : twice, list->kind);
        }
        size_t width = width_of(list->kind);
        memcpy((char *)list->items + (size_t)length * width, other->items, (size_t)count * width);
        list->length += (Count)count;
        return;
    }
    for (int64_t i = 0; i < count; i++) append(list, item_at(other, i));
}

void rt_list_insert(List *list, int64_t i, int64_t item, int64_t kind) {
    settle(list, (Count)kind);
    i = limit(i, rt_length(list));
    append(list, item);
    size_t width = width_of(list->kind);
    char *place = (char *)list->items + (size_t)i * width;
    memmove(place + width, place, (size_t)(rt_length(list) - 1 - i) * width);
    put_at(list, i, item);
}

int64_t rt_list_remove_at(List *list, int64_t i, int line) {
    i = position(i, rt_length(list), line);
    int64_t item = item_at(list, i);
    list->length--;
    size_t width = width_of(list->kind);
    char *place = (char *)list->items + (size_t)i * width;
    memmove(place, place + width, (size_t)(rt_length(list) - i) * width);
    if (list->kind == REFERENCES) slots(list)[list->length] = 0;
    return item;
}

/* items.remove_last() */
static inline int64_t last_place(List *list, int line) {
    if (!list->length) no_item(-1, 0, line);
    return --list->length;
}

int64_t rt_remove_last(List *list, int line) {
    int64_t i = last_place(list, line), item = slots(list)[i];
    slots(list)[i] = 0; /* so that the list does not keep it in memory */
    return item;
}

int64_t rt_remove_last_int(List *list, int line) {
    return rt_item_int(list, last_place(list, line));
}

int64_t rt_remove_last_bool(List *list, int line) {
    return rt_item_bool(list, last_place(list, line));
}

int64_t rt_remove_last_text(List *list, int line) {
    int64_t i = last_place(list, line), item = rt_item_text(list, i);
    if (list->kind == REFERENCES) slots(list)[i] = 0;
    return item;
}

List *rt_list_slice(List *list, int64_t from, int64_t to) {
    from = limit(from, rt_length(list));
    to = limit(to, rt_length(list));
    int64_t length = to > from ? to - from : 0;
    List *result = rt_list(length, (int64_t)list->kind);
    size_t width = width_of(list->kind);
    if (length) copy_short(result->items, (char *)list->items + (size_t)from * width, (size_t)length * width);
    result->length = (Count)length;
    return result;
}

int64_t rt_list_find(List *list, int64_t item, int64_t kind) {
    int64_t length = rt_length(list);
    for (int64_t i = 0; i < length; i++) {
        if (compare_items(item_at(list, i), item, kind) == 0) return i;
    }
    return -1;
}

/* A sorted copy of the list, in the order of the keys. Equal items keep their order. With BACKWARDS added to the
   kind, the largest comes first. */
#define BACKWARDS ((int64_t)1 << 62)

typedef struct Sorted {
    int64_t key, item;
} Sorted;

/* Short parts are sorted by inserting, and then merged. b is as long as a, and the answer is in one of the two. Written
   out for each kind, with the comparison decided by Clang. */
#define MERGE_SORT(name, Item, KEY)                                                                                      \
    __attribute__((always_inline)) static inline Item *name(Item *a, Item *b, int64_t length, int64_t kind, int sign) {  \
        for (int64_t start = 0; start < length; start += 8) {                                                            \
            int64_t end = start + 8 < length ? start + 8 : length;                                                       \
            for (int64_t i = start + 1; i < end; i++) {                                                                  \
                Item now = a[i];                                                                                         \
                int64_t j = i;                                                                                           \
                for (; j > start && sign * compare_items(KEY(a[j - 1]), KEY(now), kind) > 0; j--) a[j] = a[j - 1];       \
                a[j] = now;                                                                                              \
            }                                                                                                            \
        }                                                                                                                \
        for (int64_t width = 8; width < length; width *= 2) {                                                            \
            for (int64_t start = 0; start < length; start += 2 * width) {                                                \
                int64_t middle = start + width < length ? start + width : length;                                        \
                int64_t end = middle + width < length ? middle + width : length;                                         \
                int64_t i = start, j = middle, to = start;                                                               \
                while (i < middle && j < end)                                                                            \
                    b[to++] = sign * compare_items(KEY(a[i]), KEY(a[j]), kind) <= 0 ? a[i++] : a[j++];                   \
                while (i < middle) b[to++] = a[i++];                                                                     \
                while (j < end) b[to++] = a[j++];                                                                        \
            }                                                                                                            \
            Item *swap = a;                                                                                              \
            a = b, b = swap;                                                                                             \
        }                                                                                                                \
        return a;                                                                                                        \
    }
#define ITSELF(item) (item)
#define KEY_OF(item) (item).key
MERGE_SORT(merge_sort, Sorted, KEY_OF)
MERGE_SORT(merge_items, int64_t, ITSELF)

static void *room_for(int64_t count, size_t size) {
    void *room = malloc((size_t)count * size);
    if (!room) out_of_memory();
    return room;
}

/* Bytes and letters: only how many there are of each matters. */
static void sort_bytes(unsigned char *items, int64_t length) {
    int64_t counts[256] = {0};
    for (int64_t i = 0; i < length; i++) counts[items[i]]++;
    for (int byte = 0; byte < 256; items += counts[byte++]) memset(items, byte, (size_t)counts[byte]);
}

/* Many numbers: put in order of their last 8 bits, then of the 8 before those, and so on. No two are ever compared. */
static void sort_numbers(int *items, int64_t length) {
    int64_t counts[4][256] = {0};
    for (int64_t i = 0; i < length; i++) {
        uint32_t x = (uint32_t)items[i] ^ 1u << 31; /* so that numbers below 0 come first */
        for (int part = 0; part < 4; part++) counts[part][x >> part * 8 & 255]++;
    }
    int *from = items, *to = room_for(length, sizeof *items), *room = to;
    for (int part = 0; part < 4; part++) {
        if (counts[part][((uint32_t)items[0] ^ 1u << 31) >> part * 8 & 255] == length) continue; /* all the same here */
        int64_t place = 0;
        for (int i = 0; i < 256; i++) {
            int64_t count = counts[part][i];
            counts[part][i] = place;
            place += count;
        }
        for (int64_t i = 0; i < length; i++) to[counts[part][((uint32_t)from[i] ^ 1u << 31) >> part * 8 & 255]++] = from[i];
        int *swap = from;
        from = to, to = swap;
    }
    if (from != items) memcpy(items, from, (size_t)length * sizeof *items);
    free(room);
}

static void turn_around(List *list) {
    for (int64_t i = 0, j = rt_length(list) - 1; i < j; i++, j--) {
        int64_t item = item_at(list, i);
        put_at(list, i, item_at(list, j));
        put_at(list, j, item);
    }
}

static bool in_order(Sorted *items, int64_t length, int64_t kind, int sign) {
    for (int64_t i = 1; i < length; i++)
        if (sign * compare_items(items[i - 1].key, items[i].key, kind) > 0) return false;
    return true;
}

/* Whole-number keys: into 256 groups by the last byte, then by the one before it, and so on, which keeps equal ones in
   their order. b has room for as many items; the answer is in one of the two. NULL if the keys are too far apart. */
static Sorted *sort_by_bytes(Sorted *a, Sorted *b, int64_t length, int sign) {
    int64_t least = a[0].key, most = a[0].key;
    for (int64_t i = 1; i < length; i++) {
        if (a[i].key < least) least = a[i].key;
        if (a[i].key > most) most = a[i].key;
    }
    uint64_t range = (uint64_t)most - (uint64_t)least;
    if (range >> 32) return NULL;
    for (int shift = 0; shift < 32 && range >> shift; shift += 8) {
        uint32_t places[256] = {0}, next = 0;
#define PART(item) ((uint8_t)((sign > 0 ? (uint64_t)(item).key - (uint64_t)least : (uint64_t)most - (uint64_t)(item).key) >> shift))
        for (int64_t i = 0; i < length; i++) places[PART(a[i])]++;
        for (int i = 0; i < 256; i++) {
            uint32_t count = places[i];
            places[i] = next;
            next += count;
        }
        for (int64_t i = 0; i < length; i++) b[places[PART(a[i])]++] = a[i];
#undef PART
        Sorted *swap = a;
        a = b, b = swap;
    }
    return a;
}

/* Sorting a few items is common, for example the cards of a hand. Putting each one in its place among those before it
   needs no memory from the system, which would take longer than sorting them. */
#define FEW_SORTED 16
static inline __attribute__((always_inline)) void sort_few(List *result, List *keys, int64_t length, int64_t kind, int sign) {
    Sorted room[FEW_SORTED];
    for (int64_t i = 0; i < length; i++) {
        Sorted now = {item_at(keys, i), item_at(result, i)};
        int64_t j = i;
        for (; j > 0 && sign * compare_items(room[j - 1].key, now.key, kind) > 0; j--) room[j] = room[j - 1];
        room[j] = now;
    }
    for (int64_t i = 0; i < length; i++) put_at(result, i, room[i].item);
}

/* Sorting texts. Often all of them start the same, such as "customer 1" and "customer 2". The 8 bytes after that decide
   nearly every comparison, so they are kept beside each other here, as a number whose order is that of the texts. */
typedef struct Word {
    uint64_t start;
    int64_t place; /* in the list */
} Word;

static inline uint64_t number_of(Text text) {
    return __builtin_bswap64(bytes_of(start_of(text)));
}

/* The order of two texts whose next 8 bytes are a.start and b.start. A 0 in them is the end of both. */
static inline bool comes_after(Word a, Word b, List *keys, size_t common, int sign) {
    if (__builtin_expect(a.start != b.start, true)) return sign > 0 ? a.start > b.start : a.start < b.start;
    if (!(a.start & 255)) return false;
    return sign * compare_texts((Text)item_at(keys, a.place) + common + 8, (Text)item_at(keys, b.place) + common + 8) > 0;
}

static inline __attribute__((always_inline)) void sort_texts_by(List *result, List *list, List *keys, int64_t length, int sign) {
    Text first = (Text)item_at(keys, 0);
    size_t common = strlen(first);
    bool sorted = true;
    for (int64_t i = 1; i < length; i++) {
        Text text = (Text)item_at(keys, i);
        size_t same = 0;
        while (same < common && text[same] == first[same]) same++;
        common = same;
        if (sorted && sign * compare_texts((Text)item_at(keys, i - 1), text) > 0) sorted = false;
        if (!sorted && !common) break;
    }
    if (sorted) return; /* result is a copy of the list */
    Word *room = room_for(length, 2 * sizeof *room), *a = room, *b = room + length;
    for (int64_t i = 0; i < length; i++) a[i] = (Word){number_of((Text)item_at(keys, i) + common), i};
    for (int64_t start = 0; start < length; start += 8) {
        int64_t end = start + 8 < length ? start + 8 : length;
        for (int64_t i = start + 1; i < end; i++) {
            Word now = a[i];
            int64_t j = i;
            for (; j > start && comes_after(a[j - 1], now, keys, common, sign); j--) a[j] = a[j - 1];
            a[j] = now;
        }
    }
    for (int64_t width = 8; width < length; width *= 2) {
        for (int64_t start = 0; start < length; start += 2 * width) {
            int64_t middle = start + width < length ? start + width : length, end = middle + width < length ? middle + width : length;
            int64_t i = start, j = middle, to = start;
            while (i < middle && j < end) { /* no branch on which comes first, as that cannot be guessed */
                bool second = comes_after(a[i], a[j], keys, common, sign);
                b[to++] = second ? a[j] : a[i];
                j += second, i += !second;
            }
            while (i < middle) b[to++] = a[i++];
            while (j < end) b[to++] = a[j++];
        }
        Word *swap = a;
        a = b, b = swap;
    }
    for (int64_t i = 0; i < length; i++) put_at(result, i, item_at(list, a[i].place));
    free(room);
}

/* Up and down are apart, so that neither asks which it is at each comparison. */
static __attribute__((noinline)) void sort_texts(List *result, List *list, List *keys, int64_t length, int sign) {
    if (sign > 0) sort_texts_by(result, list, keys, length, 1);
    else sort_texts_by(result, list, keys, length, -1);
}

/* keys can be the list itself, which needs less memory. */
List *rt_list_sort(List *list, List *keys, int64_t kind) {
    int64_t length = rt_length(list);
    bool backwards = kind & BACKWARDS;
    int sign = backwards ? -1 : 1;
    kind &= ~BACKWARDS;
    List *result = rt_list_slice(list, 0, length);
    if (length < 2) return result;
    if (length <= FEW_SORTED) {
        if (kind == WHOLE_ITEMS) sort_few(result, keys, length, WHOLE_ITEMS, sign);
        else sort_few(result, keys, length, kind, sign);
        return result;
    }
    if (list == keys && (list->kind > NUMBERS || (list->kind == NUMBERS && length > 256))) {
        if (list->kind == NUMBERS) sort_numbers(result->items, length);
        else sort_bytes(result->items, length);
        if (backwards) turn_around(result);
        return result;
    }
    if (kind == TEXT_ITEMS) {
        sort_texts(result, list, keys, length, sign);
        return result;
    }
    if (list == keys && list->kind != NUMBERS) {
        int64_t *items = addresses(result), *room = room_for(length, sizeof *room);
        int64_t *sorted = kind == DECIMAL_ITEMS ? merge_items(items, room, length, DECIMAL_ITEMS, sign)
                        : kind > TEXT_ITEMS ? merge_items(items, room, length, kind, sign)
                                                : merge_items(items, room, length, WHOLE_ITEMS, sign);
        if (sorted != items) memcpy(items, sorted, (size_t)length * sizeof *items);
        free(room);
        return result;
    }
    Sorted *room = room_for(length, 2 * sizeof *room); /* the lists still refer to everything that is in it */
    for (int64_t i = 0; i < length; i++) room[i] = (Sorted){item_at(keys, i), item_at(list, i)};
    Sorted *sorted = NULL;
    if (in_order(room, length, kind, sign)) sorted = room;
    else if (kind == WHOLE_ITEMS && length > 200) sorted = sort_by_bytes(room, room + length, length, sign);
    if (!sorted) sorted = kind == DECIMAL_ITEMS ? merge_sort(room, room + length, length, DECIMAL_ITEMS, sign)
                   : kind > TEXT_ITEMS ? merge_sort(room, room + length, length, kind, sign)
                                           : merge_sort(room, room + length, length, WHOLE_ITEMS, sign);
    for (int64_t i = 0; i < length; i++) put_at(result, i, sorted[i].item);
    free(room);
    return result;
}

/* A list as a heap: each item comes before the two at twice its position + 1 and + 2, so the first is the smallest.
   compare is written by the compiler, for the type of the items. For the usual items no call is needed: way is 1 for
   whole numbers, and 2 or 3 for tuples of that many of them. */
static inline __attribute__((always_inline)) bool is_before(int64_t a, int64_t b, Compare *compare, int way) {
    if (way == 1) return a < b;
    if (way) return __builtin_expect(a & b & 1, true) ? (uint64_t)a < (uint64_t)b : order_boxed(a, b, way) < 0;
    return compare(a, b) < 0;
}

static inline __attribute__((always_inline)) void move_up(List *list, int64_t i, int64_t item, Compare *compare, int way) {
    for (; i > 0; i = (i - 1) / 2) {
        int64_t above = item_at(list, (i - 1) / 2);
        if (!is_before(item, above, compare, way)) break;
        put_at(list, i, above);
    }
    put_at(list, i, item);
}

/* Moves the smaller item of each pair up until the end is reached, and then the last item from there to its place. It
   nearly always belongs near the end, so this needs half as many comparisons as looking for its place on the way. */
static inline __attribute__((always_inline)) void close_gap(List *list, int64_t last, Compare *compare, int way) {
    int64_t length = rt_length(list), i = 0, next;
    for (; (next = 2 * i + 1) + 1 < length; i = next) { /* no branch on which is smaller, as that cannot be guessed */
        next += is_before(item_at(list, next + 1), item_at(list, next), compare, way);
        put_at(list, i, item_at(list, next));
    }
    if (next < length) {
        put_at(list, i, item_at(list, next));
        i = next;
    }
    move_up(list, i, last, compare, way);
}

/* The kind is tested here, so that each copy of the code only deals with one. */
#define FOR_EACH_WAY(list, DO) \
    if (way == 1 && (list)->kind == NUMBERS) DO(1); \
    else if (way == 2 && (list)->kind == REFERENCES) DO(2); \
    else if (way == 3 && (list)->kind == REFERENCES) DO(3); \
    else if ((list)->kind == REFERENCES) DO(0); \
    else DO(0)

void rt_heap_push(List *list, int64_t item, int64_t kind, Compare *compare, int64_t way) {
    add_other(list, item, (Count)kind);
    int64_t i = rt_length(list) - 1;
#define PUSH(known) move_up(list, i, item, compare, known)
    FOR_EACH_WAY(list, PUSH);
}

int64_t rt_heap_pop(List *list, Compare *compare, int64_t way, int line) {
    if (!list->length) rt_fail("this list is empty, so it has no smallest item", line);
    int64_t first = item_at(list, 0), last = item_at(list, rt_length(list) - 1);
    list->length--;
    if (list->kind == REFERENCES) slots(list)[list->length] = 0; /* nothing may keep it in use */
#define POP(known) close_gap(list, last, compare, known)
    if (list->length) FOR_EACH_WAY(list, POP);
    return first;
}

/* [0] * 5 */
List *rt_list_repeat(List *list, int64_t times) {
    int64_t length = rt_length(list);
    if (times <= 0 || !length) return rt_list(0, (int64_t)list->kind);
    if (times > LONGEST / length) out_of_memory();
    List *result = rt_list(length * times, (int64_t)list->kind);
    size_t width = width_of(list->kind), size = (size_t)length * width, all = size * (size_t)times;
    char *items = result->items;
    memcpy(items, list->items, size);
    for (size_t done = size; done < all; done *= 2) memcpy(items + done, items, done < all - done ? done : all - done);
    result->length = (Count)(length * times);
    return result;
}

List *rt_list_reverse(List *list) {
    int64_t length = rt_length(list);
    List *result = rt_list(length, (int64_t)list->kind);
    for (int64_t i = 0; i < length; i++) put_at(result, i, item_at(list, length - 1 - i));
    result->length = (Count)length;
    return result;
}

/* Most texts are short. For those, looking at each letter here is faster than calling strlen and memcpy. */
/* It stays a call: as a part of a long function it would leave the address of a list that is not needed any more on the
   stack, which keeps the list in memory. */
__attribute__((noinline)) Text rt_list_join(List *list, Text between) {
    size_t gap = strlen(between), size = 1;
    int64_t count = rt_length(list);
    if (list->kind == LETTERS && !gap) return copy_part(list->items, (size_t)count);
    if (count == 1) return (Text)item_at(list, 0);
    if (count > 1) size += gap * (size_t)(count - 1);
    for (int64_t i = 0; i < count; i++) {
        Text item = (Text)item_at(list, i);
        if (is_single(item) && *item) {
            size++;
            continue;
        }
        Beginning start = start_of(item);
        size += start.length < 8 ? start.length : 8 + strlen(item + 8);
    }
    char *result = rt_alloc(size, false), *end = result, *last = result + size;
    for (int64_t i = 0; i < count; i++) {
        if (i && gap) end = put_short(end, between);
        Text item = (Text)item_at(list, i);
        if (is_single(item) && *item) {
            *end++ = *item;
            continue;
        }
        if (last - end < 8) {
            end = put_short(end, item);
            continue;
        }
        Beginning start = start_of(item);
        memcpy(end, &start.bytes, 8);
        end += start.length;
        if (start.length == 8) end = put_short(end, item + 8);
    }
    *end = '\0';
    return result;
}

/* words.join(" ").length, without making the text */
int64_t rt_join_length(List *list, Text between) {
    int64_t count = rt_length(list), length = count > 1 ? rt_text_length(between) * (count - 1) : 0;
    for (int64_t i = 0; i < count; i++) length += rt_text_length((Text)item_at(list, i));
    return length;
}

List *rt_list_top(List *list, int64_t kind, int64_t count) {
    return rt_list_slice(rt_list_sort(list, list, kind | BACKWARDS), 0, count < 0 ? 0 : count);
}

/* The item with the smallest key (sign -1) or the largest (sign 1). If several have it, the first one. */
int64_t rt_list_best(List *list, List *keys, int64_t kind, int64_t sign, int line) {
    int64_t length = rt_length(list), best = 0;
    if (!length) rt_fail("this list is empty, so it has no smallest or largest item", line);
    for (int64_t i = 1; i < length; i++) {
        if (sign * compare_items(item_at(keys, i), item_at(keys, best), kind) > 0) best = i;
    }
    return item_at(list, best);
}

double rt_average(double total, int64_t count, int line) {
    if (!count) rt_fail("this list is empty, so it has no average", line);
    return total / count;
}

int64_t rt_count_true(List *list) {
    int64_t count = 0, length = rt_length(list);
    for (int64_t i = 0; i < length; i++) count += item_at(list, i) != 0;
    return count;
}

/* How many numbers a range has. closed: it includes its end */
int64_t rt_steps(int64_t low, int64_t high, int64_t step, int64_t closed, int line) {
    if (step == 0) rt_fail("the step of a range cannot be 0", line);
    if (step > 0 ? low > high : low < high) return 0;
    uint64_t distance = step > 0 ? (uint64_t)high - (uint64_t)low : (uint64_t)low - (uint64_t)high;
    if (!closed && !distance--) return 0;
    return (int64_t)(distance / (step > 0 ? (uint64_t)step : -(uint64_t)step)) + 1;
}

List *rt_range(int64_t low, int64_t high, int64_t step, int64_t closed, int line) {
    int64_t count = rt_steps(low, high, step, closed, line);
    if (count < 0 || count > INT64_MAX / 16) out_of_memory();
    List *list = rt_list(count, fits(NUMBERS, low) && fits(NUMBERS, high) ? NUMBERS : WIDE_NUMBERS);
    for (int64_t i = 0; i < count; i++) put_at(list, i, low + i * step);
    list->length = (Count)count;
    return list;
}

List *rt_characters(Text text) {
    size_t bytes = strlen(text);
    unsigned char all = 0;
    for (size_t i = 0; i < bytes; i++) all |= (unsigned char)text[i];
    if (all < 128) {
        List *list = rt_list((int64_t)bytes, LETTERS);
        if (bytes) memcpy(list->items, text, bytes);
        list->length = (Count)bytes;
        return list;
    }
    List *list = rt_list(rt_text_length(text), REFERENCES);
    while (*text) {
        size_t length = skip(text, 1) - text;
        rt_list_add(list, (int64_t)letter_at(text));
        text += length;
    }
    return list;
}

List *rt_bytes(Text text) {
    size_t length = strlen(text);
    List *list = rt_list((int64_t)length, BYTES);
    if (length) memcpy(list->items, text, length);
    list->length = (Count)length;
    return list;
}

List *rt_split(Text text, Text between, int line) {
    size_t gap = strlen(between);
    if (!gap) rt_fail("split needs some text to split at", line);
    int64_t count = 1;
    if (gap == 1) for (Text c = text; *c; c++) count += *c == *between;
    else for (Text found = text; (found = strstr(found, between)); found += gap) count++;
    List *list = rt_list(count, true);
    while (--count) {
        Text found = gap == 1 ? strchr(text, *between) : strstr(text, between);
        rt_list_add(list, (int64_t)copy_part(text, found - text));
        text = found + gap;
    }
    rt_list_add(list, (int64_t)rt_copy(text));
    return list;
}

/* The parts between spaces, tabs and line ends */
List *rt_split_spaces(Text text) {
    List *list = rt_list(0, true);
    while (*text) {
        while (is_space(*text)) text++;
        Text start = text;
        while (*text && !is_space(*text)) text++;
        if (text > start) rt_list_add(list, (int64_t)copy_part(start, text - start));
    }
    return list;
}

/* The next line of a text. rest is moved to the one after it. A loop over .lines() uses this, so that not all the lines
   have to be there at once. */
Text rt_next_line(Text *rest) {
    Text text = *rest, end = strchr(text, '\n');
    size_t length = end ? (size_t)(end - text) : strlen(text);
    *rest = text + length + (end != NULL);
    if (length && text[length - 1] == '\r') length--;
    return copy_part(text, length);
}

int64_t rt_has_more(Text rest) {
    return *rest != '\0';
}

List *rt_lines(Text text) {
    List *list = rt_list(0, true);
    while (*text) rt_list_add(list, (int64_t)rt_next_line(&text));
    return list;
}

/* The words of a text in lines of at most width characters, with one space between words. A word that is longer gets
   a line of its own. */
List *rt_wrap(Text text, int64_t width, int line) {
    if (width < 1) rt_fail("wrap needs a width of at least 1", line);
    List *words = rt_split_spaces(text), *lines = rt_list(0, true);
    Text current = NULL;
    int64_t shown = 0;
    for (int64_t i = 0; i < words->length; i++) {
        Text word = (Text)item_at(words, i);
        int64_t length = rt_text_length(word);
        if (current && shown + 1 + length <= width) {
            current = rt_join(rt_join(current, " "), word);
            shown += 1 + length;
        } else {
            if (current) rt_list_add(lines, (int64_t)current);
            current = word;
            shown = length;
        }
    }
    if (current) rt_list_add(lines, (int64_t)current);
    return lines;
}

/* The words in a text: letters, digits, _ and ' inside a word. Everything else is left out. */
static bool in_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (unsigned char)c >= 128;
}

/* Patterns: text.match("(\w+)=(\d+)") and its relatives. A pattern becomes a small program, which is tried with an own
   stack, so that a long text cannot fill the stack of the system. A try that takes long starts again and then remembers
   the places where it has been, so that no pattern can take forever. */
enum { P_LETTER, P_SET, P_RUN, P_SPLIT, P_JUMP, P_SAVE, P_START, P_FINISH, P_EDGE, P_NO_EDGE, P_DONE };

typedef struct Step {
    int op, x, y;         /* split: where to go first and then. run: least and most. letter and save: x */
    int set;              /* set and run: its place in sets */
    bool lazy;
} Step;

typedef struct Letters {  /* what [a-z] and \d stand for */
    uint32_t plain[4];    /* the first 128 letters */
    bool other, negated;  /* other: all the letters after them */
    int count, ranges[32][2];
} Letters;

typedef struct Pattern {
    char *source;
    Step *steps;
    Letters *sets;
    int length, room, set_count, groups, line;
    bool any_case, by_line, dot_all, ready;
    bool first[256];      /* the bytes that a match can start with */
    Text at;
} Pattern;

typedef struct Back {     /* where to go on when a way does not work */
    int kind, step;       /* kind: -1 a place, -2 a run, or the group whose place is put back */
    Text at, other;
} Back;

static Back *backs;
static size_t back_room;
static uint64_t *been;
static size_t been_room, been_count;

RARE static void bad_pattern(Pattern *p, Text why) {
    char message[256];
    write_text(message, sizeof message, "the pattern %.150s %s", p->source, why);
    rt_fail(rt_copy(message), p->line);
}

static int next_letter(Text *at) {
    const unsigned char *c = (const unsigned char *)*at;
    int size = *c < 0x80 ? 1 : *c < 0xE0 ? 2 : *c < 0xF0 ? 3 : 4, code = size == 1 ? *c : *c & (0xFF >> (size + 1));
    for (int i = 1; i < size && c[i]; i++) code = code << 6 | (c[i] & 0x3F);
    int real = 1;
    while (real < size && c[real]) real++;
    *at += real;
    return code;
}

static int add_step(Pattern *p, Step step) {
    if (p->length > 20000) bad_pattern(p, "is too large");
    if (p->length == p->room) {
        p->room = p->room ? p->room * 2 : 32;
        p->steps = realloc(p->steps, (size_t)p->room * sizeof(Step));
        if (!p->steps) out_of_memory();
    }
    p->steps[p->length] = step;
    return p->length++;
}

static Letters *add_set(Pattern *p) {
    p->sets = realloc(p->sets, (size_t)(p->set_count + 1) * sizeof(Letters));
    if (!p->sets) out_of_memory();
    memset(&p->sets[p->set_count], 0, sizeof(Letters));
    return &p->sets[p->set_count++];
}

static void add_range(Pattern *p, Letters *set, int low, int high) {
    if (low > high) bad_pattern(p, "has a range that is the wrong way round");
    for (int c = low; c <= high && c < 128; c++) {
        set->plain[c >> 5] |= 1u << (c & 31);
        if (p->any_case && ((c | 32) >= 'a' && (c | 32) <= 'z')) set->plain[(c ^ 32) >> 5] |= 1u << ((c ^ 32) & 31);
    }
    if (high < 128) return;
    if (set->count == 32) bad_pattern(p, "has too much between [ and ]");
    set->ranges[set->count][0] = low, set->ranges[set->count++][1] = high;
}

static bool is_word_letter(int c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_' || c >= 128; }

/* \d, \w, \s and their opposites. Gives false for another letter. */
static bool add_kind(Letters *set, char kind) {
    char small = (char)(kind | 32);
    if (small != 'd' && small != 'w' && small != 's') return false;
    bool opposite = kind != small;
    for (int c = 0; c < 128; c++) {
        bool in = small == 'd' ? c >= '0' && c <= '9' : small == 'w' ? is_word_letter(c) : c == ' ' || (c >= '\t' && c <= '\r');
        if (in != opposite) set->plain[c >> 5] |= 1u << (c & 31);
    }
    set->other |= (small == 'w') != opposite;
    return true;
}

static bool in_set(const Letters *set, int c) {
    bool in = c < 128 ? set->plain[c >> 5] >> (c & 31) & 1 : set->other;
    for (int i = 0; !in && c >= 128 && i < set->count; i++) in = c >= set->ranges[i][0] && c <= set->ranges[i][1];
    return in != set->negated;
}

static int escaped(int c) { return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c; }

static void read_set(Pattern *p) {
    Letters *set = add_set(p);
    if (*p->at == '^') set->negated = true, p->at++;
    for (bool first = true; *p->at != ']' || first; first = false) {
        if (!*p->at) bad_pattern(p, "has a [ without a ]");
        int low;
        if (*p->at == '\\' && p->at[1]) {
            p->at++;
            if (add_kind(set, *p->at)) {
                p->at++;
                continue;
            }
            low = escaped(next_letter(&p->at));
        } else low = next_letter(&p->at);
        int high = low;
        if (*p->at == '-' && p->at[1] && p->at[1] != ']') {
            p->at++;
            if (*p->at == '\\' && p->at[1]) p->at++, high = escaped(next_letter(&p->at));
            else high = next_letter(&p->at);
        }
        add_range(p, set, low, high);
    }
    p->at++;
}

static void read_either(Pattern *p);

/* One letter, set or group. Gives false if there is none here. */
static bool read_one(Pattern *p) {
    char c = *p->at;
    if (!c || c == '|' || c == ')') return false;
    if (c == '*' || c == '+' || c == '?') bad_pattern(p, "has nothing before a *, + or ?; write \\ before it for the sign itself");
    Step step = {.op = P_SET};
    if (c == '(') {
        int group = 0;
        p->at++;
        if (*p->at == '?') {
            if (p->at[1] != ':') bad_pattern(p, "has a kind of group that Kurz does not know; it knows (...) and (?:...)");
            p->at += 2;
        } else group = ++p->groups;
        if (group > 9) bad_pattern(p, "has more than 9 groups; write (?:...) for those that you do not need");
        if (group) add_step(p, (Step){.op = P_SAVE, .x = group * 2});
        read_either(p);
        if (*p->at != ')') bad_pattern(p, "has a ( without a )");
        p->at++;
        if (group) add_step(p, (Step){.op = P_SAVE, .x = group * 2 + 1});
        return true;
    }
    if (c == '^' || c == '$') {
        p->at++;
        add_step(p, (Step){.op = c == '^' ? P_START : P_FINISH});
        return true;
    }
    if (c == '[') p->at++, read_set(p);
    else if (c == '.') {
        p->at++;
        Letters *set = add_set(p);
        set->negated = true;
        if (!p->dot_all) add_range(p, set, '\n', '\n');
    } else {
        if (c == '\\') {
            c = *++p->at;
            if (!c) bad_pattern(p, "ends with a \\");
            if (c == 'b' || c == 'B') {
                p->at++;
                add_step(p, (Step){.op = c == 'b' ? P_EDGE : P_NO_EDGE});
                return true;
            }
            if (c >= '1' && c <= '9') bad_pattern(p, "looks back at a group, which Kurz cannot do");
            if (add_kind(add_set(p), c)) {
                p->at++;
                step.set = p->set_count - 1;
                add_step(p, step);
                return true;
            }
            p->set_count--;
            int letter = escaped(next_letter(&p->at));
            add_step(p, (Step){.op = P_LETTER, .x = letter});
            return true;
        }
        int letter = next_letter(&p->at);
        if (!p->any_case || !((letter | 32) >= 'a' && (letter | 32) <= 'z')) {
            add_step(p, (Step){.op = P_LETTER, .x = letter});
            return true;
        }
        add_range(p, add_set(p), letter, letter);
    }
    step.set = p->set_count - 1;
    add_step(p, step);
    return true;
}

/* A copy of the steps from start up to end, at the end. Their jumps stay inside. */
static void copy_steps(Pattern *p, int start, int end) {
    int by = p->length - start;
    for (int i = start; i < end; i++) {
        Step step = p->steps[i];
        if (step.op == P_SPLIT || step.op == P_JUMP) step.x += by, step.y += by;
        add_step(p, step);
    }
}

static bool read_count(Pattern *p, int *least, int *most) {
    Text at = p->at + 1;
    if (*at < '0' || *at > '9') return false;
    *least = 0;
    while (*at >= '0' && *at <= '9' && *least < 10000) *least = *least * 10 + *at++ - '0';
    *most = *least;
    if (*at == ',') {
        at++;
        *most = *at == '}' ? INT32_MAX : 0;
        while (*at >= '0' && *at <= '9' && *most < 10000) *most = *most * 10 + *at++ - '0';
    }
    if (*at != '}') return false;
    if (*least > 1000 || (*most != INT32_MAX && *most > 1000)) bad_pattern(p, "has a number above 1000");
    if (*most < *least) bad_pattern(p, "has a range that is the wrong way round");
    p->at = at + 1;
    return true;
}

static void read_sequence(Pattern *p) {
    while (true) {
        int start = p->length;
        if (!read_one(p)) return;
        int least, most;
        char sign = *p->at;
        if (sign == '*') least = 0, most = INT32_MAX, p->at++;
        else if (sign == '+') least = 1, most = INT32_MAX, p->at++;
        else if (sign == '?') least = 0, most = 1, p->at++;
        else if (sign != '{' || !read_count(p, &least, &most)) continue;
        bool lazy = *p->at == '?';
        if (lazy) p->at++;
        if (*p->at == '*' || *p->at == '+') bad_pattern(p, "repeats something that is already repeated");
        int end = p->length;
        if (end == start + 1 && (p->steps[start].op == P_LETTER || p->steps[start].op == P_SET)) {
            if (p->steps[start].op == P_LETTER) {
                int letter = p->steps[start].x;
                add_range(p, add_set(p), letter, letter);
                p->steps[start].set = p->set_count - 1;
            }
            p->steps[start] = (Step){P_RUN, least, most, p->steps[start].set, lazy};
            continue;
        }
        /* (ab){2,4}: ab ab (ab (ab)?)?, and (ab)*: again: split; ab; jump again */
        int size = end - start;
        Step *kept = malloc((size_t)size * sizeof(Step));
        if (!kept) out_of_memory();
        memcpy(kept, p->steps + start, (size_t)size * sizeof(Step));
        p->length = start;
        int copies = most == INT32_MAX ? least + 1 : most, splits[1001], split_count = 0;
        for (int i = 0; i < copies; i++) {
            int split = i >= least ? add_step(p, (Step){.op = P_SPLIT, .lazy = lazy}) : -1, by = p->length - start;
            for (int j = 0; j < size; j++) {
                Step step = kept[j];
                if (step.op == P_SPLIT || step.op == P_JUMP) step.x += by, step.y += by;
                add_step(p, step);
            }
            if (split >= 0) p->steps[split].x = split + 1, splits[split_count++] = split;
            if (split >= 0 && most == INT32_MAX) add_step(p, (Step){.op = P_JUMP, .x = split});
        }
        for (int i = 0; i < split_count; i++) p->steps[splits[i]].y = p->length;
        free(kept);
    }
}

static void read_either(Pattern *p) {
    int start = p->length, jumps[200], count = 0;
    read_sequence(p);
    while (*p->at == '|') {
        p->at++;
        if (count == 200) bad_pattern(p, "has too many parts with | between them");
        /* what is there so far moves one place, to make room for a split */
        int end = p->length;
        copy_steps(p, start, end);
        for (int i = start; i < end; i++) {
            Step step = p->steps[i + end - start];
            if (step.op == P_SPLIT || step.op == P_JUMP) step.x -= end - start - 1, step.y -= end - start - 1;
            p->steps[i + 1] = step;
        }
        p->length = end + 1;
        jumps[count++] = add_step(p, (Step){.op = P_JUMP});
        p->steps[start] = (Step){.op = P_SPLIT, .x = start + 1, .y = p->length};
        /* the next part comes after this one, and a further | puts its split before the last part only */
        start = p->length;
        read_sequence(p);
    }
    for (int i = 0; i < count; i++) p->steps[jumps[i]].x = p->length;
}

/* The bytes that a match can start with. Gives false if it can be empty. */
static bool find_first(Pattern *p, int at, bool *seen) {
    while (true) {
        if (seen[at]) return true;
        seen[at] = true;
        Step *step = &p->steps[at];
        if (step->op == P_JUMP) at = step->x;
        else if (step->op == P_SAVE) at++;
        else if (step->op == P_SPLIT) {
            if (!find_first(p, step->x, seen)) return false;
            at = step->y;
        } else if (step->op == P_LETTER) {
            int c = step->x;
            if (c < 128) p->first[c] = true;
            else for (int i = 128; i < 256; i++) p->first[i] = true;
            return true;
        } else if (step->op == P_SET || step->op == P_RUN) {
            for (int c = 0; c < 128; c++) p->first[c] |= in_set(&p->sets[step->set], c);
            for (int i = 128; i < 256; i++) p->first[i] = true;
            if (step->op == P_SET || step->x > 0) return true;
            at++;
        } else return false;
    }
}

/* The last patterns are kept, so that a loop does not read the same one each time */
static Pattern *read_pattern(Text source, int line) {
    static Pattern kept[16];
    static int next;
    for (int i = 0; i < 16; i++)
        if (kept[i].ready && !strcmp(kept[i].source, source)) {
            kept[i].line = line;
            return &kept[i];
        }
    Pattern *p = &kept[next++ & 15];
    free(p->source), free(p->steps), free(p->sets);
    *p = (Pattern){.line = line};
    char *copy = malloc(strlen(source) + 1);
    if (!copy) out_of_memory();
    strcpy(copy, source);
    p->source = copy;
    p->at = copy;
    if (p->at[0] == '(' && p->at[1] == '?' && p->at[2] != ':') { /* (?i) at the start: capital and small letters are the same */
        for (p->at += 2; *p->at && *p->at != ')'; p->at++) {
            if (*p->at == 'i') p->any_case = true;
            else if (*p->at == 'm') p->by_line = true;
            else if (*p->at == 's') p->dot_all = true;
            else bad_pattern(p, "starts with an option that Kurz does not know; it knows (?i), (?m) and (?s)");
        }
        if (*p->at) p->at++;
    }
    read_either(p);
    if (*p->at) bad_pattern(p, "has a ) without a (");
    add_step(p, (Step){.op = P_DONE});
    bool *seen = calloc((size_t)p->length, 1);
    if (!seen) out_of_memory();
    if (!find_first(p, 0, seen)) memset(p->first, true, sizeof p->first);
    free(seen);
    p->ready = true;
    return p;
}

/* Whether this step was already tried at this place. If not, it is now. */
static bool was_here(uint64_t key) {
    if (been_count * 2 >= been_room) {
        size_t old = been_room;
        uint64_t *before = been;
        been_room = old ? old * 2 : 4096;
        been = calloc(been_room, sizeof *been);
        if (!been) out_of_memory();
        for (size_t i = 0; i < old; i++)
            if (before[i]) {
                size_t j = before[i] * 0x9E3779B97F4A7C15u >> 20 & (been_room - 1);
                while (been[j]) j = (j + 1) & (been_room - 1);
                been[j] = before[i];
            }
        free(before);
    }
    size_t i = key * 0x9E3779B97F4A7C15u >> 20 & (been_room - 1);
    for (; been[i]; i = (i + 1) & (been_room - 1))
        if (been[i] == key) return true;
    been[i] = key;
    been_count++;
    return false;
}

static void push_back(size_t *count, Back back) {
    if (*count == back_room) {
        back_room = back_room ? back_room * 2 : 256;
        backs = realloc(backs, back_room * sizeof *backs);
        if (!backs) out_of_memory();
    }
    backs[(*count)++] = back;
}

/* Whether a match starts at this place. places gets the start and the end of the whole match and of each group.
   whole: the match has to go on to the end of the text. */
static bool try_match(Pattern *p, Text text, Text start, Text *places, bool whole) {
    bool careful = false;
    int64_t work = 0;
again:
    memset(places, 0, 20 * sizeof *places);
    if (careful) {
        free(been);
        been = NULL, been_room = been_count = 0;
    }
    size_t count = 0;
    Text at = start;
    int i = 0;
    while (true) {
        Step *step = &p->steps[i];
        bool works = true;
        if (++work > 20000 && !careful) {
            careful = true;
            goto again;
        }
        if (careful && step->op != P_SAVE && was_here(((uint64_t)(at - start) << 16 | (uint64_t)i) + 1)) works = false;
        else switch (step->op) {
        case P_LETTER:
            if (step->x < 128) works = *at == (char)step->x && *at, at += works;
            else works = *at && next_letter(&at) == step->x;
            i++;
            break;
        case P_SET:
            works = *at && in_set(&p->sets[step->set], next_letter(&at));
            i++;
            break;
        case P_RUN: {
            const Letters *set = &p->sets[step->set];
            int found = 0, wanted = step->lazy ? step->x : step->y;
            Text least = at;
            while (found < wanted && *at) {
                Text after = at;
                if (!in_set(set, next_letter(&after))) break;
                at = after;
                if (++found == step->x) least = at;
            }
            works = found >= step->x;
            work += found >> 3;
            i++;
            if (!works) break;
            if (step->lazy) {
                if (step->y > step->x && *at) push_back(&count, (Back){-3 - (step->y == INT32_MAX ? 0 : step->y - step->x), i, at, (Text)set});
            } else if (at > least) push_back(&count, (Back){-2, i, at, least});
            break;
        }
        case P_SPLIT:
            push_back(&count, (Back){-1, step->lazy ? step->x : step->y, at, NULL});
            i = step->lazy ? step->y : step->x;
            break;
        case P_JUMP:
            i = step->x;
            break;
        case P_SAVE:
            push_back(&count, (Back){step->x, 0, places[step->x], NULL});
            places[step->x] = at;
            i++;
            break;
        case P_START:
            works = at == text || (p->by_line && at[-1] == '\n');
            i++;
            break;
        case P_FINISH:
            works = !*at || (*at == '\n' && (p->by_line || !at[1]));
            i++;
            break;
        case P_EDGE:
        case P_NO_EDGE: {
            bool before = at > text && is_word_letter((unsigned char)at[-1]), after = *at && is_word_letter((unsigned char)*at);
            works = (before != after) == (step->op == P_EDGE);
            i++;
            break;
        }
        case P_DONE:
            if (!whole || !*at) {
                places[0] = start, places[1] = at;
                return true;
            }
            works = false;
        }
        if (works) continue;
        while (true) {
            if (!count) return false;
            Back *back = &backs[count - 1];
            if (back->kind >= 0) {
                places[back->kind] = back->at;
                count--;
                continue;
            }
            i = back->step;
            if (back->kind == -1) at = back->at, count--;
            else if (back->kind == -2) { /* one letter less */
                at = back->at - 1;
                while (at > back->other && continues(*at)) at--;
                back->at = at;
                if (at == back->other) count--;
            } else { /* one letter more */
                at = back->at;
                if (!*at || !in_set((const Letters *)back->other, next_letter(&at))) {
                    count--;
                    continue;
                }
                back->at = at;
                if (back->kind == -4) count--;
                else if (back->kind < -4) back->kind++;
            }
            break;
        }
    }
}

/* The first match from a place onwards */
static bool find_match(Pattern *p, Text text, Text from, Text *places) {
    bool only_first = p->steps[0].op == P_START && !p->by_line;
    for (; ; from++) {
        while (*from && !p->first[(unsigned char)*from]) from++;
        if (!continues(*from) && (*from || p->first[0]) && (!only_first || from == text) && try_match(p, text, from, places, false)) return true;
        if (!*from || only_first) return false;
    }
}

static Text group_text(Text *places, int group) {
    Text start = places[group * 2], end = places[group * 2 + 1];
    return start && end ? copy_part(start, (size_t)(end - start)) : "";
}

static List *group_list(Pattern *p, Text *places) {
    List *list = rt_list(p->groups ? p->groups : 1, true);
    if (!p->groups) rt_list_add(list, (int64_t)group_text(places, 0));
    for (int i = 1; i <= p->groups; i++) rt_list_add(list, (int64_t)group_text(places, i));
    return list;
}

/* What the groups of the first match hold, or the whole match if the pattern has no groups. Empty if nothing fits. */
List *rt_match(Text text, Text pattern, int line) {
    Pattern *p = read_pattern(pattern, line);
    Text places[20];
    return find_match(p, text, text, places) ? group_list(p, places) : rt_list(0, true);
}

/* Whether the whole text fits the pattern */
int64_t rt_matches(Text text, Text pattern, int line) {
    Text places[20];
    return try_match(read_pattern(pattern, line), text, text, places, true);
}

/* All matches: texts, or with several groups lists of them. A loop over .find_all(...) takes them one at a time. */
typedef struct Search {
    Text text, pattern, from;
    int64_t many, line;
} Search;

Search *rt_search(Text text, Text pattern, int64_t many, int line) {
    if (!many && read_pattern(pattern, line)->groups > 1) bad_pattern(read_pattern(pattern, line), "has several groups, so write it between the brackets of find_all itself");
    Search *search = rt_alloc(sizeof(Search), true);
    *search = (Search){text, pattern, text, many, line};
    return search;
}

void *rt_next_match(Search *search) {
    Text places[20];
    if (!search->from) return NULL;
    Pattern *p = read_pattern(search->pattern, (int)search->line);
    if (!find_match(p, search->text, search->from, places)) return NULL;
    Text next = places[1];
    if (places[1] == places[0]) {
        if (*next) next_letter(&next);
        else next = NULL;
    }
    search->from = next;
    return search->many ? (void *)group_list(p, places) : (void *)group_text(places, p->groups);
}

List *rt_find_all(Text text, Text pattern, int64_t many, int line) {
    Search *search = rt_search(text, pattern, many, line);
    List *list = rt_list(0, true);
    for (void *found; (found = rt_next_match(search)); ) rt_list_add(list, (int64_t)found);
    return list;
}

/* Every match becomes the new text, where $1 stands for the first group and $0 for the whole match */
Text rt_replace_all(Text text, Text pattern, Text new, int line) {
    Pattern *p = read_pattern(pattern, line);
    List *parts = rt_list(0, true);
    Text places[20], done = text;
    for (Text from = text; find_match(p, text, from, places); ) {
        if (places[0] > done) rt_list_add(parts, (int64_t)copy_part(done, (size_t)(places[0] - done)));
        for (Text c = new; *c; ) {
            size_t plain = strcspn(c, "$");
            if (plain) rt_list_add(parts, (int64_t)copy_part(c, plain));
            c += plain;
            if (!*c) break;
            if (c[1] >= '0' && c[1] <= '9') {
                if (c[1] - '0' <= p->groups) rt_list_add(parts, (int64_t)group_text(places, c[1] - '0'));
                c += 2;
            } else rt_list_add(parts, (int64_t)"$"), c += c[1] == '$' ? 2 : 1;
        }
        done = from = places[1];
        if (places[1] == places[0]) {
            if (!*from) break;
            next_letter(&from);
        }
    }
    if (done == text && !parts->length) return text;
    rt_list_add(parts, (int64_t)rt_copy(done));
    return rt_list_join(parts, "");
}

List *rt_words(Text text) {
    List *list = rt_list(0, true);
    while (*text) {
        while (*text && !in_word(*text)) text++;
        Text start = text;
        while (in_word(*text) || (*text == '\'' && text > start && in_word(text[1]))) text++;
        if (text > start) rt_list_add(list, (int64_t)copy_part(start, text - start));
    }
    return list;
}

/* Maps keep the order in which keys were added. */
typedef struct Entry {
    int64_t key, value;
} Entry;

typedef struct Map {
    Entry *entries;
    uint32_t *hashes; /* one for each entry, 0 after it is removed. A map with more than 8 entries has its places after them. */
    uint32_t length, used, capacity;
    uint32_t text_keys; /* 1 for texts, 0 for whole numbers, and otherwise for tuples; see key_code in kurz.kurz */
    bool pointers;
} Map;

/* Where the entries are: an entry number + 1, or 0. There are twice as many places as entries can be there. The bits
   that the number does not need hold a part of the hash, so that most other keys are passed over without looking at
   them. A removed entry leaves REMOVED. */
#define REMOVED (1u << 31)
static inline uint32_t *places_of(Map *map) {
    return map->hashes + map->capacity;
}

#define FEW 8

Map *rt_map(int64_t text_keys, int64_t pointers) {
    Map *map = rt_new(sizeof(Map) / 8, true);
    map->text_keys = text_keys;
    map->pointers = pointers;
    return map;
}

/* A field of a model that starts as [] or {} is NULL until something needs the list or map itself, so that most empty
   ones are never made. kind is that of the list, or for a map 8, + 1 for text keys and + 2 for values that refer to
   objects. rt_seen is for code that only looks. */
static const List empty_lists[] = {{.kind = 0}, {.kind = 1}, {.kind = 2}, {.kind = 3}};
static const Map empty_maps[] = {{0}, {.text_keys = true}, {.pointers = true}, {.text_keys = true, .pointers = true}};

__attribute__((noinline)) static void *fill_field(void **field, int64_t kind) {
    return *field = kind < 8 ? (void *)rt_list(0, kind) : (void *)rt_map(kind >> 8 ? kind >> 8 : kind & 1, kind >> 1 & 1);
}

void *rt_filled(void **field, int64_t kind) {
    return __builtin_expect(*field != NULL, true) ? *field : fill_field(field, kind);
}

void *rt_seen(void **field, int64_t kind) {
    return __builtin_expect(*field != NULL, true) ? *field : kind < 8 ? (void *)&empty_lists[kind] : (void *)&empty_maps[kind & 3];
}

/* For the functions that go through values by their type */
static void *empty_for(Text type) {
    return *type == '[' ? (void *)&empty_lists[REFERENCES] : (void *)&empty_maps[type[1] == 't'];
}

static inline int64_t tuple_length(uint32_t kind) {
    return kind >> 2 & 63;
}

/* What the value at place j of a tuple is: 0 a whole number, 1 a text, 2 true or false */
static inline uint32_t tuple_kind(uint32_t kind, int64_t j) {
    return kind >> (8 + 2 * j) & 3;
}

/* Takes 8 bytes at a time, because a loop over the letters ends at a place that is hard to guess */
static inline uint64_t hash_text(uint64_t hash, Text text) {
    while (true) {
        Beginning start = start_of(text);
        hash = (hash ^ bytes_of(start)) * 0x9E3779B97F4A7C15u;
        hash ^= hash >> 32;
        if (start.length < 8) return hash;
        text += 8;
    }
}

__attribute__((noinline)) static uint32_t hash_tuple(uint32_t kind, int64_t *tuple) {
    uint64_t hash = 14695981039346656037u;
    for (int64_t j = 0; j < tuple_length(kind); j++) {
        uint32_t what = tuple_kind(kind, j);
        if (what == 1) hash = hash_text(hash, (Text)tuple[j]);
        else hash ^= what == 2 ? *(uint8_t *)&tuple[j] : (uint64_t)tuple[j];
        hash *= 0x9E3779B97F4A7C15u;
        hash ^= hash >> 32;
    }
    return (uint32_t)hash | 1;
}

__attribute__((noinline)) static bool same_tuple(uint32_t kind, int64_t *a, int64_t *b) {
    for (int64_t j = 0; j < tuple_length(kind); j++) {
        uint32_t what = tuple_kind(kind, j);
        if (what == 1 ? !same_texts((Text)a[j], (Text)b[j]) : what == 2 ? *(uint8_t *)&a[j] != *(uint8_t *)&b[j] : a[j] != b[j]) return false;
    }
    return true;
}

/* A key as it is written in Kurz */
static Text key_text(Map *map, int64_t key) {
    if (!map->text_keys) return rt_int_text(key);
    if (map->text_keys == 1) return (Text)key;
    int64_t room[3], *tuple = unpack(key, tuple_length(map->text_keys), room);
    Text result = "(";
    for (int64_t j = 0; j < tuple_length(map->text_keys); j++) {
        uint32_t what = tuple_kind(map->text_keys, j);
        if (j) result = rt_join(result, ", ");
        if (what == 1) result = rt_join(rt_join(rt_join(result, "\""), (Text)tuple[j]), "\"");
        else result = rt_join(result, what == 2 ? (*(uint8_t *)&tuple[j] ? "true" : "false") : rt_int_text(tuple[j]));
    }
    return rt_join(result, ")");
}

/* What the next functions get as keys is map->text_keys. The functions that search a map have a version for each kind of
   key, in which it is a constant, so that the others leave nothing behind. */
#define EACH_KIND static inline __attribute__((always_inline))

EACH_KIND uint32_t hash_key(uint32_t keys, int64_t key) {
    uint64_t hash = 14695981039346656037u;
    if (keys > 1) {
        if (!is_packed(key)) return hash_tuple(keys, (int64_t *)key);
        hash = (uint64_t)key * 0x9E3779B97F4A7C15u;
        return (uint32_t)((hash ^ hash >> 32) * 0x9E3779B97F4A7C15u >> 32) | 1;
    }
    if (keys) {
        Text letter = (Text)key; /* letters near each other are near each other in memory, and never in the same place */
        if (*letter > 0 && !letter[1]) return (uint32_t)*letter << 1 | 1;
        hash = hash_text(hash, letter);
    } else {
        hash ^= (uint64_t)key;
    }
    hash *= 0x9E3779B97F4A7C15u;
    return (uint32_t)(hash >> 32) | 1;
}

EACH_KIND bool is_key(Map *map, uint32_t keys, int64_t i, int64_t key) {
    int64_t other = map->entries[i].key;
    if (other == key) return true;
    if (keys > 1) return !is_packed(other) && !is_packed(key) && same_tuple(keys, (int64_t *)other, (int64_t *)key);
    return keys && same_texts((Text)other, (Text)key);
}

/* Where the search for a key starts, and how far each next step goes. Whole numbers start at the number itself, so that
   numbers near each other are near each other in memory too. The steps differ, because numbers such as 1000, 2000 and
   3000 can start at the same place. An odd step visits every place. */
EACH_KIND uint32_t first_place(uint32_t keys, int64_t key, uint32_t hash) {
    return keys ? hash >> 1 : (uint32_t)key;
}

EACH_KIND uint32_t step_of(uint32_t keys, uint32_t hash) {
    return keys ? 1 : hash;
}

/* The bits of a place that hold the entry number. The capacity is a power of two. */
static inline uint32_t number_bits(Map *map) {
    return map->capacity * 2 - 1;
}

/* The entry of a key, or -1. place is where that was found, for a map with more than a few entries. */
EACH_KIND int64_t find_entry(Map *map, uint32_t keys, int64_t key, uint32_t hash, uint32_t *place) {
    if (!map->length) return -1;
    if (map->capacity <= FEW) {
        for (int64_t i = 0; i < map->used; i++)
            if (map->hashes[i] == hash && is_key(map, keys, i, key)) return i;
        return -1;
    }
    uint32_t *places = places_of(map), last = number_bits(map);
    for (uint32_t i = first_place(keys, key, hash), step = step_of(keys, hash);; i += step) {
        uint32_t found = places[i & last];
        if (!found) return -1;
        if (((found ^ hash) & ~last) || !(found & last)) continue;
        if (is_key(map, keys, (found & last) - 1, key)) {
            *place = i & last;
            return (found & last) - 1;
        }
    }
}

static inline void place_entry(Map *map, uint32_t entry) {
    if (map->capacity <= FEW) return;
    uint32_t *places = places_of(map), last = number_bits(map), hash = map->hashes[entry];
    uint32_t i = first_place(map->text_keys, map->entries[entry].key, hash), step = step_of(map->text_keys, hash);
    while (places[i & last]) i += step;
    places[i & last] = (hash & ~last) | (entry + 1);
}

static void make_room(Map *map) {
    uint64_t capacity = 4;
    while (capacity < (uint64_t)map->length * 2) capacity *= 2;
    if (capacity > 1u << 29) out_of_memory();
    Entry *old = map->entries, *entries = rt_alloc((size_t)capacity * sizeof(Entry), map->pointers);
    uint32_t *old_hashes = map->hashes, *hashes = rt_alloc((size_t)capacity * (capacity <= FEW ? 1 : 3) * sizeof *hashes, false);
    if (capacity > FEW) memset(hashes + capacity, 0, (size_t)capacity * 2 * sizeof *hashes);
    uint32_t count = 0;
    for (uint32_t i = 0; i < map->used; i++) {
        if (!old_hashes[i]) continue;
        entries[count] = old[i];
        hashes[count++] = old_hashes[i];
    }
    map->entries = entries;
    map->hashes = hashes;
    map->capacity = (uint32_t)capacity;
    map->used = count;
    for (uint32_t i = 0; i < count; i++) place_entry(map, i);
    give_back(old);
    give_back(old_hashes);
}

/* Where the value of a key is kept. A new key starts with 0. */
EACH_KIND int64_t *place_in(Map *map, uint32_t keys, int64_t key) {
    uint32_t hash = hash_key(keys, key), place;
    int64_t found = find_entry(map, keys, key, hash, &place);
    if (found >= 0) return &map->entries[found].value;
    if (map->used == map->capacity) make_room(map);
    Entry *entry = &map->entries[map->used];
    *entry = (Entry){key, 0};
    map->hashes[map->used] = hash;
    place_entry(map, map->used++);
    map->length++;
    return &entry->value;
}

/* Not marked noinline: where a program has one such place, LLVM puts the whole search there */
static int64_t *place_text(Map *map, int64_t key) { return place_in(map, 1, key); }
static int64_t *place_number(Map *map, int64_t key) { return place_in(map, 0, key); }
static int64_t *place_tuple(Map *map, int64_t key) { return place_in(map, map->text_keys, key); }

int64_t *rt_map_place(Map *map, int64_t key) {
    if (map->text_keys > 1) return place_tuple(map, key);
    return map->text_keys ? place_text(map, key) : place_number(map, key);
}

/* The list kept under a key: groups[key].add(x). A new key starts with an empty list. */
List *rt_map_list(Map *map, int64_t key, int64_t kind) {
    int64_t *place = rt_map_place(map, key);
    if (!*place) {
        List *list = rt_list(0, kind);
        place = rt_map_place(map, key); /* making the list can move the map's entries */
        *place = (int64_t)list;
    }
    return (List *)*place;
}

/* The map kept under a key: counts[a][b] += 1. A new key starts with an empty map. */
Map *rt_map_map(Map *map, int64_t key, int64_t text_keys, int64_t pointers) {
    int64_t *place = rt_map_place(map, key);
    if (!*place) {
        Map *inner = rt_map(text_keys, pointers);
        place = rt_map_place(map, key); /* making the map can move the entries */
        *place = (int64_t)inner;
    }
    return (Map *)*place;
}

/* An empty map can be made before the type of its keys is known. type is what it turned out to be; maps can also be
   inside other lists and maps. */
void rt_text_keys(void *value, Text type) {
    if (!value) return;
    if (*type == '[') {
        List *list = value;
        if (type[1] == '[' || type[1] == '{') {
            for (int64_t i = 0; i < list->length; i++) rt_text_keys((void *)item_at(list, i), type + 1);
        }
    } else if (*type == '{') {
        Map *map = value;
        if (!map->length && (type[1] == '#' || !strncmp(type, "{text:", 6))) {
            map->text_keys = type[1] == '#' ? (uint32_t)strtoul(type + 2, NULL, 10) : 1;
            map->pointers = true;
        }
        Text inner = strstr(type, ": ") + 2;
        if (*inner != '[' && *inner != '{') return;
        for (int64_t i = 0; i < map->used; i++) {
            if (map->hashes[i]) rt_text_keys((void *)map->entries[i].value, inner);
        }
    }
}

void rt_map_set(Map *map, int64_t key, int64_t value) {
    *rt_map_place(map, key) = value;
}

EACH_KIND int64_t find_in(Map *map, uint32_t keys, int64_t key) {
    uint32_t place;
    return find_entry(map, keys, key, hash_key(keys, key), &place);
}

/* These stay calls: LLVM knows that they only read, so "if key in map: map[key]" searches once. */
__attribute__((noinline)) static int64_t find_by_text(Map *map, int64_t key) { return find_in(map, 1, key); }
__attribute__((noinline)) static int64_t find_by_number(Map *map, int64_t key) { return find_in(map, 0, key); }
__attribute__((noinline)) static int64_t find_by_tuple(Map *map, int64_t key) { return find_in(map, map->text_keys, key); }

int64_t rt_map_find(Map *map, int64_t key) {
    return map->text_keys == 1 ? find_by_text(map, key) : map->text_keys ? find_by_tuple(map, key) : find_by_number(map, key);
}

RARE static void no_key(Map *map, int64_t key, int line) {
    Text shown = map->text_keys == 1 ? rt_join(rt_join("\"", (Text)key), "\"") : key_text(map, key);
    rt_fail(rt_join(rt_join("there is no key ", shown), " in this map; .get(key, other) gives another value when it is missing"), line);
}

int64_t rt_map_get(Map *map, int64_t key, int line) {
    int64_t found = rt_map_find(map, key);
    if (found < 0) no_key(map, key, line);
    return map->entries[found].value;
}

int64_t rt_map_get_or(Map *map, int64_t key, int64_t otherwise) {
    int64_t found = rt_map_find(map, key);
    return found < 0 ? otherwise : map->entries[found].value;
}

/* Gives back whether the key was there. */
int64_t rt_map_remove(Map *map, int64_t key) {
    uint32_t place;
    int64_t found = find_entry(map, map->text_keys, key, hash_key(map->text_keys, key), &place);
    if (found < 0) return false;
    if (map->capacity > FEW) places_of(map)[place] = REMOVED;
    map->entries[found] = (Entry){0, 0};
    map->hashes[found] = 0;
    map->length--;
    return true;
}

Map *rt_map_copy(Map *map) {
    Map *result = rt_map(map->text_keys, map->pointers);
    for (int64_t i = 0; i < map->used; i++) {
        if (map->hashes[i]) rt_map_set(result, map->entries[i].key, map->entries[i].value);
    }
    return result;
}

int64_t rt_map_length(Map *map) {
    return map->length;
}

/* The next entry from i onwards, or -1. */
int64_t rt_map_next(Map *map, int64_t i) {
    while (i < (int64_t)map->used && !map->hashes[i]) i++;
    return i < (int64_t)map->used ? i : -1;
}

int64_t rt_map_key(Map *map, int64_t i) {
    return map->entries[i].key;
}

int64_t rt_map_value(Map *map, int64_t i) {
    return map->entries[i].value;
}

List *rt_map_keys(Map *map) {
    List *list = rt_list(map->length, map->text_keys ? REFERENCES : NUMBERS);
    for (uint32_t i = 0; i < map->used; i++) {
        if (!map->hashes[i]) continue;
        int64_t key = map->entries[i].key;
        if (list->kind == NUMBERS && key != (int)key) widen(list, key);
        if (list->kind == NUMBERS) ((int *)list->items)[list->length++] = (int)key;
        else slots(list)[list->length++] = key;
    }
    return list;
}

List *rt_map_values(Map *map, int64_t kind) {
    List *list = rt_list(map->length, kind);
    for (int64_t i = -1; (i = rt_map_next(map, i + 1)) >= 0;) append(list, map->entries[i].value);
    return list;
}

/* How often each item is in the list */
Map *rt_list_count(List *keys, int64_t text_keys) {
    Map *map = rt_map(text_keys, text_keys);
    for (int64_t i = 0; i < keys->length; i++) ++*rt_map_place(map, item_at(keys, i));
    return map;
}

/* The items of all the lists in one */
List *rt_list_flat(List *lists, int64_t kind) {
    List *result = rt_list(0, kind);
    for (int64_t i = 0; i < lists->length; i++) rt_list_add_all(result, (List *)item_at(lists, i));
    return result;
}

/* Lists of size items each; the last one can be shorter */
List *rt_list_chunks(List *list, int64_t size, int line) {
    if (size < 1) rt_fail("chunks needs a size of at least 1", line);
    List *result = rt_list(0, REFERENCES);
    int64_t length = rt_length(list);
    for (int64_t i = 0; i < length; i = size < length - i ? i + size : length) {
        rt_list_add(result, (int64_t)rt_list_slice(list, i, size < length - i ? i + size : length));
    }
    return result;
}

/* The item for each key. If two have the same key, it is the last one. */
Map *rt_list_by(List *list, List *keys, int64_t text_keys, int64_t pointers) {
    Map *map = rt_map(text_keys, pointers);
    for (int64_t i = 0; i < keys->length; i++) rt_map_set(map, item_at(keys, i), item_at(list, i));
    return map;
}

/* A list of the items for each key */
Map *rt_list_group(List *list, List *keys, int64_t text_keys) {
    Map *map = rt_map(text_keys, true);
    for (int64_t i = 0; i < keys->length; i++) {
        int64_t *group = rt_map_place(map, item_at(keys, i));
        if (!*group) *group = (int64_t)rt_list(0, (int64_t)list->kind);
        append((List *)*group, item_at(list, i));
    }
    return map;
}

/* The same keys with other values */
Map *rt_map_with(Map *map, List *values) {
    Map *result = rt_map(map->text_keys, map->text_keys || values->kind == REFERENCES);
    for (int64_t i = -1, j = 0; (i = rt_map_next(map, i + 1)) >= 0;) rt_map_set(result, map->entries[i].key, item_at(values, j++));
    return result;
}

/* A copy in the order of its keys, or with the largest values first */
Map *rt_map_sort(Map *map, int64_t by_value, int64_t kind, int64_t count) {
    List *keys = rt_map_keys(map);
    keys = rt_list_sort(keys, by_value ? rt_map_values(map, REFERENCES) : keys, by_value ? kind | BACKWARDS : kind);
    Map *result = rt_map(map->text_keys, map->pointers);
    for (int64_t i = 0; i < keys->length && i < count; i++) {
        rt_map_set(result, item_at(keys, i), map->entries[rt_map_find(map, item_at(keys, i))].value);
    }
    return result;
}

/* Lists and maps as text, such as [1, 2] or {"a": 1}. The type says how to read each item. */
static Text after_type(Text type) {
    int depth = 0;
    do {
        if (*type == '[' || *type == '{') depth++;
        if (*type == ']' || *type == '}') depth--;
        type++;
    } while (*type && (depth || (*type != ':' && *type != ']' && *type != '}')));
    return type;
}

static void show(List *parts, int64_t item, Text type);

/* Models: the type names one with @ before it, and the text after | in rt_show's type gives the fields of each,
   as a line "@Name<tab>field<tab>type<tab>field<tab>type". Each field takes 8 bytes, in that order. */
static Text model_shapes;
static int model_depth;
static int64_t model_stack[9];                    /* the items being shown, outside in */

static Text text_part(Text start, size_t length) {
    char *part = rt_alloc(length + 1, false);
    memcpy(part, start, length);
    part[length] = '\0';
    return part;
}

static bool is_name_letter(char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (unsigned char)c >= 0x80;
}

/* A model with cases has the line "@Shape<tab>#", then one for each case: "@Shape#0<tab>Circle<tab>radius<tab>float".
   The first place of such a value holds the number of its case. */
static Text case_line(Text type, size_t length, int64_t number) {
    char start[32];
    size_t size = write_int(start + 1, number) + 1;
    start[0] = '#';
    start[size++] = '\t';
    for (Text found = model_shapes; (found = strstr(found, "\n@")); found += 2)
        if (!strncmp(found + 2, type, length) && !strncmp(found + 2 + length, start, size)) return found + 2 + length + size;
    return NULL;
}

static void show_model(List *parts, int64_t item, Text type) {
    size_t length = 0;
    while (is_name_letter(type[length])) length++;
    if (!item) {
        rt_list_add(parts, (int64_t)"nothing");
        return;
    }
    Text found = model_shapes;
    while (found && (found = strstr(found, "\n@"))) {
        if (!strncmp(found + 2, type, length) && found[2 + length] == '\t') break;
        found += 2;
    }
    bool is_record = length > 2 && type[0] == '_' && type[1] == '_'; /* (distance = 0, node = "A") has no name */
    int64_t *slots = (int64_t *)item;
    bool has_cases = found && item && found[3 + length] == '#';
    Text at = found ? found + 3 + length : NULL;
    if (has_cases) {
        at = case_line(type, length, *slots++);
        size_t name = strcspn(at, "\t\n");
        rt_list_add(parts, (int64_t)text_part(at, name));
        at += name;
        if (*at++ != '\t') return; /* a case without fields */
    } else if (!is_record) {
        rt_list_add(parts, (int64_t)text_part(type, length));
    }
    bool shown_already = false;                     /* an item that holds itself */
    for (int i = 0; i < model_depth; i++) shown_already |= model_stack[i] == item;
    if (!found || shown_already || model_depth >= 9) {
        rt_list_add(parts, (int64_t)"(...)");
        return;
    }
    model_stack[model_depth++] = item;
    int64_t room[3];
    if (is_packed(item)) {
        int64_t tabs = 0;
        for (Text c = at; *c && *c != '\n'; c++) tabs += *c == '\t'; /* one before each type and one between fields */
        slots = unpack(item, (tabs + 1) / 2, room);
    }
    rt_list_add(parts, (int64_t)"(");
    for (int64_t j = 0; *at && *at != '\n'; j++) {
        Text name_end = strchr(at, '\t'), field_type = name_end + 1, type_end = field_type;
        while (*type_end && *type_end != '\t' && *type_end != '\n') type_end++;
        if (j) rt_list_add(parts, (int64_t)", ");
        if (*at > '9') { /* the values of a tuple have numbers for names */
            rt_list_add(parts, (int64_t)text_part(at, (size_t)(name_end - at)));
            rt_list_add(parts, (int64_t)" = ");
        }
        show(parts, *field_type == 'b' ? *(uint8_t *)&slots[j] : slots[j], field_type);
        at = *type_end == '\t' ? type_end + 1 : type_end;
    }
    rt_list_add(parts, (int64_t)")");
    model_depth--;
}

static void show(List *parts, int64_t item, Text type) {
    if (*type == '@') {
        show_model(parts, item, type + 1);
    } else if (*type == '[') {
        List *list = item ? (List *)item : empty_for(type);
        rt_list_add(parts, (int64_t)"[");
        for (int64_t i = 0; i < list->length; i++) {
            if (i) rt_list_add(parts, (int64_t)", ");
            show(parts, item_at(list, i), type + 1);
        }
        rt_list_add(parts, (int64_t)"]");
    } else if (*type == '{') {
        Map *map = item ? (Map *)item : empty_for(type);
        bool first = true;
        rt_list_add(parts, (int64_t)"{");
        for (int64_t i = -1; (i = rt_map_next(map, i + 1)) >= 0; first = false) {
            if (!first) rt_list_add(parts, (int64_t)", ");
            /* as it is written in Kurz: {name = "Ana", "full name" = "Ana K", 1 = "one"} */
            Text key = (Text)map->entries[i].key;
            bool is_word = type[1] == 't' && *key && !(*key >= '0' && *key <= '9');
            for (Text c = key; is_word && *c; c++) is_word = is_name_letter(*c);
            if (is_word) rt_list_add(parts, (int64_t)key);
            else show(parts, map->entries[i].key, type + 1);
            rt_list_add(parts, (int64_t)" = ");
            show(parts, map->entries[i].value, after_type(type + 1) + 2);
        }
        rt_list_add(parts, (int64_t)"}");
    } else if (*type == 't') {
        rt_list_add(parts, (int64_t)"\"");
        rt_list_add(parts, item);
        rt_list_add(parts, (int64_t)"\"");
    } else if (*type == 'f') {
        rt_list_add(parts, (int64_t)rt_dec_text(as_decimal(item)));
    } else if (*type == 'b') {
        rt_list_add(parts, (int64_t)(item ? "true" : "false"));
    } else {
        rt_list_add(parts, (int64_t)rt_int_text(item));
    }
}

Text rt_show(void *value, Text type) {
    model_shapes = strchr(type, '|');
    List *parts = rt_list(0, true);
    show(parts, (int64_t)value, type);
    return rt_list_join(parts, "");
}

/* Whether two lists, maps or models hold the same. Values that hold themselves are compared until a pair comes back:
   one earlier pair is remembered, and a later one takes its place each time the depth doubles. */
typedef struct Pair {
    int64_t a, b;
    int depth, next;
} Pair;

static bool same(int64_t a, int64_t b, Text type, Pair earlier);

/* The types of a model's fields, from model_shapes. The types are part of the program, so an answer stays right. */
typedef struct Fields {
    Text type, shapes;
    Text *types;
    int64_t count; /* -1: there is no such model, -2: it has cases */
    int64_t number; /* of the case, or -1 */
} Fields;

static Fields *fields_of(Text type, int64_t number) {
    static Fields found_before[64];
    Fields *fields = &found_before[((uintptr_t)type ^ (uintptr_t)type >> 6 ^ (uintptr_t)(number + 1) * 5) % 64];
    if (fields->type == type && fields->shapes == model_shapes && fields->number == number) return fields;
    size_t length = 0;
    while (is_name_letter(type[length])) length++;
    Text found = model_shapes;
    while (found && (found = strstr(found, "\n@"))) {
        if (!strncmp(found + 2, type, length) && found[2 + length] == '\t') break;
        found += 2;
    }
    free(fields->types);
    *fields = (Fields){type, model_shapes, NULL, !found ? -1 : number < 0 && found[3 + length] == '#' ? -2 : 0, number};
    if (fields->count) return fields;
    Text at = found + 3 + length;
    if (number >= 0) {
        at = case_line(type, length, number);
        at += strcspn(at, "\t\n");
        if (*at == '\t') at++;
    }
    Text end = at + strcspn(at, "\n");
    for (Text c = at; c < end; c++) fields->count += *c == '\t'; /* one before each type and one between fields */
    fields->count = (fields->count + 1) / 2;
    fields->types = malloc((size_t)(fields->count + 1) * sizeof *fields->types);
    if (!fields->types) out_of_memory();
    for (int64_t j = 0; j < fields->count; j++) {
        fields->types[j] = strchr(at, '\t') + 1;
        at = fields->types[j] + strcspn(fields->types[j], "\t\n") + 1;
    }
    return fields;
}

static bool same_model(int64_t a, int64_t b, Text type, Pair earlier) {
    Fields fields = *fields_of(type, -1); /* a copy, as another model can take its place */
    int64_t rooms[2][3], *first = unpack(a, fields.count, rooms[0]), *second = unpack(b, fields.count, rooms[1]);
    if (fields.count == -2) {
        if (*first != *second) return false;
        fields = *fields_of(type, *first);
        first++, second++;
    }
    if (fields.count < 0) return false;
    for (int64_t j = 0; j < fields.count; j++) {
        char kind = *fields.types[j];
        if (kind == 'b') {
            if (*(uint8_t *)&first[j] != *(uint8_t *)&second[j]) return false;
        } else if (kind == 'i') {
            if (first[j] != second[j]) return false;
        } else if (!same(first[j], second[j], fields.types[j], earlier)) {
            return false;
        }
    }
    return true;
}

static bool same(int64_t a, int64_t b, Text type, Pair earlier) {
    if (*type == 't') return a == b || compare_texts((Text)a, (Text)b) == 0;
    if (*type == 'f') return as_decimal(a) == as_decimal(b);
    if (*type != '@' && *type != '[' && *type != '{') return a == b;
    if (*type == '[' || *type == '{') { /* a field that was never used */
        if (!a) a = (int64_t)empty_for(type);
        if (!b) b = (int64_t)empty_for(type);
    }
    if (!a || !b) return a == b;
    if (a == earlier.a && b == earlier.b) return true;
    if (++earlier.depth == earlier.next) earlier = (Pair){a, b, earlier.depth, earlier.next * 2};
    if (*type == '@') return same_model(a, b, type + 1, earlier);
    if (*type == '[') {
        List *first = (List *)a, *second = (List *)b;
        if (first->length != second->length) return false;
        if (type[1] == 't') {
            for (int64_t i = 0; i < first->length; i++)
                if (!rt_equal((Text)item_at(first, i), (Text)item_at(second, i))) return false;
            return true;
        }
        if ((type[1] == 'i' || type[1] == 'b') && first->kind == second->kind)
            return !first->length || !memcmp(first->items, second->items, (size_t)first->length * width_of(first->kind));
        for (int64_t i = 0; i < first->length; i++)
            if (!same(item_at(first, i), item_at(second, i), type + 1, earlier)) return false;
        return true;
    }
    Map *first = (Map *)a, *second = (Map *)b; /* the order of the keys does not count */
    if (rt_map_length(first) != rt_map_length(second)) return false;
    for (int64_t i = -1; (i = rt_map_next(first, i + 1)) >= 0;) {
        uint32_t at;
        int64_t place = i, key = first->entries[i].key; /* most often the keys are in the same order */
        bool is_there = i < (int64_t)second->used && second->hashes[i] == first->hashes[i] && first->text_keys == second->text_keys && is_key(second, second->text_keys, i, key);
        if (!is_there) place = find_entry(second, second->text_keys, key, first->text_keys == second->text_keys ? first->hashes[i] : hash_key(second->text_keys, key), &at);
        if (place < 0 || !same(first->entries[i].value, second->entries[place].value, after_type(type + 1) + 2, earlier)) return false;
    }
    return true;
}

int64_t rt_same(int64_t a, int64_t b, Text type) {
    model_shapes = strchr(type, '|');
    return same(a, b, type, (Pair){0, 0, 0, 1});
}

/* The first item of the list that holds the same as this one, or -1 */
int64_t rt_list_find_same(List *list, int64_t item, Text type) {
    model_shapes = strchr(type, '|');
    for (int64_t i = 0; i < list->length; i++)
        if (same(item_at(list, i), item, type, (Pair){0, 0, 0, 1})) return i;
    return -1;
}

/* Each item as text. The type is int, float or bool. */
List *rt_list_texts(List *list, Text type) {
    List *result = rt_list(list->length, true);
    for (int64_t i = 0; i < list->length; i++) show(result, item_at(list, i), type);
    return result;
}

/* Output */
void rt_print(Text text) {
    fputs(text, stdout);
}

void rt_print_int(int64_t x) {
    char buffer[32];
    buffer[write_int(buffer, x)] = '\0';
    fputs(buffer, stdout);
}

void rt_print_format(Text format, double x) {
    fputs(rt_format(format, x), stdout);
}

void rt_print_dec(double x) {
    char buffer[40];
    write_dec(buffer, sizeof buffer, x);
    fputs(buffer, stdout);
}

void rt_exit(int64_t code) {
    if (test_name) test_failed("the program ended with exit", 0);
    if (end_sending) end_sending();
    if (end_screen) end_screen();
    fflush(stdout);
    _Exit((int)code);
}

void rt_exit_message(Text message) {
    if (test_name) test_failed(message, 0);
    if (end_sending) end_sending();
    if (end_screen) end_screen();
    fflush(stdout);
    fputs(message, stderr);
    fputs("\n", stderr);
    _Exit(1);
}

void rt_warn(Text message) {
    fflush(stdout);
    fputs(message, stderr);
    fputs("\n", stderr);
}

/* Input */
Text rt_ask(Text prompt, int line) {
    size_t size = 64, length = 0;
    char *answer = malloc(size);
    int c;
    fputs(prompt, stdout);
    fflush(stdout);
    while (answer && (c = getchar()) != EOF && c != '\n') {
        if (length + 1 == size) answer = realloc(answer, size *= 2);
        if (answer) answer[length++] = (char)c;
    }
    if (!answer) out_of_memory();
    if (c == EOF && length == 0) rt_fail("the input ended before an answer was given", line);
    if (length && answer[length - 1] == '\r') length--;
    Text result = copy_part(answer, length);
    free(answer);
    return result;
}

int64_t rt_ask_number(Text prompt, int line) {
    for (;;) {
        Text answer = rt_ask(prompt, line);
        char *end;
        errno = 0;
        long long number = strtoll(answer, &end, 10);
        if (end != answer && errno == 0 && end[strspn(end, " \t")] == '\0') return number;
        puts("Please enter a whole number");
    }
}

/* Files, program inputs and other programs */
#ifdef _WIN32
static wchar_t *wide(Text text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *result = rt_alloc((size_t)size * sizeof *result, false);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, result, size);
    return result;
}
#endif

static FILE *open_file(Text path, Text mode) {
#ifdef _WIN32
    return _wfopen(wide(path), wide(mode));
#else
    return fopen(path, mode);
#endif
}

/* A folder is not a file. On Linux and Mac, a folder could be opened like one. */
int64_t rt_file_exists(Text path) {
#ifndef _WIN32
    struct stat details;
    if (stat(path, &details) || S_ISDIR(details.st_mode)) return false;
#endif
    FILE *file = open_file(path, "rb");
    if (file) fclose(file);
    return file != NULL;
}

Text rt_read(Text path, int line) {
    FILE *file = open_file(path, "rb");
    if (!file) rt_fail(rt_join("cannot read ", path), line);
    size_t size = 4096, length = 0, count;
    /* nearly always the size is known, and the text can be read to where it stays */
    long known_size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    if (known_size > 0) {
        rewind(file);
        char *text = rt_alloc((size_t)known_size + 1, false);
        length = fread(text, 1, (size_t)known_size, file);
        text[length] = '\0';
        if (length == (size_t)known_size && fgetc(file) == EOF) {
            fclose(file);
            if (length >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) memmove(text, text + 3, (length -= 3) + 1);
            if (strlen(text) != length) rt_fail(rt_join(path, " is not a text file"), line);
            return text;
        }
        length = 0;
    }
    rewind(file);
    char *data = malloc(size);
    while (data && (count = fread(data + length, 1, size - length, file)) > 0) {
        length += count;
        if (length == size) data = realloc(data, size *= 2);
    }
    if (!data) out_of_memory();
    fclose(file);
    size_t start = length >= 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    Text result = copy_part(data + start, length - start);
    free(data);
    if (strlen(result) != length - start) rt_fail(rt_join(path, " is not a text file"), line);
    return result;
}

/* read(path, other): other if there is no such file */
Text rt_read_or(Text path, Text other, int line) {
    return rt_file_exists(path) ? rt_read(path, line) : other;
}

/* One cell of a CSV file. Moves the text to the comma or line end after it. */
static Text csv_cell(Text *text) {
    Text from = *text;
    if (*from != '"') {
        size_t length = strcspn(from, ",\n");
        *text = from + length;
        if (length && from[length] != ',' && from[length - 1] == '\r') length--;
        return copy_part(from, length);
    }
    Text close = ++from;
    while (*close && (*close != '"' || close[1] == '"')) close += *close == '"' ? 2 : 1;
    char *cell = rt_alloc(close - from + 1, false), *end = cell;
    for (; from < close; from += *from == '"' ? 2 : 1) *end++ = *from;
    *end = '\0';
    *text = close + strcspn(close, ",\n");
    return cell;
}

/* A CSV file as a list of maps. The first line holds the names of the columns. */
List *rt_read_csv(Text path, int line) {
    Text text = rt_read(path, line);
    List *rows = rt_list(0, true), *names = NULL;
    while (*text) {
        List *cells = rt_list(0, true);
        rt_list_add(cells, (int64_t)csv_cell(&text));
        while (*text == ',') {
            text++;
            rt_list_add(cells, (int64_t)csv_cell(&text));
        }
        if (*text) text++;
        if (cells->length == 1 && !*(Text)item_at(cells, 0)) continue; /* an empty line */
        if (!names) {
            names = cells;
            continue;
        }
        if (cells->length > names->length) {
            rt_fail(rt_join(path, " has a row with more values than there are columns"), line);
        }
        Map *row = rt_map(true, true);
        for (int64_t i = 0; i < names->length; i++) {
            rt_map_set(row, item_at(names, i), i < cells->length ? item_at(cells, i) : (int64_t)"");
        }
        rt_list_add(rows, (int64_t)row);
    }
    return rows;
}

static void write_or_fail(Text path, Text text, Text how, int line) {
    FILE *file = open_file(path, how);
    size_t length = strlen(text);
    bool written = file && fwrite(text, 1, length, file) == length;
    if (file && fclose(file)) written = false;
    if (!written) rt_fail(rt_join("cannot write ", path), line);
}

void rt_write(Text path, Text text, int line) {
    write_or_fail(path, text, "wb", line);
}

/* Puts text at the end of a file, which is made if it is missing */
void rt_append(Text path, Text text, int line) {
    write_or_fail(path, text, "ab", line);
}

/* A file as a list of numbers from 0 to 255, for pictures, sounds and other files that are not text */
List *rt_read_bytes(Text path, int line) {
    FILE *file = open_file(path, "rb");
    if (!file) rt_fail(rt_join("cannot read ", path), line);
    List *bytes = rt_list(4096, BYTES);
    size_t count;
    while ((count = fread((char *)bytes->items + bytes->length, 1, bytes->capacity - bytes->length, file)) > 0) {
        bytes->length += (Count)count;
        if (bytes->length == bytes->capacity) grow(bytes);
    }
    fclose(file);
    return bytes;
}

/* read_bytes(path, start, count): count bytes from start on, or fewer at the end of the file. The rest is not read. */
List *rt_read_some_bytes(Text path, int64_t start, int64_t count, int line) {
    if (start < 0 || count < 0) rt_fail(rt_join("read_bytes needs a start and a count that are not below 0, not ", rt_int_text(start < 0 ? start : count)), line);
    FILE *file = open_file(path, "rb");
    if (!file) rt_fail(rt_join("cannot read ", path), line);
#ifdef _WIN32
    bool failed = _fseeki64(file, 0, SEEK_END) != 0;
    int64_t size = failed ? 0 : _ftelli64(file);
#else
    bool failed = fseeko(file, 0, SEEK_END) != 0;
    int64_t size = failed ? 0 : (int64_t)ftello(file);
#endif
    if (failed || size < 0) {
        fclose(file);
        rt_fail(rt_join("only a part of a file can be read, which this is not: ", path), line);
    }
    int64_t left = start < size ? size - start : 0;
    if (count > left) count = left;
    List *bytes = rt_list(count, BYTES);
#ifdef _WIN32
    _fseeki64(file, start, SEEK_SET);
#else
    fseeko(file, (off_t)start, SEEK_SET);
#endif
    if (count) bytes->length = (Count)fread(bytes->items, 1, (size_t)count, file);
    fclose(file);
    return bytes;
}

void rt_write_bytes(Text path, List *bytes, int line) {
    unsigned char *data = malloc(bytes->length ? (size_t)bytes->length : 1);
    if (!data) out_of_memory();
    for (int64_t i = 0; i < bytes->length; i++) {
        int64_t byte = item_at(bytes, i);
        if (byte < 0 || byte > 255) {
            free(data);
            rt_fail(rt_join(rt_join("a byte is a number from 0 to 255, not ", rt_int_text(byte)),
                            rt_join(" at position ", rt_int_text(i))), line);
        }
        data[i] = (unsigned char)byte;
    }
    FILE *file = open_file(path, "wb");
    bool written = file && fwrite(data, 1, (size_t)bytes->length, file) == (size_t)bytes->length;
    if (file && fclose(file)) written = false;
    free(data);
    if (!written) rt_fail(rt_join("cannot write ", path), line);
}

/* These give back whether they worked. */
int64_t rt_delete_file(Text path) {
#ifdef _WIN32
    return DeleteFileW(wide(path)) != 0;
#else
    return unlink(path) == 0;
#endif
}

int64_t rt_move_file(Text from, Text to) {
#ifdef _WIN32
    return MoveFileExW(wide(from), wide(to), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(from, to) == 0;
#endif
}

int64_t rt_make_folder(Text path) {
#ifdef _WIN32
    return CreateDirectoryW(wide(path), NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
#else
    return mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(const Text *)a, *(const Text *)b);
}

static void add_name(List *names, Text name, bool is_folder) {
    if (!strcmp(name, ".") || !strcmp(name, "..")) return;
    append(names, (int64_t)(is_folder ? rt_join(name, "/") : rt_copy(name)));
}

/* The names in a folder in the order of the alphabet. Those of folders end with a slash. */
List *rt_list_files(Text path, int line) {
    List *names = rt_list(8, REFERENCES);
#ifdef _WIN32
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(wide(rt_join(*path ? path : ".", "/*")), &found);
    if (search == INVALID_HANDLE_VALUE) rt_fail(rt_join("cannot find the folder ", path), line);
    do {
        char name[MAX_PATH * 3 + 1];
        if (WideCharToMultiByte(CP_UTF8, 0, found.cFileName, -1, name, sizeof name, NULL, NULL)) add_name(names, name, found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    } while (FindNextFileW(search, &found));
    FindClose(search);
#else
    DIR *folder = opendir(*path ? path : ".");
    if (!folder) rt_fail(rt_join("cannot find the folder ", path), line);
    for (struct dirent *entry; (entry = readdir(folder));) {
        struct stat details;
        bool is_folder = !fstatat(dirfd(folder), entry->d_name, &details, 0) && S_ISDIR(details.st_mode);
        add_name(names, entry->d_name, is_folder);
    }
    closedir(folder);
#endif
    qsort(names->items, (size_t)names->length, sizeof(Text), compare_names);
    return names;
}

static int argument_count;
static char **argument_values;

void rt_start_arguments(int count, char **values) {
    argument_count = count;
    argument_values = values;
}

/* Tests. Each one runs in its own thread, so a test that fails can stop without ending the others. */
enum { TEST_STACK = 64 * 1024 * 1024 };
typedef void Test(void);
static int64_t passed, failed;

#ifdef _WIN32
static void end_test(void) {
    ExitThread(0);
}
#else
static int test_pipe[2];

/* Tells the main thread to go on. A test that failed stays where it is until the program ends. */
static void end_test(void) {
    if (write(test_pipe[1], "", 1) != 1) _Exit(1);
    for (;;) pause();
}
#endif

RARE static void test_failed(Text message, int line) {
    fputs("FAILED  ", stdout);
    fputs(test_name, stdout);
    if (line) {
        char place[300];
        write_place(place, sizeof place, line);
        fputs(strncmp(place, " on ", 4) ? " " : ", ", stdout);
        fputs(place + (strncmp(place, " on ", 4) ? 1 : 4), stdout);
    }
    fputs(": ", stdout);
    fputs(message, stdout);
    fputs("\n", stdout);
    fflush(stdout);
    failed++;
    end_test();
    _Exit(1);
}

#ifdef _WIN32
static DWORD WINAPI start_test(void *test) {
#else
static void *start_test(void *test) {
#endif
    find_stack();
    ((Test *)test)();
    fputs("passed  ", stdout);
    fputs(test_name, stdout);
    fputs("\n", stdout);
    fflush(stdout);
    passed++;
    end_test();
    return 0;
}

void rt_test(Text name, Test *test) {
    char *base = stack_base;
    test_name = name;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, TEST_STACK, start_test, (void *)test, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!thread) out_of_memory();
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    char done;
    pthread_attr_t settings;
    pthread_t thread;
    pthread_attr_init(&settings);
    pthread_attr_setstacksize(&settings, TEST_STACK);
    if (pipe(test_pipe) || pthread_create(&thread, &settings, start_test, (void *)test)) out_of_memory();
    while (read(test_pipe[0], &done, 1) != 1) {}
    close(test_pipe[0]);
    close(test_pipe[1]);
#endif
    test_name = NULL;
    trying = NULL;
    stack_base = base;
}

/* Shows the totals. Gives back the exit code. */
int rt_tests_end(void) {
    char line[80];
    write_text(line, sizeof line, "%" PRId64 " passed, %" PRId64 " failed\n", passed, failed);
    fputs(line, stdout);
    fflush(stdout);
    return failed != 0;
}

/* Starts a built program. Functions that call themselves many times need a large stack: on Windows that is a
   setting of the program file, and elsewhere the program runs in a thread that has one. */
typedef int Start(int count, char **values);

#ifndef _WIN32
typedef struct Launch {
    Start *start;
    int count;
    char **values;
    int result;
} Launch;

#ifdef __APPLE__
/* On a Mac, only the first thread may show windows. The program is in another one, so the first one waits for work from
   C files, which find it through KURZ_FIRST_THREAD: the number of the process, and where this is in memory. */
static struct {
    void (*work)(void *);                /* the C file sets work and input under lock, signals changed, and waits until work is NULL */
    void *input;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool has_ended;
} first_thread = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};

static void offer_first_thread(void) {
    char place[64];
    write_text(place, sizeof place, "%d:%p", (int)getpid(), (void *)&first_thread);
    setenv("KURZ_FIRST_THREAD", place, 1);
}

static void work_until_end(void) {
    pthread_mutex_lock(&first_thread.lock);
    while (!first_thread.has_ended) {
        if (first_thread.work) {
            pthread_mutex_unlock(&first_thread.lock);
            first_thread.work(first_thread.input);
            pthread_mutex_lock(&first_thread.lock);
            first_thread.work = NULL;
            pthread_cond_broadcast(&first_thread.changed);
        } else pthread_cond_wait(&first_thread.changed, &first_thread.lock);
    }
    pthread_mutex_unlock(&first_thread.lock);
}
#endif

static void *launch(void *data) {
    Launch *launch = data;
    launch->result = launch->start(launch->count, launch->values);
#ifdef __APPLE__
    pthread_mutex_lock(&first_thread.lock);
    first_thread.has_ended = true;
    pthread_cond_broadcast(&first_thread.changed);
    pthread_mutex_unlock(&first_thread.lock);
#endif
    return NULL;
}
#endif

#ifdef _WIN32
/* The C library splits the command line too. CommandLineToArgvW would load shell32, which takes 10 ms at every start. */
__declspec(dllimport) int _configure_wide_argv(int mode);
__declspec(dllimport) int *__p___argc(void);
__declspec(dllimport) wchar_t ***__p___wargv(void);
#endif

int rt_main(int count, char **values, Start *start) {
#ifdef _WIN32
    _configure_wide_argv(1);
    count = *__p___argc();
    wchar_t **parts = *__p___wargv();
    values = malloc((size_t)count * sizeof *values);
    for (int i = 0; i < count; i++) {
        int size = WideCharToMultiByte(CP_UTF8, 0, parts[i], -1, NULL, 0, NULL, NULL);
        values[i] = malloc((size_t)size);
        WideCharToMultiByte(CP_UTF8, 0, parts[i], -1, values[i], size, NULL, NULL);
    }
    return start(count - 1, values + 1);
#else
    Launch program = {start, count - 1, values + 1, 1};
    pthread_attr_t settings;
    pthread_t thread;
    pthread_attr_init(&settings);
    pthread_attr_setstacksize(&settings, 255 * 1024 * 1024);
#ifdef __APPLE__
    offer_first_thread();
#endif
    if (pthread_create(&thread, &settings, launch, &program)) return start(program.count, program.values);
#ifdef __APPLE__
    work_until_end();
#endif
    pthread_join(thread, NULL);
    return program.result;
#endif
}

List *rt_arguments(void) {
    List *list = rt_list(argument_count, true);
    for (int i = 0; i < argument_count; i++) rt_list_add(list, (int64_t)rt_copy(argument_values[i]));
    return list;
}

typedef struct Program {
#ifdef _WIN32
    HANDLE process;
#else
    pid_t process;
#endif
} Program;

/* Starts another program, and gives whether that worked. The input and output can be files; the output file also gets
   the error messages. */
static bool start_program(List *command, Text input, Text output, Program *program) {
    fflush(stdout);
#ifdef _WIN32
    Text line = "";
    for (int64_t i = 0; i < command->length; i++) {
        Text part = (Text)item_at(command, i);
        if (!*part || strpbrk(part, " \t\"")) part = rt_join(rt_join("\"", rt_replace(part, "\"", "\\\"")), "\"");
        line = rt_join(rt_join(line, i ? " " : ""), part);
    }
    STARTUPINFOW start = {.cb = sizeof start};
    PROCESS_INFORMATION process;
    if (output) {
        SECURITY_ATTRIBUTES shared = {sizeof shared, NULL, TRUE};
        start.dwFlags = STARTF_USESTDHANDLES;
        start.hStdInput = CreateFileW(wide(*input ? input : "NUL"), GENERIC_READ, FILE_SHARE_READ, &shared,
                                      OPEN_EXISTING, 0, NULL);
        start.hStdOutput = start.hStdError = CreateFileW(wide(output), GENERIC_WRITE, FILE_SHARE_READ, &shared,
                                                         CREATE_ALWAYS, 0, NULL);
    }
    bool started = CreateProcessW(NULL, wide(line), NULL, NULL, TRUE, 0, NULL, NULL, &start, &process);
    if (output) {
        CloseHandle(start.hStdInput);
        CloseHandle(start.hStdOutput);
    }
    if (!started) return false;
    CloseHandle(process.hThread);
    program->process = process.hProcess;
    return true;
#else
    char **values = rt_alloc((size_t)(command->length + 1) * sizeof *values, true);
    for (int64_t i = 0; i < command->length; i++) values[i] = (char *)item_at(command, i);
    pid_t child = fork();
    if (child == 0) {
        if (output && (!freopen(*input ? input : "/dev/null", "rb", stdin) || !freopen(output, "wb", stdout))) _exit(127);
        if (output) dup2(STDOUT_FILENO, STDERR_FILENO);
        execvp(values[0], values);
        _exit(127);
    }
    program->process = child;
    return child > 0;
#endif
}

/* Whether a program has ended, and then its exit code, or -1 if it could not run. waits: until it has */
static bool has_ended(Program *program, bool waits, int64_t *code) {
#ifdef _WIN32
    if (WaitForSingleObject(program->process, waits ? INFINITE : 0) == WAIT_TIMEOUT) return false;
    DWORD result = 1;
    GetExitCodeProcess(program->process, &result);
    CloseHandle(program->process);
    *code = result;
#else
    int status;
    pid_t ended = waitpid(program->process, &status, waits ? 0 : WNOHANG);
    if (!ended) return false;
    *code = ended < 0 || !WIFEXITED(status) || WEXITSTATUS(status) == 127 ? -1 : WEXITSTATUS(status);
#endif
    return true;
}

/* Runs another program, waits for it and gives back its exit code, or -1 if it cannot start */
static int64_t run_program(List *command, Text input, Text output) {
    Program program;
    int64_t code = -1;
    if (start_program(command, input, output, &program)) has_ended(&program, true, &code);
    return code;
}

int64_t rt_run_program(List *command) {
    return run_program(command, NULL, NULL);
}

int64_t rt_run_with_files(List *command, Text input, Text output) {
    return run_program(command, input, output);
}

/* Random numbers for games, not for passwords or security. */
uint64_t rt_random_bits(void) {
    static uint64_t state;
    if (!state) {
        struct timespec now;
        timespec_get(&now, TIME_UTC);
        state = ((uint64_t)now.tv_sec << 30) ^ (uint64_t)now.tv_nsec ^ (uint64_t)(uintptr_t)&now;
    }
    uint64_t z = (state += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

int64_t rt_random(int64_t low, int64_t high, int line) {
    if (low > high) rt_fail("random needs the smaller number first", line);
    uint64_t count = (uint64_t)high - (uint64_t)low + 1;
    if (count == 0) return (int64_t)rt_random_bits();
    uint64_t limit = UINT64_MAX - UINT64_MAX % count, bits;
    do bits = rt_random_bits(); while (bits >= limit);
    return (int64_t)((uint64_t)low + bits % count);
}

/* The date and time on the computer's clock: year, month, day, hour, minute, second and millisecond. The library in
   lib/time.kurz does the rest. */
List *rt_local_now(void) {
    int64_t parts[7];
#ifdef _WIN32
    SYSTEMTIME now;
    GetLocalTime(&now);
    parts[0] = now.wYear, parts[1] = now.wMonth, parts[2] = now.wDay, parts[3] = now.wHour;
    parts[4] = now.wMinute, parts[5] = now.wSecond, parts[6] = now.wMilliseconds;
#else
    struct timespec now;
    struct tm local;
    timespec_get(&now, TIME_UTC);
    localtime_r(&now.tv_sec, &local);
    parts[0] = local.tm_year + 1900, parts[1] = local.tm_mon + 1, parts[2] = local.tm_mday, parts[3] = local.tm_hour;
    parts[4] = local.tm_min, parts[5] = local.tm_sec, parts[6] = now.tv_nsec / 1000000;
#endif
    List *list = rt_list(7, false);
    for (int i = 0; i < 7; i++) rt_list_add(list, parts[i]);
    return list;
}

/* Seconds since 1 January 1970 at 00:00 in UTC */
int64_t rt_unix_now(void) {
#ifdef _WIN32
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return (int64_t)(((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000000) - 11644473600;
#else
    return (int64_t)time(NULL);
#endif
}

/* How many seconds the clocks in a time zone, such as Europe/Oslo, are ahead of UTC at a moment in UTC. "" is the
   computer's own time zone. Windows has the zones in icu.dll, and other systems have a file for each. */
int64_t rt_zone_offset(Text zone, int64_t moment, int line) {
    if (!strcmp(zone, "UTC")) return 0;
#ifdef _WIN32
    static void *(*open)(const wchar_t *, int32_t, const char *, int, int *);
    static void (*set)(void *, double, int *);
    static int32_t (*get)(void *, int, int *);
    static void (*shut)(void *);
    static int32_t (*official)(const wchar_t *, int32_t, wchar_t *, int32_t, int8_t *, int *);
    if (!open) {
        HMODULE library = LoadLibraryExW(L"icu.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) rt_fail("time zones need Windows 10 from 2019 or newer", line);
        set = (void (*)(void *, double, int *))(void *)GetProcAddress(library, "ucal_setMillis");
        get = (int32_t(*)(void *, int, int *))(void *)GetProcAddress(library, "ucal_get");
        shut = (void (*)(void *))(void *)GetProcAddress(library, "ucal_close");
        official = (int32_t(*)(const wchar_t *, int32_t, wchar_t *, int32_t, int8_t *, int *))(void *)GetProcAddress(library, "ucal_getCanonicalTimeZoneID");
        open = (void *(*)(const wchar_t *, int32_t, const char *, int, int *))(void *)GetProcAddress(library, "ucal_open");
    }
    int problem = 0;
    int8_t known = 1;
    wchar_t *name = *zone ? wide(zone) : NULL, found[128];
    if (name) official(name, -1, found, 128, &known, &problem);
    void *calendar = problem > 0 || !known ? NULL : open(name, -1, "en", 0, &problem);
    if (calendar && problem <= 0) {
        set(calendar, (double)moment * 1000, &problem);
        int64_t offset = ((int64_t)get(calendar, 15 /* the zone */, &problem) + get(calendar, 16 /* summer time */, &problem)) / 1000;
        shut(calendar);
        if (problem <= 0) return offset;
    }
#else
    static const char *const FOLDERS[] = {"/usr/share/zoneinfo/", "/usr/share/lib/zoneinfo/", "/etc/zoneinfo/"};
    bool known = !*zone;
    for (int i = 0; i < 3 && !known && *zone != '/' && !strstr(zone, ".."); i++) {
        char start[4] = "";
        FILE *file = fopen(rt_join(FOLDERS[i], zone), "rb");
        known = file && fread(start, 1, 4, file) == 4 && !memcmp(start, "TZif", 4);
        if (file) fclose(file);
    }
    if (known) {
        Text before = getenv("TZ");
        struct tm local;
        time_t at = (time_t)moment;
        if (before) before = rt_copy(before);
        if (*zone) setenv("TZ", rt_join(":", zone), 1);
        tzset();
        bool worked = localtime_r(&at, &local) != NULL;
        if (*zone) {
            if (before) setenv("TZ", before, 1);
            else unsetenv("TZ");
            tzset();
        }
        if (worked) return (int64_t)local.tm_gmtoff;
    }
#endif
    rt_fail(rt_join(rt_join("there is no time zone \"", zone), "\"; use a name such as Europe/Oslo or UTC"), line);
}

/* Maths, for lib/math.kurz */
double rt_sqrt(double x, int line) {
    if (x < 0) rt_fail(rt_join("sqrt needs a number that is not below zero, not ", rt_dec_text(x)), line);
    return sqrt(x);
}

double rt_log(double x, int line) {
    if (!(x > 0)) rt_fail(rt_join("log needs a number above zero, not ", rt_dec_text(x)), line);
    return log(x);
}

/* pow takes many times as long as a multiplication, and squares and cubes are what most programs need. */
double rt_power(double x, double y) {
    if (y == 2) return x * x;
    if (y == 3) return x * x * x;
    return pow(x, y);
}
double rt_exp(double x) { return exp(x); }
double rt_sin(double x) { return sin(x); }
double rt_cos(double x) { return cos(x); }
double rt_tan(double x) { return tan(x); }

/* A decimal as a whole number, after round, floor or ceil */
static int64_t whole_number(double x, int line) {
    if (!(x >= -9.2e18 && x <= 9.2e18)) rt_fail(rt_join(rt_dec_text(x), " is too large for a whole number"), line);
    return (int64_t)x;
}

/* round(x, 2), with the same digits as {x:.2f}. Below 0 it rounds to tens, hundreds and so on. */
double rt_round_to(double x, int64_t places) {
    if (!__builtin_isfinite(x) || places > 15) return x;
    if (places == 0) return round(x);
    if (places < 0) {
        double unit = pow(10, (double)-places);
        return round(x / unit) * unit;
    }
    uint64_t units;
    if (count_units(x, places, &units) && units < (uint64_t)1 << 53) return __builtin_copysign((double)units / (double)tens[places], x);
    char digits[400];
    write_text(digits, sizeof digits, "%.*f", (int)places, x);
    return strtod(digits, NULL);
}

int64_t rt_round(double x, int line) { return whole_number(round(x), line); }
int64_t rt_floor(double x, int line) { return whole_number(floor(x), line); }
int64_t rt_ceil(double x, int line) { return whole_number(ceil(x), line); }

/* Settings from outside the program, such as keys for other services: "" if it is not set. For lib/system.kurz */
Text rt_environment(Text name) {
#ifdef _WIN32
    wchar_t *value = _wgetenv(wide(name));
    if (!value) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, value, -1, NULL, 0, NULL, NULL);
    char *result = rt_alloc((size_t)size, false);
    WideCharToMultiByte(CP_UTF8, 0, value, -1, result, size, NULL, NULL);
    return result;
#else
    Text value = getenv(name);
    return value ? rt_copy(value) : "";
#endif
}

/* A clock that only goes forward, for measuring how long something takes */
double rt_seconds(void) {
#ifdef _WIN32
    LARGE_INTEGER often, count;
    QueryPerformanceFrequency(&often);
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)often.QuadPart;
#else
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
#endif
}

void rt_wait(double seconds, int line) {
    if (!(seconds >= 0 && seconds < 1e9)) rt_fail(rt_join("wait needs a number of seconds that is not below zero, not ", rt_dec_text(seconds)), line);
#ifdef _WIN32
    Sleep((DWORD)(seconds * 1000));
#else
    struct timespec left = {(time_t)seconds, (long)((seconds - (double)(time_t)seconds) * 1e9)};
    while (nanosleep(&left, &left) && errno == EINTR) {}
#endif
}

/* The terminal as a screen, for lib/screen.kurz. A program draws a whole picture into cells; when it waits for a key,
   only the cells that changed since the last picture are written. leave_screen gives the terminal back, however the
   program ends. */
typedef struct Square {
    char text[16];             /* one character with its accents, or "" for the right half of a wide one */
    uint32_t color, behind;    /* 0: as the terminal has it, 1 to 256: one of its colors, above: PLAIN | red green blue */
    uint32_t looks;            /* bold and so on, a bit for each */
} Square;

#define PLAIN 0x1000000u
static struct {
    Square *now, *shown;
    int width, height, old_width, old_height;
    bool is_open, is_test, wants_mouse, has_mouse, has_cursor;
    int mouse_x, mouse_y, cursor_x, cursor_y;
    Text keys;                 /* of a test, with spaces between them */
    char *out;
    size_t length, room;
#ifdef _WIN32
    DWORD old_in, old_out;
    WCHAR high;
#else
    struct termios old;
    unsigned char bytes[64];
    int count;
#endif
} screen;

static void screen_out(Text text, size_t length) {
    if (screen.length + length > screen.room) {
        screen.room = (screen.length + length) * 2 + 4096;
        screen.out = realloc(screen.out, screen.room);
        if (!screen.out) _Exit(1);
    }
    memcpy(screen.out + screen.length, text, length);
    screen.length += length;
}

static void screen_say(Text text) {
    screen_out(text, strlen(text));
}

static void screen_send(void) {
#ifdef _WIN32
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    for (size_t done = 0; done < screen.length;) {
        DWORD wrote = 0;
        if (!WriteFile(out, screen.out + done, (DWORD)(screen.length - done), &wrote, NULL) || !wrote) break;
        done += wrote;
    }
#else
    for (size_t done = 0; done < screen.length;) {
        ssize_t wrote = write(1, screen.out + done, screen.length - done);
        if (wrote < 0 && errno == EINTR) continue;
        if (wrote <= 0) break;
        done += (size_t)wrote;
    }
#endif
    screen.length = 0;
}

/* The keys that are held. Windows says when a key goes up, and so do terminals with the keyboard protocol of Kitty.
   In others a key counts as held for a moment after it came, which its repeats make longer. */
typedef struct {
    int code;                  /* of the key on the keyboard, 0: free */
    char name[16];
    double until;              /* below 0: until it goes up */
} HeldKey;
static struct {
    HeldKey keys[32];
    bool wanted, asked, is_told; /* is_told: the terminal says when keys go up */
} held;

static void release_key(int code) {
    for (int i = 0; i < 32; i++)
        if (held.keys[i].code == code) held.keys[i].code = 0;
}

static void hold_key(int code, Text name, double until) {
    if (strlen(name) >= sizeof held.keys[0].name) return;
    release_key(code);
    for (int i = 0; i < 32; i++)
        if (!held.keys[i].code) {
            held.keys[i].code = code;
            held.keys[i].until = until;
            strcpy(held.keys[i].name, name);
            return;
        }
}

static void release_all(void) {
    memset(held.keys, 0, sizeof held.keys);
}

static void leave_screen(void) {
    if (!screen.is_open) return;
    release_all();
    screen.is_open = false;
    if (screen.is_test) return;
    screen.length = 0;
    if (screen.has_mouse) screen_say("\x1b[?1006l\x1b[?1000l");
    if (held.asked) screen_say("\x1b[<u\x1b[?1004l");
    held.asked = held.is_told = false;
    screen_say("\x1b[0m\x1b[?25h\x1b[?1049l");
    screen_send();
    screen.has_mouse = false;
#ifdef _WIN32
    SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), screen.old_in);
    SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), screen.old_out);
#else
    tcsetattr(0, TCSAFLUSH, &screen.old);
#endif
    fflush(stdout);
}

#ifndef _WIN32
static void screen_stopped(int number) {
    leave_screen();
    _Exit(128 + number);
}
#endif

static void screen_resize(int width, int height) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (width > 2000) width = 2000;
    if (height > 1000) height = 1000;
    if (screen.now && width == screen.width && height == screen.height) return;
    size_t count = (size_t)width * (size_t)height;
    free(screen.now);
    free(screen.shown);
    screen.now = calloc(count, sizeof(Square));
    screen.shown = calloc(count, sizeof(Square));
    if (!screen.now || !screen.shown) rt_fail("there is not enough memory for the screen", 0);
    screen.width = width;
    screen.height = height;
    screen.old_width = 0;       /* everything has to be written again */
}

static void screen_measure(int *width, int *height) {
    *width = screen.width;
    *height = screen.height;
    if (screen.is_test) return;
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        *width = info.srWindow.Right - info.srWindow.Left + 1;
        *height = info.srWindow.Bottom - info.srWindow.Top + 1;
    }
#else
    struct winsize size;
    if (!ioctl(1, TIOCGWINSZ, &size) && size.ws_col && size.ws_row) {
        *width = size.ws_col;
        *height = size.ws_row;
    }
#endif
    if (*width < 1) *width = 80;
    if (*height < 1) *height = 24;
}

void rt_screen_fill(int64_t x, int64_t y, int64_t width, int64_t height, Text look, int line);

/* Starts a new, empty picture, and opens the screen if it is not open yet */
void rt_screen_start(int line) {
    if (!screen.is_open) {
        fflush(stdout);
#ifdef _WIN32
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!GetConsoleMode(in, &screen.old_in) || !GetConsoleMode(out, &screen.old_out)) rt_fail("screen() needs a terminal: run the program in one, without sending its output elsewhere", line);
        SetConsoleMode(out, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | 0x0004 /* colors and places */ | 0x0008 /* no new line after the last column */);
        SetConsoleMode(in, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
#else
        if (!isatty(0) || !isatty(1) || tcgetattr(0, &screen.old)) rt_fail("screen() needs a terminal: run the program in one, without sending its output elsewhere", line);
        struct termios raw = screen.old;
        raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
        raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        tcsetattr(0, TCSAFLUSH, &raw);
        signal(SIGTERM, screen_stopped);
        signal(SIGHUP, screen_stopped);
#endif
        static char waiting[1 << 16];
        setvbuf(stdout, waiting, _IOFBF, sizeof waiting);    /* what the program prints meanwhile is shown afterwards */
        screen.is_open = true;
        screen.is_test = false;
        end_screen = leave_screen;
        screen.old_width = 0;
        screen_say("\x1b[?1049h\x1b[?25l\x1b[2J");
    }
    int width, height;
    screen_measure(&width, &height);
    screen_resize(width, height);
    rt_screen_fill(0, 0, screen.width, screen.height, "", line);
    screen.has_cursor = false;
}

/* A screen of this size that nobody sees, for tests, and the keys that read_key() gives */
void rt_screen_test(int64_t width, int64_t height, Text keys) {
    leave_screen();
    screen.is_open = screen.is_test = true;
    screen_resize((int)(width > 2000 ? 2000 : width), (int)(height > 1000 ? 1000 : height));
    memset(screen.now, 0, (size_t)screen.width * (size_t)screen.height * sizeof(Square));
    size_t length = strlen(keys);
    char *copy = malloc(length + 1);      /* never given back: a test has few of them */
    if (!copy) _Exit(1);
    memcpy(copy, keys, length + 1);
    screen.keys = copy;
}

int64_t rt_screen_width(void) { return screen.width; }
int64_t rt_screen_height(void) { return screen.height; }
void rt_screen_close(void) { leave_screen(); }

/* How many columns a character takes: 0 for accents and joiners, 2 for wide ones such as Chinese and emoji */
static int letter_width(int code) {
    if (code < 0x300) return code < 32 || (code >= 0x7f && code < 0xa0) ? 0 : 1;
    static const int none[][2] = {{0x300, 0x36f}, {0x483, 0x489}, {0x591, 0x5bd}, {0x610, 0x61a}, {0x64b, 0x65f}, {0x6d6, 0x6dc}, {0x900, 0x902}, {0x93c, 0x93c}, {0x941, 0x948}, {0x94d, 0x94d}, {0xe31, 0xe31}, {0xe34, 0xe3a}, {0xe47, 0xe4e}, {0x1ab0, 0x1aff}, {0x1dc0, 0x1dff}, {0x200b, 0x200f}, {0x2060, 0x2064}, {0x20d0, 0x20ff}, {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f}, {0xfeff, 0xfeff}, {0x1f3fb, 0x1f3ff}, {0xe0100, 0xe01ef}};
    static const int wide[][2] = {{0x1100, 0x115f}, {0x231a, 0x231b}, {0x2329, 0x232a}, {0x23e9, 0x23ec}, {0x23f0, 0x23f0}, {0x23f3, 0x23f3}, {0x25fd, 0x25fe}, {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267f, 0x267f}, {0x2693, 0x2693}, {0x26a1, 0x26a1}, {0x26aa, 0x26ab}, {0x26bd, 0x26be}, {0x26c4, 0x26c5}, {0x26ce, 0x26ce}, {0x26d4, 0x26d4}, {0x26ea, 0x26ea}, {0x26f2, 0x26f3}, {0x26f5, 0x26f5}, {0x26fa, 0x26fa}, {0x26fd, 0x26fd}, {0x2705, 0x2705}, {0x270a, 0x270b}, {0x2728, 0x2728}, {0x274c, 0x274c}, {0x274e, 0x274e}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27b0, 0x27b0}, {0x27bf, 0x27bf}, {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50}, {0x2b55, 0x2b55}, {0x2e80, 0x303e}, {0x3041, 0x4dbf}, {0x4e00, 0xa4cf}, {0xa960, 0xa97f}, {0xac00, 0xd7a3}, {0xf900, 0xfaff}, {0xfe30, 0xfe6f}, {0xff01, 0xff60}, {0xffe0, 0xffe6}, {0x1f004, 0x1f004}, {0x1f0cf, 0x1f0cf}, {0x1f18e, 0x1f18e}, {0x1f191, 0x1f19a}, {0x1f200, 0x1f320}, {0x1f32d, 0x1f335}, {0x1f337, 0x1f37c}, {0x1f37e, 0x1f393}, {0x1f3a0, 0x1f3ca}, {0x1f3cf, 0x1f3d3}, {0x1f3e0, 0x1f3f0}, {0x1f3f4, 0x1f3f4}, {0x1f3f8, 0x1f43e}, {0x1f440, 0x1f440}, {0x1f442, 0x1f4fc}, {0x1f4ff, 0x1f53d}, {0x1f54b, 0x1f567}, {0x1f57a, 0x1f57a}, {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a4}, {0x1f5fb, 0x1f64f}, {0x1f680, 0x1f6c5}, {0x1f6cc, 0x1f6cc}, {0x1f6d0, 0x1f6d7}, {0x1f6dc, 0x1f6df}, {0x1f6eb, 0x1f6ec}, {0x1f6f4, 0x1f6fc}, {0x1f7e0, 0x1f7eb}, {0x1f90c, 0x1f9ff}, {0x1fa70, 0x1faff}, {0x20000, 0x3fffd}};
    for (size_t i = 0; i < sizeof none / sizeof *none; i++) if (code >= none[i][0] && code <= none[i][1]) return 0;
    for (size_t i = 0; i < sizeof wide / sizeof *wide; i++) if (code >= wide[i][0] && code <= wide[i][1]) return 2;
    return 1;
}

int64_t rt_screen_columns(Text text) {
    int64_t count = 0;
    while (*text) count += letter_width(next_letter(&text));
    return count;
}

/* "bold red on #202020" */
typedef struct Style {
    uint32_t color, behind, looks;
} Style;

/* The looks of a Theme, which can be used by their names. text_look is what the whole screen starts with. */
static struct {
    Text name;
    Style style;
} theme[] = {{"accent", {.color = 7}}, {"muted", {.color = 9}}, {"good", {.color = 3}}, {"bad", {.color = 2}},
             {"title", {.looks = 1 << 0}}, {"field", {.looks = 1 << 3}}, {"chosen", {.looks = 1 << 6}}, {"text_look", {0}}};
enum { THEME = sizeof theme / sizeof *theme, TEXT_LOOK = THEME - 1 };

static Style read_style(Text text, int line) {
    static const char *const colors[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"};
    static const char *const looks[] = {"bold", "dim", "italic", "underlined", "blinking", "", "inverted", "", "crossed"};
    Style style = {0, 0, 0};
    bool is_behind = false, is_light = false;
    while (*text) {
        while (*text == ' ') text++;
        size_t length = strcspn(text, " ");
        if (!length) break;
        uint32_t color = 0;
        bool known = false;
#define IS(word) (length == sizeof(word) - 1 && !memcmp(text, word, length))
        if (IS("on")) is_behind = known = true;
        else if (IS("light")) is_light = known = true;
        else if (IS("plain")) known = true;
        else if (IS("gray") || IS("grey")) color = is_light ? 8 : 9;
        else if (IS("orange")) color = 209;
        else if (IS("purple")) color = is_light ? 142 : 130;
        else if (IS("pink")) color = 212;
        else if (IS("brown")) color = 131;
        else if (*text == '#' && length == 7) {
            char *end;
            char digits[7];
            memcpy(digits, text + 1, 6);
            digits[6] = 0;
            unsigned long value = strtoul(digits, &end, 16);
            if (!*end) color = PLAIN | (uint32_t)value;
        } else {
            for (uint32_t i = 0; i < 8 && !color; i++)
                if (strlen(colors[i]) == length && !memcmp(colors[i], text, length)) color = i + 1 + (is_light ? 8 : 0);
            if (color == 8) color = 16;      /* white is the bright one, and light gray the other */
            for (uint32_t i = 0; i < 9 && !color; i++)
                if (*looks[i] && strlen(looks[i]) == length && !memcmp(looks[i], text, length)) {
                    style.looks |= 1u << i;
                    known = true;
                }
            for (int i = 0; i < THEME && !color && !known; i++)
                if (strlen(theme[i].name) == length && !memcmp(theme[i].name, text, length)) {
                    Style named = theme[i].style;
                    known = true;
                    if (is_behind) { /* "white on accent" */
                        style.behind = named.color;
                        is_behind = false;
                        continue;
                    }
                    if (named.color) style.color = named.color;
                    if (named.behind) style.behind = named.behind;
                    style.looks |= named.looks;
                }
        }
#undef IS
        if (color) {
            if (is_behind) style.behind = color;
            else style.color = color;
            is_behind = is_light = false;
        } else if (!known) rt_fail(rt_join(rt_join("\"", copy_part(text, length)), "\" is not a color or a look; there are black red green yellow blue magenta cyan white gray orange purple pink brown, \"light red\", \"#ff8800\", \"white on blue\", bold dim italic underlined inverted crossed blinking, and title muted accent good bad field chosen from the theme"), line);
        text += length;
    }
    return style;
}

void rt_screen_theme(Text name, Text look, int line) {
    Style style = read_style(look, line);
    for (int i = 0; i < THEME; i++) if (!strcmp(theme[i].name, name)) theme[i].style = style;
}

/* Fills a part of the screen with spaces, in the colors of the theme where the look has none */
void rt_screen_fill(int64_t x, int64_t y, int64_t width, int64_t height, Text look, int line) {
    Style style = read_style(look, line), base = theme[TEXT_LOOK].style;
    if (!style.color) style.color = base.color;
    if (!style.behind) style.behind = base.behind;
    style.looks |= base.looks;
    for (int64_t row = y < 0 ? 0 : y; row < y + height && row < screen.height; row++)
        for (int64_t column = x < 0 ? 0 : x; column < x + width && column < screen.width; column++) {
            Square *cell = &screen.now[row * screen.width + column];
            memset(cell, 0, sizeof *cell);
            cell->color = style.color;
            cell->behind = style.behind;
            cell->looks = style.looks;
        }
}

/* Writes text from x until end, which is not included, and gives the column after it. Colors that the style leaves out
   stay as they are there. */
int64_t rt_screen_write(int64_t x, int64_t y, int64_t end, Text text, Text look, int line) {
    Style style = read_style(look, line);
    if (end > screen.width) end = screen.width;
    Square *last = NULL;
    while (*text) {
        Text start = text;
        int code = next_letter(&text), width = letter_width(code);
        size_t length = (size_t)(text - start);
        if (code == '\n') break;
        if (!width) {
            if (code >= 0x300 && last && strlen(last->text) + length < sizeof last->text) memcpy(last->text + strlen(last->text), start, length);
            continue;
        }
        if (x + width > end) break;
        if (x >= 0 && y >= 0 && y < screen.height) {
            last = &screen.now[y * screen.width + x];
            for (int i = 0; i < width; i++) {
                Square *cell = last + i;
                memset(cell->text, 0, sizeof cell->text);
                if (style.color) cell->color = style.color;
                if (style.behind) cell->behind = style.behind;
                cell->looks |= style.looks;
            }
            memcpy(last->text, start, length);
            if (width == 2) memcpy(last[1].text, "\1", 2);
        } else last = NULL;
        x += width;
    }
    return x;
}

/* One dot of a drawing: each cell has 2 x 4 of them, as a character of the braille alphabet */
void rt_screen_dot(int64_t x, int64_t y, Text look, int line) {
    static const unsigned char bits[4][2] = {{1, 8}, {2, 16}, {4, 32}, {64, 128}};
    if (x < 0 || y < 0 || x >= screen.width * 2 || y >= screen.height * 4) return;
    Style style = read_style(look, line);
    Square *cell = &screen.now[y / 4 * screen.width + x / 2];
    unsigned char *text = (unsigned char *)cell->text;
    int dots = text[0] == 0xe2 && text[1] >= 0xa0 && text[1] <= 0xa3 ? (text[1] & 3) << 6 | (text[2] & 63) : 0;
    dots |= bits[y % 4][x % 2];
    memset(cell->text, 0, sizeof cell->text);
    text[0] = 0xe2;
    text[1] = (unsigned char)(0xa0 | dots >> 6);
    text[2] = (unsigned char)(0x80 | (dots & 63));
    if (style.color) cell->color = style.color;
    if (style.behind) cell->behind = style.behind;
    cell->looks |= style.looks;
}

void rt_screen_cursor(int64_t x, int64_t y) {
    screen.has_cursor = x >= 0 && y >= 0 && x < screen.width && y < screen.height;
    screen.cursor_x = (int)x;
    screen.cursor_y = (int)y;
}

/* The picture as text, for tests: a line for each row, without the spaces at its end */
Text rt_screen_text(void) {
    size_t room = (size_t)screen.height * ((size_t)screen.width * 16 + 1) + 1, length = 0;
    char *text = malloc(room);
    if (!text) rt_fail("there is not enough memory for the screen", 0);
    for (int y = 0; y < screen.height; y++) {
        size_t kept = length;
        for (int x = 0; x < screen.width; x++) {
            Text cell = screen.now[y * screen.width + x].text;
            if (*cell == '\1') continue;
            size_t size = strlen(cell);
            if (size) memcpy(text + length, cell, size);
            else text[length] = ' ', size = 1;
            length += size;
            if (text[length - 1] != ' ') kept = length;
        }
        length = kept;
        if (y + 1 < screen.height) text[length++] = '\n';
    }
    Text result = copy_part(text, length);
    free(text);
    return result;
}

static void screen_color(uint32_t color, bool behind) {
    char code[40];
    if (color & PLAIN) write_text(code, sizeof code, ";%d;2;%d;%d;%d", behind ? 48 : 38, (int)(color >> 16 & 255), (int)(color >> 8 & 255), (int)(color & 255));
    else if (color > 16) write_text(code, sizeof code, ";%d;5;%d", behind ? 48 : 38, (int)color - 1);
    else if (color > 8) write_text(code, sizeof code, ";%d", (behind ? 100 : 90) + (int)color - 9);
    else if (color) write_text(code, sizeof code, ";%d", (behind ? 40 : 30) + (int)color - 1);
    else return;
    screen_say(code);
}

/* Writes the cells that changed */
static void screen_show(void) {
    if (screen.is_test) return;
    bool all = !screen.old_width;
    screen_say("\x1b[?2026h\x1b[?25l");       /* the terminal shows it all at once, if it can */
    if (all) screen_say("\x1b[0m\x1b[2J");
    if (screen.wants_mouse && !screen.has_mouse) {
        screen.has_mouse = true;
#ifdef _WIN32
        SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT);
#else
        screen_say("\x1b[?1000h\x1b[?1006h");
#endif
    }
#ifndef _WIN32
    if (held.wanted && !held.asked) {
        held.asked = true;
        screen_say("\x1b[>27u\x1b[?u\x1b[?1004h");    /* every key, also going up; whether it can; and when the window is left */
    }
#endif
    Square style = {{0}, 0, 0, 0};
    screen_say("\x1b[0m");
    int at_x = -1, at_y = -1;
    for (int y = 0; y < screen.height; y++)
        for (int x = 0; x < screen.width; x++) {
            Square *now = &screen.now[y * screen.width + x], *shown = &screen.shown[y * screen.width + x];
            if (*now->text == '\1' || (!all && !memcmp(now, shown, sizeof *now))) continue;
            char code[40];
            if (at_x != x || at_y != y) {
                write_text(code, sizeof code, "\x1b[%d;%dH", y + 1, x + 1);
                screen_say(code);
            }
            if (now->color != style.color || now->behind != style.behind || now->looks != style.looks) {
                style = *now;
                screen_say("\x1b[0");
                for (int i = 0; i < 9; i++)
                    if (style.looks >> i & 1) {
                        write_text(code, sizeof code, ";%d", i + 1);
                        screen_say(code);
                    }
                screen_color(style.color, false);
                screen_color(style.behind, true);
                screen_say("m");
            }
            screen_say(*now->text ? now->text : " ");
            bool wide = x + 1 < screen.width && now[1].text[0] == '\1';
            at_x = wide || strlen(now->text) > 4 ? -1 : x + 1;     /* terminals do not agree about how wide some are */
            at_y = y;
            if (!wide && x + 1 < screen.width && *shown[1].text == '\1') memcpy(shown[1].text, "\2", 2);    /* the other half has to be written too */
        }
    screen_say("\x1b[0m");
    if (screen.has_cursor) {
        char code[40];
        write_text(code, sizeof code, "\x1b[%d;%dH\x1b[?25h", screen.cursor_y + 1, screen.cursor_x + 1);
        screen_say(code);
    }
    screen_say("\x1b[?2026l");
    screen_send();
    memcpy(screen.shown, screen.now, (size_t)screen.width * (size_t)screen.height * sizeof(Square));
    screen.old_width = screen.width;
}

void rt_screen_mouse(void) { screen.wants_mouse = true; }
int64_t rt_screen_mouse_x(void) { return screen.mouse_x; }
int64_t rt_screen_mouse_y(void) { return screen.mouse_y; }

static bool screen_was_resized(void) {
    int width, height;
    screen_measure(&width, &height);
    return width != screen.width || height != screen.height;
}

static Text named_key(Text name, bool ctrl, bool alt, bool shift) {
    if (shift) name = rt_join("shift+", name);
    if (alt) name = rt_join("alt+", name);
    if (ctrl) name = rt_join("ctrl+", name);
    return name;
}

static double seconds_now(void) {
#ifdef _WIN32
    return (double)GetTickCount64() / 1000;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
#endif
}

static bool is_down(Text name) {
    for (int i = 0; i < 32; i++)
        if (held.keys[i].code && !strcmp(held.keys[i].name, name) && (held.keys[i].until < 0 || seconds_now() < held.keys[i].until)) return true;
    return false;
}

bool rt_screen_held(Text name) {
    held.wanted = true;
    return is_down(name);
}

#ifdef _WIN32
/* The key of this event, or NULL if it is none */
static Text event_key(INPUT_RECORD *event) {
    if (event->EventType == MOUSE_EVENT) {
        MOUSE_EVENT_RECORD *mouse = &event->Event.MouseEvent;
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) return NULL;
        static DWORD held;
        DWORD fresh = mouse->dwButtonState & ~held;
        bool is_wheel = mouse->dwEventFlags & MOUSE_WHEELED;
        if (!is_wheel) held = mouse->dwButtonState;
        if (!is_wheel && !(fresh & 7)) return NULL;
        screen.mouse_x = mouse->dwMousePosition.X - info.srWindow.Left;
        screen.mouse_y = mouse->dwMousePosition.Y - info.srWindow.Top;
        if (is_wheel) return (int32_t)mouse->dwButtonState > 0 ? "scroll_up" : "scroll_down";
        return fresh & 1 ? "click" : fresh & 2 ? "right_click" : "middle_click";
    }
    if (event->EventType == FOCUS_EVENT && !event->Event.FocusEvent.bSetFocus) release_all();
    if (event->EventType != KEY_EVENT) return NULL;
    KEY_EVENT_RECORD *key = &event->Event.KeyEvent;
    int code = key->wVirtualKeyCode;
    if (!key->bKeyDown) {
        release_key(code);
        return NULL;
    }
    DWORD with = key->dwControlKeyState;
    bool ctrl = with & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED), alt = with & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED), shift = with & SHIFT_PRESSED;
    Text name = NULL;
    switch (code) {
    case VK_RETURN: name = "enter"; break;
    case VK_ESCAPE: name = "escape"; break;
    case VK_TAB: name = "tab"; break;
    case VK_BACK: name = "backspace"; break;
    case VK_DELETE: name = "delete"; break;
    case VK_INSERT: name = "insert"; break;
    case VK_UP: name = "up"; break;
    case VK_DOWN: name = "down"; break;
    case VK_LEFT: name = "left"; break;
    case VK_RIGHT: name = "right"; break;
    case VK_HOME: name = "home"; break;
    case VK_END: name = "end"; break;
    case VK_PRIOR: name = "page_up"; break;
    case VK_NEXT: name = "page_down"; break;
    case VK_SPACE: name = "space"; break;
    }
    if (code >= VK_F1 && code <= VK_F12) name = rt_join("f", rt_int_text(code - VK_F1 + 1));
    WCHAR unit = key->uChar.UnicodeChar;
    Text base = name ? name : code == VK_SHIFT ? "shift" : code == VK_CONTROL ? "ctrl" : code == VK_MENU ? "alt" : NULL;
    if (!base && ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9'))) base = rt_char(code >= 'A' ? code + 32 : code, 0);
    if (!base && unit > 32 && (unit < 0xd800 || unit > 0xdfff)) base = rt_char(unit, 0);
    if (base && code) hold_key(code, base, -1);
    if (name) return named_key(name, ctrl, alt, shift && code != VK_SPACE);
    if (ctrl && !alt && code >= 'A' && code <= 'Z') return named_key(rt_char(code + 32, 0), true, false, false);
    if (unit < 32) return NULL;
    int letter = unit;
    if (unit >= 0xd800 && unit < 0xdc00) {
        screen.high = unit;
        return NULL;
    }
    if (unit >= 0xdc00 && unit < 0xe000) {
        if (!screen.high) return NULL;
        letter = 0x10000 + ((screen.high - 0xd800) << 10) + (unit - 0xdc00);
        screen.high = 0;
    }
    return named_key(rt_char(letter, 0), false, alt && !ctrl, false);
}

/* The next key, or "" when the time is over */
static Text wait_for_key(double end) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        double left = end < 0 ? 0.25 : end - seconds_now();
        if (left < 0) left = 0;
        DWORD answer = WaitForSingleObject(in, (DWORD)((left > 0.25 ? 0.25 : left) * 1000 + 0.999));
        while (answer == WAIT_OBJECT_0) {
            DWORD count = 0;
            INPUT_RECORD event;
            if (!GetNumberOfConsoleInputEvents(in, &count) || !count || !ReadConsoleInputW(in, &event, 1, &count) || !count) break;
            Text key = event_key(&event);
            if (key) return key;
        }
        if (screen_was_resized()) return "resize";
        if (end >= 0 && seconds_now() >= end) return "";
    }
}
#else
/* Reads more bytes if there are any within this time */
static bool more_bytes(double seconds) {
    if (screen.count == (int)sizeof screen.bytes) return false;
    struct pollfd in = {0, POLLIN, 0};
    int answer = poll(&in, 1, (int)(seconds * 1000 + 0.999));
    if (answer <= 0) return false;
    ssize_t got = read(0, screen.bytes + screen.count, sizeof screen.bytes - (size_t)screen.count);
    if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) {    /* the terminal is gone */
        leave_screen();
        _Exit(1);
    }
    if (got > 0) screen.count += (int)got;
    return got > 0;
}

static void use_bytes(int count) {
    screen.count -= count;
    memmove(screen.bytes, screen.bytes + count, (size_t)screen.count);
}

static int code_of(Text name) {
    unsigned code = 7;
    for (; *name; name++) code = code * 31 + (unsigned char)*name;
    return (int)(code | 1);
}

/* The name of a key with this number in the keyboard protocol of Kitty, or NULL. Below 57344 it is the character. */
static Text numbered_key(int number) {
    switch (number) {
    case 9: return "tab";
    case 13: case 57414: return "enter";
    case 27: return "escape";
    case 32: return "space";
    case 127: return "backspace";
    case 57441: case 57447: return "shift";
    case 57442: case 57448: return "ctrl";
    case 57443: case 57449: return "alt";
    }
    if (number >= 57399 && number <= 57413) return rt_char("0123456789./*-+"[number - 57399], 0);
    static const Text pad[] = {"left", "right", "up", "down", "page_up", "page_down", "home", "end", "insert", "delete"};
    if (number >= 57417 && number <= 57426) return pad[number - 57417];
    return number > 32 && number < 55296 ? rt_char(number, 0) : NULL;
}

/* The key at the start of the bytes, or NULL if they are not one */
static Text byte_key(void) {
    unsigned char *b = screen.bytes;
    if (b[0] == 27) {
        if (screen.count == 1) more_bytes(0.03);
        if (screen.count == 1) {
            use_bytes(1);
            return "escape";
        }
        if (b[1] != '[' && b[1] != 'O') {
            use_bytes(1);
            Text key = byte_key();
            return key ? named_key(key, false, true, false) : NULL;
        }
        int end = 2;
        for (;; end++) {
            if (end == screen.count && !more_bytes(0.03)) break;
            if (b[end] >= 0x40 && b[end] <= 0x7e) break;
        }
        if (end == screen.count) {
            use_bytes(screen.count);
            return NULL;
        }
        int numbers[3] = {0, 0, 0}, part = 0, event = 0, small = 0;    /* 1;5:3 has the event 3: the key went up */
        bool is_mouse = b[2] == '<', is_answer = b[2] == '?', is_alone = b[1] == '[' && end == 2;
        for (int i = is_mouse ? 3 : 2; i < end; i++) {
            if (b[i] == ';') part++, small = 0;
            else if (b[i] == ':') small++;
            else if (b[i] >= '0' && b[i] <= '9' && part < 3 && numbers[part] < 1000000) {
                if (!small) numbers[part] = numbers[part] * 10 + b[i] - '0';
                else if (part == 1 && small == 1) event = b[i] - '0';
            }
        }
        char last = (char)b[end];
        use_bytes(end + 1);
        if (is_mouse) {
            if (last != 'M') return NULL;
            screen.mouse_x = numbers[1] - 1;
            screen.mouse_y = numbers[2] - 1;
            int button = numbers[0] & ~28;
            return button == 0 ? "click" : button == 1 ? "middle_click" : button == 2 ? "right_click" : button == 64 ? "scroll_up" : button == 65 ? "scroll_down" : NULL;
        }
        if (is_answer) {
            if (last == 'u' && numbers[0] & 2) {
                held.is_told = true;
                release_all();
            }
            return NULL;
        }
        if (is_alone && (last == 'I' || last == 'O')) {    /* the window is used again, or left */
            if (last == 'O') release_all();
            return NULL;
        }
        int with = part && numbers[1] ? numbers[1] - 1 : 0;
        Text name = NULL;
        switch (last) {
        case 'u': name = numbered_key(numbers[0]); break;
        case 'A': name = "up"; break;
        case 'B': name = "down"; break;
        case 'C': name = "right"; break;
        case 'D': name = "left"; break;
        case 'H': name = "home"; break;
        case 'F': name = "end"; break;
        case 'Z': return "shift+tab";
        case 'P': case 'Q': case 'R': case 'S': name = rt_join("f", rt_int_text(last - 'P' + 1)); break;
        case '~':
            switch (numbers[0]) {
            case 1: case 7: name = "home"; break;
            case 4: case 8: name = "end"; break;
            case 2: name = "insert"; break;
            case 3: name = "delete"; break;
            case 5: name = "page_up"; break;
            case 6: name = "page_down"; break;
            default:
                if (numbers[0] >= 11 && numbers[0] <= 24) {
                    int number = numbers[0] - 10 - (numbers[0] > 16) - (numbers[0] > 22);
                    name = rt_join("f", rt_int_text(number));
                }
            }
        }
        if (!name) return NULL;
        if (event == 3) {
            release_key(code_of(name));
            return NULL;
        }
        if (held.is_told) hold_key(code_of(name), name, -1);
        if (last != 'u') return named_key(name, with & 4, with & 2, with & 1);
        if (!strcmp(name, "shift") || !strcmp(name, "ctrl") || !strcmp(name, "alt")) return NULL;
        bool is_letter = numbers[0] > 32 && numbers[0] != 127 && numbers[0] < 57344;
        if (is_letter && !(with & 4) && numbers[2] >= 32) return named_key(rt_char(numbers[2], 0), false, with & 2, false);
        return named_key(name, with & 4, with & 2, with & 1 && !is_letter && numbers[0] != 32);
    }
    unsigned char first = b[0];
    if (first < 32 || first == 127) {
        use_bytes(1);
        if (first == 13 || first == 10) return "enter";
        if (first == 9) return "tab";
        if (first == 8 || first == 127) return "backspace";
        return first && first < 27 ? named_key(rt_char(first + 96, 0), true, false, false) : NULL;
    }
    if (first == ' ') {
        use_bytes(1);
        return "space";
    }
    int size = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    while (screen.count < size && more_bytes(0.03)) {}
    if (first >= 0x80 && (first < 0xc2 || first > 0xf4 || screen.count < size)) {
        use_bytes(1);
        return NULL;
    }
    for (int i = 1; i < size; i++)
        if ((b[i] & 0xc0) != 0x80) {
            use_bytes(1);
            return NULL;
        }
    Text key = copy_part((Text)b, (size_t)size);
    use_bytes(size);
    return key;
}

static Text wait_for_key(double end) {
    for (;;) {
        while (screen.count) {
            Text key = byte_key();
            if (!key) continue;
            if (!held.is_told) {
                Text name = strrchr(key, '+');
                name = name && name[1] && name != key ? name + 1 : key;
                char base[16] = "";
                if (strlen(name) < sizeof base) strcpy(base, name);
                if (base[0] >= 'A' && base[0] <= 'Z') base[0] += 32;
                /* a key repeats after about half a second, and then many times in one */
                if (base[0]) hold_key(code_of(base), base, seconds_now() + (is_down(base) ? 0.15 : 0.5));
            }
            return key;
        }
        double left = end < 0 ? 0.25 : end - seconds_now();
        if (left < 0) left = 0;
        if (more_bytes(left > 0.25 ? 0.25 : left)) continue;
        if (screen_was_resized()) return "resize";
        if (end >= 0 && seconds_now() >= end) return "";
    }
}
#endif

/* Shows the picture and waits for a key, for so many seconds or, below zero, for ever */
Text rt_screen_key(double seconds, int line) {
    if (!screen.is_open) rt_fail("read_key() needs a screen: draw something on screen() first", line);
    if (screen.is_test) {
        for (;;) {
            while (*screen.keys == ' ') screen.keys++;
            size_t length = strcspn(screen.keys, " ");
            if (!length) rt_fail("the test has no more keys for read_key(); its last key should end the program's loop", line);
            Text key = copy_part(screen.keys, length);
            screen.keys += length;
            if (length == 1 || (*key != '+' && *key != '-')) return key;
            int code = 7;                      /* +left goes down and stays down, and -left goes up */
            for (Text c = key + 1; *c; c++) code = code * 31 + *c;
            release_key(code | 1);
            if (*key == '-') continue;
            hold_key(code | 1, key + 1, -1);
            return key + 1;
        }
    }
    screen_show();
    Text key = wait_for_key(seconds < 0 ? -1 : seconds_now() + seconds);
    if (!strcmp(key, "ctrl+c")) {
        if (end_sending) end_sending();
        leave_screen();
        _Exit(130);
    }
    return key;
}

/* Security, for lib/security.kurz. Random bytes from the system, which are safe for keys, unlike random(). */
static void secure_bytes(unsigned char *data, size_t count, int line) {
    bool worked;
#ifdef _WIN32
    static LONG(WINAPI * generate)(void *, unsigned char *, ULONG, ULONG);
    if (!generate) {
        HMODULE library = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library) generate = (LONG(WINAPI *)(void *, unsigned char *, ULONG, ULONG))(void *)GetProcAddress(library, "BCryptGenRandom");
    }
    worked = generate && generate(NULL, data, (ULONG)count, 2 /* the system's own generator */) == 0;
#else
    FILE *file = fopen("/dev/urandom", "rb");
    worked = file && fread(data, 1, count, file) == count;
    if (file) fclose(file);
#endif
    if (!worked) rt_fail("cannot get random bytes from the system", line);
}

/* SHA-256 */
typedef struct Sha {
    uint32_t state[8];
    unsigned char block[64];
    size_t used;
    uint64_t length;
} Sha;

static const uint32_t SHA_ROUNDS[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROTATE(x, n) ((x) >> (n) | (x) << (32 - (n)))

static void sha_compress(uint32_t state[8], const unsigned char block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 | (uint32_t)block[i * 4 + 2] << 8 | block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t a = ROTATE(w[i - 15], 7) ^ ROTATE(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t b = ROTATE(w[i - 2], 17) ^ ROTATE(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + a + w[i - 7] + b;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROTATE(e, 6) ^ ROTATE(e, 11) ^ ROTATE(e, 25)) + ((e & f) ^ (~e & g)) + SHA_ROUNDS[i] + w[i];
        uint32_t t2 = (ROTATE(a, 2) ^ ROTATE(a, 13) ^ ROTATE(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    state[0] += a, state[1] += b, state[2] += c, state[3] += d, state[4] += e, state[5] += f, state[6] += g, state[7] += h;
}

static void sha_start(Sha *sha) {
    static const uint32_t first[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(sha->state, first, sizeof first);
    sha->used = 0;
    sha->length = 0;
}

static void sha_add(Sha *sha, const unsigned char *data, size_t count) {
    sha->length += count;
    while (count) {
        size_t part = 64 - sha->used < count ? 64 - sha->used : count;
        memcpy(sha->block + sha->used, data, part);
        sha->used += part, data += part, count -= part;
        if (sha->used == 64) {
            sha_compress(sha->state, sha->block);
            sha->used = 0;
        }
    }
}

static void sha_end(Sha *sha, unsigned char result[32]) {
    uint64_t bits = sha->length * 8;
    unsigned char end[72] = {0x80};
    size_t pad = (sha->used < 56 ? 56 : 120) - sha->used;
    for (int i = 0; i < 8; i++) end[pad + i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_add(sha, end, pad + 8);
    for (int i = 0; i < 32; i++) result[i] = (unsigned char)(sha->state[i / 4] >> (24 - 8 * (i % 4)));
}

/* HMAC-SHA256 begins with the key mixed into two starting states */
static void hmac_start(Sha *inner, Sha *outer, const unsigned char *key, size_t key_length) {
    unsigned char block[64] = {0}, pad[64];
    if (key_length > 64) {
        Sha short_key;
        sha_start(&short_key);
        sha_add(&short_key, key, key_length);
        sha_end(&short_key, block);
    } else {
        memcpy(block, key, key_length);
    }
    for (int i = 0; i < 64; i++) pad[i] = block[i] ^ 0x36;
    sha_start(inner);
    sha_add(inner, pad, 64);
    for (int i = 0; i < 64; i++) pad[i] = block[i] ^ 0x5c;
    sha_start(outer);
    sha_add(outer, pad, 64);
}

static void hmac(const unsigned char *key, size_t key_length, const unsigned char *data, size_t length, unsigned char result[32]) {
    Sha inner, outer;
    hmac_start(&inner, &outer, key, key_length);
    sha_add(&inner, data, length);
    sha_end(&inner, result);
    sha_add(&outer, result, 32);
    sha_end(&outer, result);
}

static Text hex_text(const unsigned char *data, size_t count) {
    char *text = rt_alloc(count * 2 + 1, false);
    for (size_t i = 0; i < count; i++) {
        text[i * 2] = "0123456789abcdef"[data[i] >> 4];
        text[i * 2 + 1] = "0123456789abcdef"[data[i] & 15];
    }
    text[count * 2] = '\0';
    return text;
}

static Text base64_text(const unsigned char *data, size_t count, bool for_web) {
    Text letters = for_web ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
                           : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *text = rt_alloc(count / 3 * 4 + 5, false), *to = text;
    for (size_t i = 0; i < count; i += 3) {
        uint32_t bits = (uint32_t)data[i] << 16 | (i + 1 < count ? (uint32_t)data[i + 1] << 8 : 0) | (i + 2 < count ? data[i + 2] : 0);
        size_t letters_here = i + 2 < count ? 4 : i + 1 < count ? 3 : 2;
        for (size_t j = 0; j < 4; j++) {
            if (j < letters_here) *to++ = letters[bits >> (18 - 6 * j) & 63];
            else if (!for_web) *to++ = '=';
        }
    }
    *to = '\0';
    return text;
}

Text rt_sha256(Text text) {
    Sha sha;
    unsigned char result[32];
    sha_start(&sha);
    sha_add(&sha, (const unsigned char *)text, strlen(text));
    sha_end(&sha, result);
    return hex_text(result, 32);
}

Text rt_hmac(Text key, Text text) {
    unsigned char result[32];
    hmac((const unsigned char *)key, strlen(key), (const unsigned char *)text, strlen(text), result);
    return hex_text(result, 32);
}

/* 32 random bytes as 43 letters, for session keys and the like */
Text rt_secret(int line) {
    unsigned char data[32];
    secure_bytes(data, sizeof data, line);
    return base64_text(data, sizeof data, true);
}

/* PBKDF2 with HMAC-SHA256 and one block of 32 bytes. Each round is two compressions, from the two starting states. */
static void pbkdf2(Text password, Text salt, int64_t rounds, unsigned char result[32]) {
    Sha inner, outer;
    hmac_start(&inner, &outer, (const unsigned char *)password, strlen(password));
    Sha first = inner;
    sha_add(&first, (const unsigned char *)salt, strlen(salt));
    sha_add(&first, (const unsigned char *)"\0\0\0\1", 4);
    unsigned char u[32];
    sha_end(&first, u);
    Sha last = outer;
    sha_add(&last, u, 32);
    sha_end(&last, u);
    memcpy(result, u, 32);
    unsigned char block[64] = {0};
    block[32] = 0x80;
    block[62] = (64 + 32) * 8 >> 8; /* the length in bits of a key block and 32 bytes */
    block[63] = (unsigned char)((64 + 32) * 8);
    for (int64_t round = 1; round < rounds; round++) {
        uint32_t state[8];
        memcpy(block, u, 32);
        memcpy(state, inner.state, sizeof state);
        sha_compress(state, block);
        for (int i = 0; i < 32; i++) block[i] = (unsigned char)(state[i / 4] >> (24 - 8 * (i % 4)));
        memcpy(state, outer.state, sizeof state);
        sha_compress(state, block);
        for (int i = 0; i < 32; i++) {
            u[i] = (unsigned char)(state[i / 4] >> (24 - 8 * (i % 4)));
            result[i] ^= u[i];
        }
    }
}

enum { PASSWORD_ROUNDS = 600000 };

/* In the form that Django uses too: pbkdf2_sha256$600000$salt$hash */
Text rt_hash_password(Text password, int line) {
    unsigned char data[22], result[32];
    char salt[23];
    secure_bytes(data, sizeof data, line);
    for (int i = 0; i < 22; i++) salt[i] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"[data[i] % 62];
    salt[22] = '\0';
    pbkdf2(password, salt, PASSWORD_ROUNDS, result);
    char start[64];
    write_text(start, sizeof start, "pbkdf2_sha256$%d$%s$", PASSWORD_ROUNDS, salt);
    return rt_join(start, base64_text(result, 32, false));
}

int64_t rt_check_password(Text password, Text saved) {
    if (strncmp(saved, "pbkdf2_sha256$", 14)) return false;
    Text at = saved + 14;
    char *end;
    long long rounds = strtoll(at, &end, 10);
    if (end == at || *end != '$' || rounds < 1 || rounds > 100000000) return false;
    Text salt_start = end + 1, salt_end = strchr(salt_start, '$');
    if (!salt_end) return false;
    unsigned char result[32];
    pbkdf2(password, copy_part(salt_start, (size_t)(salt_end - salt_start)), rounds, result);
    Text wanted = base64_text(result, 32, false), given = salt_end + 1;
    if (strlen(given) != strlen(wanted)) return false;
    unsigned char difference = 0; /* every letter is compared, so the time does not tell where they differ */
    for (size_t i = 0; wanted[i]; i++) difference |= (unsigned char)(wanted[i] ^ given[i]);
    return difference == 0;
}

#ifdef EXTRAS

/* Small code, because it is turned into machine code each time a program runs. */
#pragma clang attribute push(__attribute__((minsize)), apply_to = function)

/* Models, as JSON and database tables see them: every field takes 8 bytes, in the order they are written. */
typedef struct Field {
    Text name, type;
    bool has_default;
} Field;

typedef struct Shape {
    Text name;
    int64_t count;
    Field *fields;
} Shape;

static Shape *shapes;
static int64_t shape_count;
/* Written by the compiler. Field -1 stands for the rules of the model: the result is what is wrong, "" or NULL. */
static Text (*set_default)(int64_t shape, int64_t field, int64_t *place);

/* The description has a line for each model: its name, then name, type and 1 or 0 (has a default) for each field. */
void rt_models(Text description, Text (*defaults)(int64_t, int64_t, int64_t *)) {
    char *rest = malloc(strlen(description) + 1);
    if (!rest) out_of_memory();
    strcpy(rest, description);
    set_default = defaults;
    while (*rest) {
        char *end = strchr(rest, '\n');
        *end = '\0';
        int64_t parts = 0;
        for (char *c = rest; *c; c++) parts += *c == '\t';
        shapes = realloc(shapes, (size_t)(shape_count + 1) * sizeof *shapes);
        Field *fields = malloc((size_t)(parts / 3 + 1) * sizeof *fields);
        if (!shapes || !fields) out_of_memory();
        shapes[shape_count++] = (Shape){rest, parts / 3, fields};
        char *next = strchr(rest, '\t');
        for (int64_t i = 0; i < parts / 3; i++) {
            *next++ = '\0';
            fields[i].name = next;
            next = strchr(next, '\t');
            *next++ = '\0';
            fields[i].type = next;
            next = strchr(next, '\t');
            *next++ = '\0';
            fields[i].has_default = *next == '1';
            next++;
        }
        rest = end + 1;
    }
}

/* Whether a type is this word. Types can have more after them, such as the ] in [int]. */
static bool is_type(Text type, Text word) {
    size_t length = strlen(word);
    return strncmp(type, word, length) == 0 && strchr("]}:?", type[length]);
}

static Shape *find_shape(Text type) {
    for (int64_t i = 0; i < shape_count; i++) {
        if (is_type(type, shapes[i].name)) return &shapes[i];
    }
    return NULL;
}

/* Text that grows while it is written */
typedef struct Buffer {
    char *data;
    size_t length, size;
} Buffer;

static void put(Buffer *buffer, Text data, size_t length) {
    if (buffer->length + length + 1 > buffer->size) {
        buffer->size = (buffer->length + length + 1) * 2;
        buffer->data = realloc(buffer->data, buffer->size);
        if (!buffer->data) out_of_memory();
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
}

static void put_text(Buffer *buffer, Text text) {
    put(buffer, text, strlen(text));
}

static Text take_text(Buffer *buffer) {
    Text result = copy_part(buffer->data ? buffer->data : "", buffer->length);
    free(buffer->data);
    *buffer = (Buffer){0};
    return result;
}

/* JSON */
enum { DEEPEST = 500 };

static void put_json_text(Buffer *out, Text text) {
    put(out, "\"", 1);
    for (Text c = text; *c; c++) {
        size_t plain = 0;
        while (c[plain] && c[plain] != '"' && c[plain] != '\\' && (unsigned char)c[plain] >= ' ') plain++;
        put(out, c, plain);
        c += plain;
        if (!*c) break;
        char code[8];
        if (*c == '\n') strcpy(code, "\\n");
        else if (*c == '\t') strcpy(code, "\\t");
        else if (*c == '\r') strcpy(code, "\\r");
        else if (*c == '"' || *c == '\\') code[0] = '\\', code[1] = *c, code[2] = '\0';
        else write_text(code, sizeof code, "\\u%04x", *c);
        put_text(out, code);
    }
    put(out, "\"", 1);
}

static Text time_text(int64_t *time);
static int64_t *text_time(Text text);

static void put_json(Buffer *out, int64_t item, Text type, int depth, int line) {
    char number[40];
    if (depth > DEEPEST) {
        free(out->data);
        rt_fail("this is too deep for JSON; does a model hold itself?", line);
    }
    if (*type == '[') {
        List *list = item ? (List *)item : empty_for(type);
        for (int64_t i = 0; i < list->length; i++) {
            put(out, i ? "," : "[", 1);
            put_json(out, item_at(list, i), type + 1, depth + 1, line);
        }
        put_text(out, list->length ? "]" : "[]");
    } else if (*type == '{') {
        Map *map = item ? (Map *)item : empty_for(type);
        bool first = true;
        for (int64_t i = -1; (i = rt_map_next(map, i + 1)) >= 0; first = false) {
            put(out, first ? "{" : ",", 1);
            put_json_text(out, key_text(map, map->entries[i].key));
            put(out, ":", 1);
            put_json(out, map->entries[i].value, after_type(type + 1) + 2, depth + 1, line);
        }
        put_text(out, map->length ? "}" : "{}");
    } else if (is_type(type, "text")) {
        put_json_text(out, (Text)item);
    } else if (is_type(type, "int")) {
        put(out, number, write_int(number, item));
    } else if (is_type(type, "bool")) {
        put_text(out, item & 1 ? "true" : "false");
    } else if (is_type(type, "float")) {
        double x = as_decimal(item);
        if (__builtin_isfinite(x)) write_dec(number, sizeof number, x);
        put_text(out, __builtin_isfinite(x) ? number : "null");
    } else if (item && is_type(type, "Time")) {
        int64_t *time = (int64_t *)item; /* 2026-12-21, or 2026-12-21 14:30:00 */
        Text shown = time_text(time);
        put_json_text(out, time[3] || time[4] || time[5] ? shown : copy_part(shown, 10));
    } else if (!item) {
        put_text(out, "null"); /* a model that is nothing */
    } else {
        Shape *shape = find_shape(type);
        for (int64_t i = 0; i < shape->count; i++) {
            put(out, i ? "," : "{", 1);
            put_json_text(out, shape->fields[i].name);
            put(out, ":", 1);
            put_json(out, ((int64_t *)item)[i], shape->fields[i].type, depth + 1, line);
        }
        put_text(out, shape->count ? "}" : "{}");
    }
}

Text rt_to_json(int64_t item, Text type, int line) {
    Buffer out = {0};
    put_json(&out, item, type, 0, line);
    return take_text(&out);
}

typedef struct Reader {
    Text start, at;
    Text name; /* the field or key that is being read */
    int line, depth;
} Reader;

RARE static void json_problem(Reader *from, Text message) {
    int line = 1;
    for (Text c = from->start; c < from->at; c++) line += *c == '\n';
    Text start = *from->name ? rt_join(rt_join("\"", from->name), "\" ") : "";
    next_status = 400;
    rt_fail(rt_join(rt_join(start, message), rt_join(" (line ", rt_join(rt_int_text(line), " of the JSON)"))), from->line);
}

RARE static void json_broken(Reader *from) {
    from->name = "";
    if (!*from->at) json_problem(from, "the JSON ends too early");
    json_problem(from, rt_join(rt_join("the JSON is not correct at: ", copy_part(from->at, strnlen(from->at, 1))), ""));
}

static char json_next(Reader *from) {
    while (is_space(*from->at)) from->at++;
    return *from->at;
}

static bool json_accept(Reader *from, char c) {
    if (json_next(from) != c) return false;
    from->at++;
    return true;
}

static bool json_word(Reader *from, Text word) {
    size_t length = strlen(word);
    json_next(from);
    if (strncmp(from->at, word, length)) return false;
    from->at += length;
    return true;
}

static uint32_t json_code(Reader *from) {
    uint32_t code = 0;
    for (int i = 0; i < 4; i++) {
        char c = *from->at;
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) json_broken(from);
        code = code * 16 + (uint32_t)digit;
        from->at++;
    }
    return code;
}

static Text json_text(Reader *from) {
    if (!json_accept(from, '"')) json_broken(from);
    Text end = from->at;
    while (*end && *end != '"') end += *end == '\\' && end[1] ? 2 : 1;
    char *result = rt_alloc(end - from->at + 1, false), *to = result;
    while (*from->at != '"') {
        if ((unsigned char)*from->at < ' ') json_broken(from);
        if (*from->at != '\\') {
            *to++ = *from->at++;
            continue;
        }
        from->at++;
        char c = *from->at++;
        Text plain = "\"\"\\\\//b\bf\fn\nr\rt\t", known = NULL;
        for (int i = 0; plain[i]; i += 2) if (plain[i] == c) known = plain + i + 1;
        if (known) {
            *to++ = *known;
            continue;
        }
        from->at--;
        if (c != 'u') json_broken(from);
        from->at++;
        uint32_t code = json_code(from);
        if (code >= 0xD800 && code < 0xDC00) {
            if (from->at[0] != '\\' || from->at[1] != 'u') json_broken(from);
            from->at += 2;
            uint32_t low = json_code(from);
            if (low < 0xDC00 || low > 0xDFFF) json_broken(from);
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        } else if (code == 0 || (code >= 0xDC00 && code < 0xE000)) {
            json_broken(from);
        }
        if (code < 0x80) {
            *to++ = (char)code;
        } else {
            int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
            *to++ = (char)((more == 1 ? 0xC0 : more == 2 ? 0xE0 : 0xF0) | code >> (6 * more));
            while (more--) *to++ = (char)(0x80 | ((code >> (6 * more)) & 0x3F));
        }
    }
    from->at++;
    *to = '\0';
    return result;
}

/* Moves past a number. Gives back whether it is a whole one. */
static bool json_number(Reader *from) {
    bool is_whole = true;
    if (*from->at == '-') from->at++;
    size_t digits = strspn(from->at, "0123456789");
    if (!digits || (digits > 1 && *from->at == '0')) json_broken(from);
    from->at += digits;
    if (*from->at == '.') {
        is_whole = false;
        from->at++;
        digits = strspn(from->at, "0123456789");
        if (!digits) json_broken(from);
        from->at += digits;
    }
    if (*from->at == 'e' || *from->at == 'E') {
        is_whole = false;
        from->at++;
        if (*from->at == '+' || *from->at == '-') from->at++;
        digits = strspn(from->at, "0123456789");
        if (!digits) json_broken(from);
        from->at += digits;
    }
    return is_whole;
}

static void json_enter(Reader *from) {
    if (++from->depth > DEEPEST) json_problem(from, "the JSON is too deep");
}

/* After an item: true if another one follows, false at the end */
static bool json_more(Reader *from, char end) {
    if (json_accept(from, ',')) return true;
    if (!json_accept(from, end)) json_broken(from);
    from->depth--;
    return false;
}

static void json_skip(Reader *from) {
    char c = json_next(from);
    if (c == '"') {
        json_text(from);
    } else if (c == '[') {
        from->at++;
        json_enter(from);
        if (json_accept(from, ']')) {
            from->depth--;
            return;
        }
        do json_skip(from);
        while (json_more(from, ']'));
    } else if (c == '{') {
        from->at++;
        json_enter(from);
        if (json_accept(from, '}')) {
            from->depth--;
            return;
        }
        do {
            json_next(from);
            json_text(from);
            if (!json_accept(from, ':')) json_broken(from);
            json_skip(from);
        } while (json_more(from, '}'));
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        json_number(from);
    } else if (!json_word(from, "true") && !json_word(from, "false") && !json_word(from, "null")) {
        json_broken(from);
    }
}

static int64_t json_value(Reader *from, Text type);

static int64_t json_model(Reader *from, Shape *shape) {
    if (!json_accept(from, '{')) json_problem(from, rt_join("needs a ", shape->name));
    int64_t *result = rt_alloc((size_t)(shape->count ? shape->count : 1) * 8, true);
    bool *known = rt_alloc((size_t)shape->count + 1, false);
    memset(known, 0, (size_t)shape->count + 1);
    Text outer = from->name;
    json_enter(from);
    if (json_accept(from, '}')) {
        from->depth--;
    } else {
        do {
            json_next(from);
            Text name = json_text(from);
            if (!json_accept(from, ':')) json_broken(from);
            int64_t i = 0;
            while (i < shape->count && strcmp(shape->fields[i].name, name)) i++;
            if (i == shape->count) {
                json_skip(from);
            } else if (!json_word(from, "null")) {
                from->name = name;
                result[i] = json_value(from, shape->fields[i].type);
                known[i] = true;
            }
            from->name = outer;
        } while (json_more(from, '}'));
    }
    for (int64_t i = 0; i < shape->count; i++) {
        if (known[i]) continue;
        if (!shape->fields[i].has_default) {
            from->name = shape->fields[i].name;
            json_problem(from, "is missing");
        }
        set_default(shape - shapes, i, &result[i]);
    }
    Text wrong = set_default(shape - shapes, -1, result);
    if (wrong && *wrong) json_problem(from, wrong);
    return (int64_t)result;
}

static int64_t json_value(Reader *from, Text type) {
    char c = json_next(from);
    if (!c) json_broken(from);
    if (*type == '[') {
        if (!json_accept(from, '[')) json_problem(from, "needs a list");
        List *list = rt_list(0, is_type(type + 1, "int") ? NUMBERS : is_type(type + 1, "float") ? DECIMALS : is_type(type + 1, "bool") ? BYTES : REFERENCES);
        json_enter(from);
        if (json_accept(from, ']')) {
            from->depth--;
            return (int64_t)list;
        }
        do append(list, json_value(from, type + 1));
        while (json_more(from, ']'));
        return (int64_t)list;
    }
    if (*type == '{') {
        if (!json_accept(from, '{')) json_problem(from, "needs a map");
        Map *map = rt_map(is_type(type + 1, "text"), true);
        Text item = after_type(type + 1) + 2, outer = from->name;
        json_enter(from);
        if (json_accept(from, '}')) {
            from->depth--;
            return (int64_t)map;
        }
        do {
            json_next(from);
            Text key = json_text(from);
            char *end = (char *)"";
            from->name = key;
            errno = 0;
            int64_t number = map->text_keys ? 0 : strtoll(key, &end, 10);
            if (!map->text_keys && (!*key || *end || errno)) json_problem(from, "is not a whole number, but the keys of this map are");
            if (!json_accept(from, ':')) json_broken(from);
            rt_map_set(map, map->text_keys ? (int64_t)key : number, json_value(from, item));
            from->name = outer;
        } while (json_more(from, '}'));
        return (int64_t)map;
    }
    if (is_type(type, "text")) {
        if (c != '"') json_problem(from, "needs text");
        return (int64_t)json_text(from);
    }
    if (is_type(type, "bool")) {
        if (json_word(from, "true")) return 1;
        if (!json_word(from, "false")) json_problem(from, "needs true or false");
        return 0;
    }
    if (is_type(type, "int") || is_type(type, "float")) {
        bool is_int = is_type(type, "int");
        if (c != '-' && (c < '0' || c > '9')) json_problem(from, is_int ? "needs a whole number" : "needs a number");
        Text start = from->at;
        bool is_whole = json_number(from);
        errno = 0;
        if (is_int) {
            int64_t number = strtoll(start, NULL, 10);
            if (!is_whole || errno) json_problem(from, is_whole ? "is too large" : "needs a whole number");
            return number;
        }
        double number = strtod(start, NULL);
        int64_t item;
        memcpy(&item, &number, 8);
        return item;
    }
    if (type[strcspn(type, "]}:?")] == '?' && json_word(from, "null")) return 0;
    if (is_type(type, "Time")) {
        Text text = c == '"' ? json_text(from) : "";
        if (strlen(text) < 10 || text[4] != '-' || text[7] != '-') json_problem(from, "needs a date as text, such as \"2026-12-21\" or \"2026-12-21 14:30\"");
        return (int64_t)text_time(text);
    }
    return json_model(from, find_shape(type));
}

int64_t rt_from_json(Text text, Text type, int line) {
    Reader from = {text, text, "", line, 0};
    int64_t result = json_value(&from, type);
    if (json_next(&from)) json_broken(&from);
    return result;
}

/* Databases: SQLite, which Windows and macOS bring along and nearly every Linux has. */
typedef void *Database, *Statement;

#define SQLITE_FUNCTIONS(F) \
    F(int, open_v2, (Text, Database *, int, Text)) \
    F(int, exec, (Database, Text, void *, void *, char **)) \
    F(int, prepare_v2, (Database, Text, int, Statement *, Text *)) \
    F(int, bind_int64, (Statement, int, int64_t)) \
    F(int, bind_double, (Statement, int, double)) \
    F(int, bind_text, (Statement, int, Text, int, void *)) \
    F(int, bind_parameter_count, (Statement)) \
    F(int, step, (Statement)) \
    F(int, finalize, (Statement)) \
    F(int, changes, (Database)) \
    F(int, busy_timeout, (Database, int)) \
    F(int, column_type, (Statement, int)) \
    F(int64_t, column_int64, (Statement, int)) \
    F(double, column_double, (Statement, int)) \
    F(const unsigned char *, column_text, (Statement, int)) \
    F(int64_t, last_insert_rowid, (Database)) \
    F(Text, errmsg, (Database))

#define DECLARE_SQLITE(result, name, inputs) static result(*sql_##name) inputs;
SQLITE_FUNCTIONS(DECLARE_SQLITE)
enum { SQL_ROW = 100, SQL_DONE = 101, SQL_NULL = 5 };

typedef struct Table {
    struct Table *next;
    Text path;
    Database database;
    Shape *shape;
    int64_t id;        /* which field is the id */
    Text columns;      /* "id","name" */
    struct Link *link; /* the connection, for a table in PostgreSQL */
} Table;

static Table *tables;

static void load_sqlite(int line) {
    if (sql_errmsg) return;
#ifdef _WIN32
    HMODULE library = LoadLibraryExW(L"winsqlite3.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define FIND_SQLITE(name) (void *)GetProcAddress(library, name)
#else
#ifdef __APPLE__
    void *library = dlopen("/usr/lib/libsqlite3.dylib", RTLD_NOW);
#else
    void *library = dlopen("libsqlite3.so.0", RTLD_NOW);
#endif
#define FIND_SQLITE(name) dlsym(library, name)
#endif
    if (!library) rt_fail("tables need SQLite, which is not on this computer; on Linux, install the package libsqlite3-0 or sqlite-libs", line);
#define LOAD_SQLITE(result, name, inputs) sql_##name = (result(*) inputs)FIND_SQLITE("sqlite3_" #name);
    SQLITE_FUNCTIONS(LOAD_SQLITE)
}

RARE static void database_problem(Database database, Text what, int line) {
    rt_fail(rt_join(what, rt_copy(sql_errmsg(database))), line);
}

static void run_sql(Database database, Text sql, int line) {
    if (sql_exec(database, sql, NULL, NULL, NULL)) database_problem(database, "the database cannot do this: ", line);
}

static Statement prepare(Table *table, Text sql, Text what, int line) {
    Statement statement = NULL;
    if (sql_prepare_v2(table->database, sql, -1, &statement, NULL)) database_problem(table->database, what, line);
    return statement;
}

/* One step, or NULL in place of the statement if there is nothing more */
static bool step(Table *table, Statement statement, int line) {
    int result = sql_step(statement);
    if (result == SQL_ROW) return true;
    if (result != SQL_DONE) {
        Text message = rt_copy(sql_errmsg(table->database));
        sql_finalize(statement);
        if (!strncmp(message, "UNIQUE constraint failed: ", 26)) { /* "User.email" or "User.name, User.city" */
            Buffer fields = {0};
            for (Text at = message + 26; *at;) {
                at += strspn(at, " ,");
                size_t length = strcspn(at, ",");
                Text dot = memchr(at, '.', length);
                Text field = dot ? dot + 1 : at;
                put_text(&fields, fields.length ? " and " : "");
                put(&fields, field, length - (size_t)(field - at));
                at += length;
            }
            next_status = 409;
            rt_fail(rt_join(rt_join(rt_join("another ", table->shape->name), " already has this "), take_text(&fields)), line);
        }
        rt_fail(rt_join("the database cannot do this: ", message), line);
    }
    sql_finalize(statement);
    return false;
}

static Text quoted(Text name) {
    return rt_join(rt_join("\"", name), "\"");
}

static Text column_type(Text type) {
    return is_type(type, "text") || is_type(type, "Time") ? " TEXT" : is_type(type, "float") ? " REAL" : " INTEGER";
}

/* A Time is kept as text such as 2026-12-21 14:30:00, which sorts in time order */
static Text time_text(int64_t *time) {
    char text[64];
    write_text(text, sizeof text, "%04lld-%02lld-%02lld %02lld:%02lld:%02lld", (long long)time[0], (long long)time[1],
               (long long)time[2], (long long)time[3], (long long)time[4], (long long)time[5]);
    return rt_copy(text);
}

static int64_t *text_time(Text text) {
    int64_t *time = rt_alloc(6 * 8, false);
    int64_t parts[6] = {1970, 1, 1, 0, 0, 0};
    for (int i = 0; i < 6 && *text; i++) { /* 2026-12-21 14:30:00 */
        char *end;
        long long number = strtoll(text, &end, 10);
        if (end == text) break;
        parts[i] = i ? (number < 0 ? -number : number) : number;
        text = end + (*end ? 1 : 0);
    }
    memcpy(time, parts, sizeof parts);
    return time;
}

/* PostgreSQL, for table("postgres://user:password@host/name", Model). libpq comes from the system, like SQLite. */
#define PG_FUNCTIONS(F) \
    F(void *, PQconnectdb, (const char *)) \
    F(int, PQstatus, (const void *)) \
    F(char *, PQerrorMessage, (const void *)) \
    F(void *, PQexecParams, (void *, const char *, int, const unsigned int *, const char *const *, const int *, const int *, int)) \
    F(int, PQresultStatus, (const void *)) \
    F(int, PQntuples, (const void *)) \
    F(char *, PQgetvalue, (const void *, int, int)) \
    F(int, PQgetisnull, (const void *, int, int)) \
    F(char *, PQcmdTuples, (void *)) \
    F(char *, PQresultErrorField, (const void *, int)) \
    F(void, PQclear, (void *)) \
    F(void, PQfinish, (void *))

#define DECLARE_PG(result, name, inputs) static result(*pg_##name) inputs;
PG_FUNCTIONS(DECLARE_PG)
enum { PG_COMMAND_OK = 1, PG_TUPLES_OK = 2, PG_SQLSTATE = 'C', PG_DETAIL = 'D' };

typedef struct Link {
    void *connection;
    int depth; /* how many all_or_nothing are inside each other */
} Link;

static void load_postgres(int line) {
    if (pg_PQconnectdb) return;
#ifdef _WIN32
    HMODULE library = LoadLibraryW(L"libpq.dll");
    for (int version = 18; !library && version >= 12; version--) {
        char place[96];
        write_text(place, sizeof place, "C:\\Program Files\\PostgreSQL\\%d\\bin\\libpq.dll", version);
        library = LoadLibraryExW(wide(place), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
#define FIND_PG(name) (void *)GetProcAddress(library, name)
#else
    const char *places[] = {"libpq.so.5", "/opt/homebrew/opt/libpq/lib/libpq.5.dylib", "/usr/local/opt/libpq/lib/libpq.5.dylib",
                            "/Applications/Postgres.app/Contents/Versions/latest/lib/libpq.5.dylib",
                            "/opt/homebrew/opt/postgresql@17/lib/postgresql@17/libpq.5.dylib",
                            "/opt/homebrew/opt/postgresql@16/lib/postgresql@16/libpq.5.dylib"};
    void *library = NULL;
    for (size_t i = 0; !library && i < sizeof places / sizeof *places; i++) library = dlopen(places[i], RTLD_NOW);
#define FIND_PG(name) dlsym(library, name)
#endif
    if (!library) {
        rt_fail("tables in PostgreSQL need libpq. On Linux, install the package libpq5 (or libpq); on a Mac: brew install libpq; "
                "on Windows, install PostgreSQL, or put libpq.dll and the files beside it next to the program", line);
    }
    bool found = true;
#define LOAD_PG(result, name, inputs) found &= (pg_##name = (result(*) inputs)FIND_PG(#name)) != NULL;
    PG_FUNCTIONS(LOAD_PG)
    if (!found) {
        pg_PQconnectdb = NULL;
        rt_fail("this libpq is too old for Kurz", line);
    }
}

/* postgres://ana:secret@host/shop without the password, for messages */
static Text without_password(Text address) {
    Text start = strstr(address, "://"), at = strrchr(address, '@');
    if (!start || !at || at < start) return address;
    return rt_join(copy_part(address, (size_t)(start + 3 - address)), at + 1);
}

/* Runs SQL with $1, $2... for the values. NULL if it failed and quietly is true. */
static void *pg_run(Table *table, Text sql, Text *values, int count, Text what, bool quietly, int line) {
    void *result = pg_PQexecParams(table->link->connection, sql, count, NULL, (const char *const *)values, NULL, NULL, 0);
    int status = result ? pg_PQresultStatus(result) : -1;
    if (status == PG_COMMAND_OK || status == PG_TUPLES_OK) return result;
    Text state = result && pg_PQresultErrorField(result, PG_SQLSTATE) ? rt_copy(pg_PQresultErrorField(result, PG_SQLSTATE)) : "";
    Text detail = result && pg_PQresultErrorField(result, PG_DETAIL) ? rt_copy(pg_PQresultErrorField(result, PG_DETAIL)) : "";
    Text message = rt_trim(rt_copy(pg_PQerrorMessage(table->link->connection)));
    if (result) pg_PQclear(result);
    if (quietly) return NULL;
    if (!strcmp(state, "23505")) { /* Key (email)=(ana@x.org) already exists. */
        Text key = strstr(detail, "Key (");
        Text fields = key ? rt_replace(copy_part(key + 5, strcspn(key + 5, ")")), ", ", " and ") : "value";
        next_status = 409;
        rt_fail(rt_join(rt_join(rt_join("another ", table->shape->name), " already has this "), fields), line);
    }
    if (!strncmp(message, "ERROR:", 6)) message = rt_trim(message + 6);
    rt_fail(rt_join(what, message), line);
}

static void pg_do(Table *table, Text sql, int line) {
    pg_PQclear(pg_run(table, sql, NULL, 0, "the database cannot do this: ", false, line));
}

static Text pg_value(int64_t item, Text type) {
    if (is_type(type, "Time")) return time_text((int64_t *)item);
    if (is_type(type, "text")) return (Text)item;
    if (is_type(type, "bool")) return item & 1 ? "1" : "0";
    if (is_type(type, "float")) {
        char text[40];
        write_text(text, sizeof text, "%.17g", as_decimal(item));
        return rt_copy(text);
    }
    return rt_int_text(item);
}

static int64_t *pg_row(Table *table, void *result, int row) {
    Shape *shape = table->shape;
    int64_t *item = rt_alloc((size_t)shape->count * 8, true);
    for (int i = 0; i < shape->count; i++) {
        Text type = shape->fields[i].type;
        if (pg_PQgetisnull(result, row, i)) {
            if (shape->fields[i].has_default) set_default(shape - shapes, i, &item[i]);
            else if (is_type(type, "text")) item[i] = (int64_t)"";
            else if (is_type(type, "Time")) item[i] = (int64_t)text_time("");
            continue;
        }
        Text value = pg_PQgetvalue(result, row, i);
        if (is_type(type, "Time")) {
            item[i] = (int64_t)text_time(value);
        } else if (is_type(type, "text")) {
            item[i] = (int64_t)rt_copy(value);
        } else if (is_type(type, "float")) {
            double number = strtod(value, NULL);
            memcpy(&item[i], &number, 8);
        } else {
            item[i] = strtoll(value, NULL, 10);
        }
    }
    return item;
}

static List *pg_rows(Table *table, void *result) {
    List *rows = rt_list(0, true);
    for (int row = 0; row < pg_PQntuples(result); row++) rt_list_add(rows, (int64_t)pg_row(table, result, row));
    pg_PQclear(result);
    return rows;
}

/* ? becomes $1, $2 and so on, except in 'text' */
static Text numbered(Text sql, int *count) {
    Buffer out = {0};
    bool is_quoted = false;
    *count = 0;
    for (Text c = sql; *c; c++) {
        if (*c == '\'') is_quoted = !is_quoted;
        if (*c == '?' && !is_quoted) {
            char mark[16];
            write_text(mark, sizeof mark, "$%d", ++*count);
            put_text(&out, mark);
        } else {
            put(&out, c, 1);
        }
    }
    return take_text(&out);
}

static Text *pg_values(int count) {
    return rt_alloc((size_t)(count ? count : 1) * sizeof(Text), true);
}

static Table *postgres_table(Text path, Text model, int line) {
    load_postgres(line);
    Link *link = NULL;
    for (Table *table = tables; table; table = table->next) {
        if (!table->link || strcmp(table->path, path)) continue;
        link = table->link;
        if (!strcmp(table->shape->name, model)) return table;
    }
    Shape *shape = find_shape(model);
    Table *table = calloc(1, sizeof *table);
    char *path_copy = malloc(strlen(path) + 1);
    if (!table || !path_copy) out_of_memory();
    strcpy(path_copy, path);
    *table = (Table){tables, path_copy, NULL, shape, 0, NULL, link};
    if (!link) {
        void *connection = pg_PQconnectdb(path);
        if (!connection || pg_PQstatus(connection) != 0) {
            Text message = connection ? rt_trim(rt_copy(pg_PQerrorMessage(connection))) : "there is too little memory";
            if (connection) pg_PQfinish(connection);
            rt_fail(rt_join(rt_join("cannot connect to ", without_password(path)), rt_join(": ", message)), line);
        }
        link = calloc(1, sizeof *link);
        if (!link) out_of_memory();
        link->connection = connection;
        table->link = link;
        pg_do(table, "SET client_min_messages TO warning", line); /* no notes such as "already exists, skipping" */
    }
    Buffer create = {0}, columns = {0};
    put_text(&create, "CREATE TABLE IF NOT EXISTS ");
    put_text(&create, quoted(model));
    for (int64_t i = 0; i < shape->count; i++) {
        Text name = quoted(shape->fields[i].name), type = shape->fields[i].type;
        bool is_id = strcmp(shape->fields[i].name, "id") == 0;
        if (is_id) table->id = i;
        put_text(&create, i ? ", " : " (");
        put_text(&create, name);
        put_text(&create, is_id ? " BIGSERIAL PRIMARY KEY" : is_type(type, "text") || is_type(type, "Time") ? " TEXT"
                                  : is_type(type, "float") ? " DOUBLE PRECISION" : " BIGINT");
        put_text(&columns, i ? ", " : "");
        put_text(&columns, name);
    }
    put_text(&create, ")");
    table->columns = columns.data;
    pg_do(table, take_text(&create), line);
    /* fields that are new since the table was made */
    Text *values = pg_values(1);
    values[0] = model;
    void *result = pg_run(table, "SELECT column_name FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = $1",
                          values, 1, "cannot read the table: ", false, line);
    List *old = rt_list(0, true);
    for (int row = 0; row < pg_PQntuples(result); row++) rt_list_add(old, (int64_t)rt_copy(pg_PQgetvalue(result, row, 0)));
    pg_PQclear(result);
    for (int64_t i = 0; i < shape->count; i++) {
        if (rt_list_find(old, (int64_t)shape->fields[i].name, TEXT_ITEMS) >= 0) continue;
        Text type = shape->fields[i].type;
        Text sql = rt_join(rt_join("ALTER TABLE ", quoted(model)), rt_join(" ADD COLUMN ", quoted(shape->fields[i].name)));
        pg_do(table, rt_join(sql, is_type(type, "text") || is_type(type, "Time") ? " TEXT" : is_type(type, "float") ? " DOUBLE PRECISION" : " BIGINT"), line);
    }
    tables = table;
    return table;
}

static List *pg_where(Table *table, Text sql, List *items, Text types, int line) {
    int count;
    sql = numbered(sql, &count);
    if (count != rt_length(items)) {
        char message[96];
        write_text(message, sizeof message, "this condition has %d question marks, but got %d values", count, (int)items->length);
        rt_fail(message, line);
    }
    Text *values = pg_values(count);
    for (int i = 0; i < count; i++) {
        values[i] = pg_value(item_at(items, i), types);
        types = after_type(types) + 1;
    }
    return pg_rows(table, pg_run(table, sql, values, count, "this condition is not correct: ", false, line));
}

static int64_t *pg_find(Table *table, int64_t id, int line) {
    Text sql = rt_join(rt_join(rt_join("SELECT ", table->columns), " FROM "), rt_join(quoted(table->shape->name), " WHERE id = $1"));
    Text *values = pg_values(1);
    values[0] = rt_int_text(id);
    List *rows = pg_rows(table, pg_run(table, sql, values, 1, "cannot read the table: ", false, line));
    return rows->length ? (int64_t *)item_at(rows, 0) : NULL;
}

static int64_t pg_add(Table *table, int64_t *item, int line) {
    Shape *shape = table->shape;
    bool is_new = item[table->id] == 0;
    Buffer sql = {0}, marks = {0};
    Text *values = pg_values((int)shape->count);
    int count = 0;
    put_text(&sql, "INSERT INTO ");
    put_text(&sql, quoted(shape->name));
    for (int64_t i = 0; i < shape->count; i++) {
        if (i == table->id && is_new) continue;
        char mark[16];
        write_text(mark, sizeof mark, "%s$%d", count ? ", " : "", count + 1);
        put_text(&sql, count ? ", " : " (");
        put_text(&sql, quoted(shape->fields[i].name));
        put_text(&marks, mark);
        values[count++] = pg_value(item[i], shape->fields[i].type);
    }
    if (count) {
        put_text(&sql, ") VALUES (");
        put_text(&sql, marks.data);
        put_text(&sql, ")");
    } else {
        put_text(&sql, " DEFAULT VALUES");
    }
    free(marks.data);
    put_text(&sql, " RETURNING id");
    void *result = pg_run(table, take_text(&sql), values, count, "cannot add to the table: ", false, line);
    int64_t id = strtoll(pg_PQgetvalue(result, 0, 0), NULL, 10);
    pg_PQclear(result);
    if (!is_new) { /* the next new id comes after this one */
        Text *name = pg_values(1);
        name[0] = quoted(shape->name);
        Text setting = rt_join(rt_join("SELECT setval(pg_get_serial_sequence($1, 'id'), GREATEST((SELECT MAX(id) FROM ", quoted(shape->name)), "), 1))");
        pg_PQclear(pg_run(table, setting, name, 1, "cannot add to the table: ", false, line));
    }
    item[table->id] = id;
    return id;
}

static bool pg_changed(Table *table, Text sql, Text *values, int count, Text what, int line) {
    void *result = pg_run(table, sql, values, count, what, false, line);
    bool changed = strcmp(pg_PQcmdTuples(result), "0") != 0;
    pg_PQclear(result);
    return changed;
}

static bool pg_save(Table *table, int64_t *item, int line) {
    Shape *shape = table->shape;
    Buffer sql = {0};
    Text *values = pg_values((int)shape->count + 1);
    put_text(&sql, "UPDATE ");
    put_text(&sql, quoted(shape->name));
    for (int64_t i = 0; i < shape->count; i++) {
        char mark[16];
        write_text(mark, sizeof mark, " = $%d", (int)i + 1);
        put_text(&sql, i ? ", " : " SET ");
        put_text(&sql, quoted(shape->fields[i].name));
        put_text(&sql, mark);
        values[i] = pg_value(item[i], shape->fields[i].type);
    }
    char mark[24];
    write_text(mark, sizeof mark, " WHERE id = $%d", (int)shape->count + 1);
    put_text(&sql, mark);
    values[shape->count] = rt_int_text(item[table->id]);
    return pg_changed(table, take_text(&sql), values, (int)shape->count + 1, "cannot save to the table: ", line);
}

static void pg_changes(Table *table, int step, int line) {
    char sql[64];
    Link *link = table->link;
    if (step > 0) {
        if (link->depth) write_text(sql, sizeof sql, "SAVEPOINT kurz%d", link->depth);
        else write_text(sql, sizeof sql, "BEGIN");
        pg_do(table, sql, line);
        link->depth++;
        return;
    }
    if (link->depth > 0) link->depth--;
    if (step == 0) {
        if (link->depth) write_text(sql, sizeof sql, "RELEASE SAVEPOINT kurz%d", link->depth);
        else write_text(sql, sizeof sql, "COMMIT");
        pg_do(table, sql, line);
        return;
    }
    Text message = problem; /* what went wrong must still be there afterwards */
    if (link->depth) {
        write_text(sql, sizeof sql, "ROLLBACK TO SAVEPOINT kurz%d", link->depth);
        pg_do(table, sql, line);
        write_text(sql, sizeof sql, "RELEASE SAVEPOINT kurz%d", link->depth);
        pg_do(table, sql, line);
    } else {
        pg_do(table, "ROLLBACK", line);
    }
    problem = message;
}

Table *rt_table(Text path, Text model, int line) {
    if (!strncmp(path, "postgres://", 11) || !strncmp(path, "postgresql://", 13)) return postgres_table(path, model, line);
    load_sqlite(line);
    bool is_memory = strcmp(path, ":memory:") == 0;
    Database database = NULL;
    for (Table *table = tables; table && !is_memory; table = table->next) {
        if (strcmp(table->path, path)) continue;
        database = table->database;
        if (strcmp(table->shape->name, model) == 0) return table;
    }
    if (!database) {
        if (sql_open_v2(path, &database, 6 /* read, write and create */, NULL)) {
            rt_fail(rt_join(rt_join("cannot open the database ", path), rt_join(": ", rt_copy(sql_errmsg(database)))), line);
        }
        sql_busy_timeout(database, 5000);
    }
    Shape *shape = find_shape(model);
    Table *table = calloc(1, sizeof *table);
    char *path_copy = malloc(strlen(path) + 1);
    if (!table || !path_copy) out_of_memory();
    strcpy(path_copy, path);
    *table = (Table){tables, path_copy, database, shape, 0, NULL};
    Buffer create = {0}, columns = {0};
    put_text(&create, "CREATE TABLE IF NOT EXISTS ");
    put_text(&create, quoted(model));
    for (int64_t i = 0; i < shape->count; i++) {
        Text name = quoted(shape->fields[i].name);
        bool is_id = strcmp(shape->fields[i].name, "id") == 0;
        if (is_id) table->id = i;
        put_text(&create, i ? ", " : " (");
        put_text(&create, name);
        put_text(&create, is_id ? " INTEGER PRIMARY KEY AUTOINCREMENT" : column_type(shape->fields[i].type));
        put_text(&columns, i ? ", " : "");
        put_text(&columns, name);
    }
    put_text(&create, ")");
    table->columns = columns.data;
    run_sql(database, take_text(&create), line);
    /* fields that are new since the file was made */
    List *old = rt_list(0, true);
    Statement statement = prepare(table, rt_join(rt_join("PRAGMA table_info(", quoted(model)), ")"), "cannot read the table: ", line);
    while (step(table, statement, line)) rt_list_add(old, (int64_t)rt_copy((Text)sql_column_text(statement, 1)));
    for (int64_t i = 0; i < shape->count; i++) {
        if (rt_list_find(old, (int64_t)shape->fields[i].name, TEXT_ITEMS) >= 0) continue;
        Text sql = rt_join(rt_join("ALTER TABLE ", quoted(model)), " ADD COLUMN ");
        run_sql(database, rt_join(rt_join(sql, quoted(shape->fields[i].name)), column_type(shape->fields[i].type)), line);
    }
    tables = table;
    return table;
}

static void bind_value(Statement statement, int place, int64_t item, Text type) {
    if (is_type(type, "Time")) sql_bind_text(statement, place, time_text((int64_t *)item), -1, (void *)-1);
    else if (is_type(type, "text")) sql_bind_text(statement, place, (Text)item, -1, (void *)-1 /* SQLite makes a copy */);
    else if (is_type(type, "float")) sql_bind_double(statement, place, as_decimal(item));
    else sql_bind_int64(statement, place, is_type(type, "bool") ? item & 1 : item);
}

static int64_t *read_row(Table *table, Statement statement) {
    Shape *shape = table->shape;
    int64_t *item = rt_alloc((size_t)shape->count * 8, true);
    for (int i = 0; i < shape->count; i++) {
        Text type = shape->fields[i].type;
        if (sql_column_type(statement, i) == SQL_NULL) {
            if (shape->fields[i].has_default) set_default(shape - shapes, i, &item[i]);
            else if (is_type(type, "text")) item[i] = (int64_t)"";
            else if (is_type(type, "Time")) item[i] = (int64_t)text_time("");
        } else if (is_type(type, "Time")) {
            item[i] = (int64_t)text_time((Text)sql_column_text(statement, i));
        } else if (is_type(type, "text")) {
            item[i] = (int64_t)rt_copy((Text)sql_column_text(statement, i));
        } else if (is_type(type, "float")) {
            double number = sql_column_double(statement, i);
            memcpy(&item[i], &number, 8);
        } else {
            item[i] = sql_column_int64(statement, i);
        }
    }
    return item;
}

/* condition: such as "age > ?", with a value and a type for each question mark */
List *rt_table_where(Table *table, Text condition, List *values, Text types, int line) {
    Buffer sql = {0};
    bool is_postgres = table->link != NULL;
    put_text(&sql, "SELECT ");
    put_text(&sql, table->columns);
    put_text(&sql, " FROM ");
    put_text(&sql, quoted(table->shape->name));
    /* the condition can end with order by and limit, as in SQL */
    Text lower = rt_lower(condition);
    size_t end = 0;
    for (bool is_quoted = false; lower[end]; end++) {
        if (lower[end] == '\'') is_quoted = !is_quoted;
        bool starts = !end || lower[end - 1] == ' ';
        if (!is_quoted && starts && (!strncmp(lower + end, "order by ", 9) || !strncmp(lower + end, "limit ", 6))) break;
    }
    Text test = rt_trim(copy_part(condition, end)), rest = condition + end;
    if (*test) {
        put_text(&sql, " WHERE (");
        put_text(&sql, test);
        put_text(&sql, ")");
    }
    if (strncmp(lower + end, "order by ", 9)) put_text(&sql, " ORDER BY id");
    if (*rest) {
        put_text(&sql, " ");
        put_text(&sql, rest);
    }
    if (is_postgres) return pg_where(table, take_text(&sql), values, types, line);
    Statement statement = prepare(table, take_text(&sql), "this condition is not correct: ", line);
    int count = sql_bind_parameter_count(statement);
    if (count != rt_length(values)) {
        sql_finalize(statement);
        char message[96];
        write_text(message, sizeof message, "this condition has %d question marks, but got %d values", count, (int)values->length);
        rt_fail(message, line);
    }
    for (int i = 0; i < count; i++) {
        bind_value(statement, i + 1, item_at(values, i), types);
        types = after_type(types) + 1;
    }
    List *result = rt_list(0, true);
    while (step(table, statement, line)) rt_list_add(result, (int64_t)read_row(table, statement));
    return result;
}

static int64_t *find_row(Table *table, int64_t id, int line) {
    if (table->link) return pg_find(table, id, line);
    Text sql = rt_join(rt_join(rt_join("SELECT ", table->columns), " FROM "), rt_join(quoted(table->shape->name), " WHERE id = ?"));
    Statement statement = prepare(table, sql, "cannot read the table: ", line);
    sql_bind_int64(statement, 1, id);
    if (!step(table, statement, line)) return NULL;
    int64_t *item = read_row(table, statement);
    sql_finalize(statement);
    return item;
}

RARE static void no_row(Table *table, int64_t id, int line) {
    next_status = 404;
    rt_fail(rt_join(rt_join("there is no ", table->shape->name), rt_join(" with the id ", rt_int_text(id))), line);
}

int64_t *rt_table_get(Table *table, int64_t id, int line) {
    int64_t *item = find_row(table, id, line);
    if (!item) no_row(table, id, line);
    return item;
}

int64_t rt_table_has(Table *table, int64_t id, int line) {
    return find_row(table, id, line) != NULL;
}

/* Adds an item and gives back its id. An id of 0 means the next free one, which is also put in the item. */
int64_t rt_table_add(Table *table, int64_t *item, int line) {
    if (table->link) return pg_add(table, item, line);
    Shape *shape = table->shape;
    bool is_new = item[table->id] == 0;
    Buffer sql = {0}, marks = {0};
    put_text(&sql, "INSERT INTO ");
    put_text(&sql, quoted(shape->name));
    for (int64_t i = 0; i < shape->count; i++) {
        if (i == table->id && is_new) continue;
        put_text(&sql, marks.length ? ", " : " (");
        put_text(&sql, quoted(shape->fields[i].name));
        put_text(&marks, marks.length ? ", ?" : "?");
    }
    if (marks.length) {
        put_text(&sql, ") VALUES (");
        put_text(&sql, marks.data);
        put_text(&sql, ")");
    } else {
        put_text(&sql, " DEFAULT VALUES");
    }
    free(marks.data);
    Statement statement = prepare(table, take_text(&sql), "cannot add to the table: ", line);
    int place = 1;
    for (int64_t i = 0; i < shape->count; i++) {
        if (i != table->id || !is_new) bind_value(statement, place++, item[i], shape->fields[i].type);
    }
    step(table, statement, line);
    if (is_new) item[table->id] = sql_last_insert_rowid(table->database);
    return item[table->id];
}

void rt_table_save(Table *table, int64_t *item, int line) {
    if (table->link) {
        if (!pg_save(table, item, line)) no_row(table, item[table->id], line);
        return;
    }
    Shape *shape = table->shape;
    Buffer sql = {0};
    put_text(&sql, "UPDATE ");
    put_text(&sql, quoted(shape->name));
    for (int64_t i = 0; i < shape->count; i++) {
        put_text(&sql, i ? ", " : " SET ");
        put_text(&sql, quoted(shape->fields[i].name));
        put_text(&sql, " = ?");
    }
    put_text(&sql, " WHERE id = ?");
    Statement statement = prepare(table, take_text(&sql), "cannot save to the table: ", line);
    for (int i = 0; i < shape->count; i++) bind_value(statement, i + 1, item[i], shape->fields[i].type);
    sql_bind_int64(statement, (int)shape->count + 1, item[table->id]);
    step(table, statement, line);
    if (!sql_changes(table->database)) no_row(table, item[table->id], line);
}

/* Gives back whether it was there. */
int64_t rt_table_remove(Table *table, int64_t id, int line) {
    if (table->link) {
        Text *values = pg_values(1);
        values[0] = rt_int_text(id);
        return pg_changed(table, rt_join(rt_join("DELETE FROM ", quoted(table->shape->name)), " WHERE id = $1"), values, 1,
                          "cannot change the table: ", line);
    }
    Text sql = rt_join(rt_join("DELETE FROM ", quoted(table->shape->name)), " WHERE id = ?");
    Statement statement = prepare(table, sql, "cannot change the table: ", line);
    sql_bind_int64(statement, 1, id);
    step(table, statement, line);
    return sql_changes(table->database) > 0;
}

/* users.unique("email"), users.index("age"), and with several fields: "name, city" */
static void make_index(Table *table, Text fields, bool is_unique, int line) {
    Buffer sql = {0}, name = {0};
    put_text(&name, table->shape->name);
    put_text(&sql, is_unique ? "CREATE UNIQUE INDEX IF NOT EXISTS " : "CREATE INDEX IF NOT EXISTS ");
    Buffer columns = {0};
    for (Text at = fields; *at;) {
        at += strspn(at, " ,");
        size_t length = strcspn(at, " ,");
        if (!length) break;
        Text field = copy_part(at, length);
        bool found = false;
        for (int64_t i = 0; i < table->shape->count; i++) found |= !strcmp(table->shape->fields[i].name, field);
        if (!found) rt_fail(rt_join(rt_join(rt_join(table->shape->name, " has no field \""), field), "\""), line);
        put_text(&columns, columns.length ? ", " : "");
        put_text(&columns, quoted(field));
        put_text(&name, "_");
        put_text(&name, field);
        at += length;
    }
    if (!columns.length) rt_fail("this needs the names of fields, such as \"email\"", line);
    put_text(&name, is_unique ? "_unique" : "_index");
    put_text(&sql, quoted(take_text(&name)));
    put_text(&sql, " ON ");
    put_text(&sql, quoted(table->shape->name));
    put_text(&sql, " (");
    put_text(&sql, take_text(&columns));
    put_text(&sql, ")");
    Text made = take_text(&sql);
    bool worked;
    if (table->link) {
        void *result = pg_run(table, made, NULL, 0, "", true, line);
        worked = result != NULL;
        if (result) pg_PQclear(result);
    } else {
        worked = !sql_exec(table->database, made, NULL, NULL, NULL);
    }
    if (!worked) {
        if (is_unique) {
            rt_fail(rt_join(rt_join(rt_join("cannot make ", fields), " unique, because some of the "), rt_join(table->shape->name, " items already share it")), line);
        }
        if (table->link) rt_fail(rt_join("the database cannot do this: ", rt_trim(rt_copy(pg_PQerrorMessage(table->link->connection)))), line);
        database_problem(table->database, "the database cannot do this: ", line);
    }
}

void rt_table_unique(Table *table, Text fields, int line) {
    make_index(table, fields, true, line);
}

void rt_table_index(Table *table, Text fields, int line) {
    make_index(table, fields, false, line);
}

int64_t rt_table_count(Table *table, int line) {
    if (table->link) {
        void *result = pg_run(table, rt_join("SELECT COUNT(*) FROM ", quoted(table->shape->name)), NULL, 0, "cannot read the table: ", false, line);
        int64_t count = strtoll(pg_PQgetvalue(result, 0, 0), NULL, 10);
        pg_PQclear(result);
        return count;
    }
    Statement statement = prepare(table, rt_join("SELECT COUNT(*) FROM ", quoted(table->shape->name)), "cannot read the table: ", line);
    step(table, statement, line);
    int64_t count = sql_column_int64(statement, 0);
    sql_finalize(statement);
    return count;
}

/* Changes that are kept together or not at all. They can be inside each other. */
void rt_changes_start(Table *table, int line) {
    if (table->link) {
        pg_changes(table, 1, line);
        return;
    }
    run_sql(table->database, "SAVEPOINT kurz", line);
}

void rt_changes_keep(Table *table, int line) {
    if (table->link) {
        pg_changes(table, 0, line);
        return;
    }
    run_sql(table->database, "RELEASE kurz", line);
}

void rt_changes_undo(Table *table, int line) {
    if (table->link) {
        pg_changes(table, -1, line);
        return;
    }
    Text message = problem; /* what went wrong must still be there afterwards */
    run_sql(table->database, "ROLLBACK TO kurz; RELEASE kurz", line);
    problem = message;
}

RARE void rt_fail_again(void) {
    next_status = problem_status;
    rt_fail(problem, problem_line);
}

/* The web. Request and Response have the same layout as the models in the compiler's WEB text. */
typedef struct Request {
    Text method, path, text;
    Map *values, *query, *headers;
    int64_t id; /* the :id of the route, if it is a whole number, or 0 */
    Map *cookies, *form;
    List *files; /* of Upload */
} Request;

typedef struct Response {
    int64_t status;
    Text text;
    Map *headers;
    Text file; /* a file to send in place of the text */
} Response;

/* A file that came with a request. It waits in a temporary file until the next request. */
typedef struct Upload {
    Text field, name, type;
    int64_t size;
    Text place;
} Upload;

static bool is_token(Text text) {
    return *text && !text[strspn(text, "!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")];
}

static void check_headers(Map *headers, int line) {
    for (int64_t i = -1; (i = rt_map_next(headers, i + 1)) >= 0;) {
        Text key = (Text)headers->entries[i].key;
        if (!is_token(key) || strpbrk((Text)headers->entries[i].value, strcmp(rt_lower(key), "set-cookie") ? "\r\n" : "\r")) {
            rt_fail(rt_join("this header is not allowed: ", (Text)headers->entries[i].key), line);
        }
    }
}

static bool has_header(Map *headers, Text name) {
    for (int64_t i = -1; (i = rt_map_next(headers, i + 1)) >= 0;) {
        if (!strcmp(rt_lower((Text)headers->entries[i].key), name)) return true;
    }
    return false;
}

/* A new private folder for the files that are exchanged with curl */
static Text temporary_folder(int line) {
#ifdef _WIN32
    wchar_t folder[MAX_PATH + 1];
    char name[4 * MAX_PATH + 64];
    GetTempPathW(MAX_PATH + 1, folder);
    size_t length = (size_t)WideCharToMultiByte(CP_UTF8, 0, folder, -1, name, sizeof name, NULL, NULL) - 1;
    write_text(name + length, sizeof name - length, "kurz%016llx", (unsigned long long)rt_random_bits());
    if (!CreateDirectoryW(wide(name), NULL)) rt_fail("cannot make a temporary folder", line);
#else
    char name[] = "/tmp/kurzXXXXXX";
    if (!mkdtemp(name)) rt_fail("cannot make a temporary folder", line);
#endif
    return rt_copy(name);
}

static bool write_file(Text path, Text text) {
    FILE *file = open_file(path, "wb");
    size_t length = strlen(text);
    bool written = file && fwrite(text, 1, length, file) == length;
    if (file && fclose(file)) written = false;
    return written;
}

/* The contents of a file, or NULL if it is not there or not text */
static Text read_file(Text path) {
    FILE *file = open_file(path, "rb");
    if (!file) return NULL;
    Buffer data = {0};
    char part[4096];
    size_t count;
    while ((count = fread(part, 1, sizeof part, file)) > 0) put(&data, part, count);
    fclose(file);
    size_t length = data.length;
    Text text = take_text(&data);
    return strlen(text) == length ? text : NULL;
}

/* A request that curl is working on. The texts are not Kurz's own, because nothing in the program refers to them. */
typedef struct Sending {
    Program program;
    char *folder, *url;
    int64_t code;
    bool has_ended;
} Sending;

static Sending *sendings;
static int64_t sending_count;

static char *keep_text(Text text) {
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    if (!copy) out_of_memory();
    return memcpy(copy, text, size);
}

/* Takes away the files that were exchanged with curl */
static void clean_up(Sending *sending) {
    static const char *const names[] = {"/sent", "/headers", "/answer", "/answer_headers", "/log"};
    for (int i = 0; i < 5; i++) rt_delete_file(rt_join(sending->folder, names[i]));
#ifdef _WIN32
    RemoveDirectoryW(wide(sending->folder));
#else
    rmdir(sending->folder);
#endif
    free(sending->folder);
    free(sending->url);
    sending->folder = sending->url = NULL;
}

/* When the program ends, requests that nobody waited for are stopped */
static void stop_sending(void) {
    for (int64_t i = 0; i < sending_count; i++) {
        Sending *sending = &sendings[i];
        if (!sending->folder) continue;
        if (!sending->has_ended) {
#ifdef _WIN32
            TerminateProcess(sending->program.process, 1);
#else
            kill(sending->program.process, SIGTERM);
#endif
            has_ended(&sending->program, true, &sending->code);
        }
        clean_up(sending);
    }
}

/* Starts a request with the program curl, which comes with Windows and macOS, and gives its number. Headers and text go
   through files, so that other users of the computer cannot see them in its list of programs. */
int64_t rt_send_start(Text method, Text url, Text text, Map *headers, int line) {
    if ((strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) || strpbrk(url, " \"\\\t\r\n")) {
        rt_fail(rt_join(rt_join("\"", url), "\" is not a web address; it must start with https:// or http://"), line);
    }
    if (!is_token(method)) rt_fail("this is not a method, such as GET or POST", line);
    check_headers(headers, line);
    bool is_get = !strcmp(method, "GET");
    Buffer lines = {0};
    for (int64_t i = -1; (i = rt_map_next(headers, i + 1)) >= 0;) {
        put_text(&lines, (Text)headers->entries[i].key);
        put_text(&lines, ": ");
        put_text(&lines, (Text)headers->entries[i].value);
        put_text(&lines, "\n");
    }
    if (*text && !has_header(headers, "content-type")) {
        bool is_json = *text == '{' || *text == '[';
        put_text(&lines, is_json ? "Content-Type: application/json\n" : "Content-Type: text/plain; charset=utf-8\n");
    }
    Text folder = temporary_folder(line), sent = rt_join(folder, "/sent"), header_file = rt_join(folder, "/headers");
    Text answer = rt_join(folder, "/answer"), answer_headers = rt_join(folder, "/answer_headers"), log = rt_join(folder, "/log");
    bool is_ready = write_file(sent, text) && write_file(header_file, take_text(&lines)) && write_file(answer, "");
    Text program = "curl";
#ifdef _WIN32
    wchar_t system_folder[MAX_PATH];
    char system_path[4 * MAX_PATH];
    GetSystemDirectoryW(system_folder, MAX_PATH);
    WideCharToMultiByte(CP_UTF8, 0, system_folder, -1, system_path, sizeof system_path, NULL, NULL);
    program = rt_join(system_path, "\\curl.exe");
#endif
    Text parts[] = {program, "-q", "-sS", "--globoff", "--max-time", "60", "--proto", "=http,https", "--proto-redir", "=http,https",
                    "-H", rt_join("@", header_file), "-D", answer_headers, "-o", answer, "--url", url};
    List *command = rt_list(0, true);
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) rt_list_add(command, (int64_t)parts[i]);
    if (!strcmp(method, "HEAD")) {
        rt_list_add(command, (int64_t)"-I");
    } else if (!is_get || *text) {
        rt_list_add(command, (int64_t)"-X");
        rt_list_add(command, (int64_t)method);
    }
    if (is_get) rt_list_add(command, (int64_t)"-L"); /* only reading follows redirects */
    if (*text) {
        rt_list_add(command, (int64_t)"--data-binary");
        rt_list_add(command, (int64_t)rt_join("@", sent));
    }
    Sending sending = {.folder = keep_text(folder), .url = keep_text(url), .code = is_ready ? -1 : 1};
    sending.has_ended = !is_ready || !start_program(command, "", log, &sending.program);
    if (!sending_count) end_sending = stop_sending;
    if (sending_count % 16 == 0) {
        sendings = realloc(sendings, (size_t)(sending_count + 16) * sizeof *sendings);
        if (!sendings) out_of_memory();
    }
    sendings[sending_count] = sending;
    return sending_count++;
}

int64_t rt_send_ended(int64_t number) {
    Sending *sending = &sendings[number];
    if (!sending->has_ended) sending->has_ended = has_ended(&sending->program, false, &sending->code);
    return sending->has_ended;
}

/* The answer to a request, which is waited for. It can be asked for once. */
Response *rt_send_answer(int64_t number, int line) {
    Sending *sending = &sendings[number];
    if (!sending->has_ended) sending->has_ended = has_ended(&sending->program, true, &sending->code);
    int64_t code = sending->code;
    Text url = rt_copy(sending->url), folder = sending->folder;
    Text body = read_file(rt_join(folder, "/answer")), received = read_file(rt_join(folder, "/answer_headers")), message = read_file(rt_join(folder, "/log"));
    clean_up(sending);
    if (code == -1 || code == 127) rt_fail("the web needs the program curl, which is not on this computer", line);
    if (code) {
        Text reason = message ? strstr(message, ") ") : NULL;
        rt_fail(rt_join(rt_join("cannot reach ", url), rt_join(": ", reason ? rt_trim(reason + 2) : "something went wrong")), line);
    }
    if (!body) rt_fail(rt_join(url, " did not answer with text"), line);
    Response *result = rt_alloc(sizeof *result, true);
    result->text = body;
    result->file = "";
    result->headers = rt_map(true, true);
    /* after a redirect there are several groups of headers; only the last one counts */
    for (Text at = received ? received : ""; *at;) {
        size_t length = strcspn(at, "\r\n");
        if (!strncmp(at, "HTTP/", 5)) {
            result->headers = rt_map(true, true);
            result->status = strtoll(at + strcspn(at, " "), NULL, 10);
        } else if (memchr(at, ':', length)) {
            size_t name = strcspn(at, ":");
            Text value = rt_trim(copy_part(at + name + 1, length - name - 1));
            rt_map_set(result->headers, (int64_t)rt_lower(copy_part(at, name)), (int64_t)value);
        }
        at += length;
        at += strspn(at, "\r\n");
    }
    return result;
}

Response *rt_send(Text method, Text url, Text text, Map *headers, int line) {
    return rt_send_answer(rt_send_start(method, url, text, headers, line), line);
}

/* A server. One loop looks after all the connections, and requests are answered one at a time, so two of them can
   never change the same thing at once. */
#ifdef _WIN32
typedef SOCKET Socket;
#define close_socket closesocket
#define wait_for(list, count) WSAPoll(list, (ULONG)(count), 1000)
static bool would_wait(void) {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}
static void never_wait(Socket socket) {
    u_long yes = 1;
    ioctlsocket(socket, FIONBIO, &yes);
}
#else
typedef int Socket;
#define INVALID_SOCKET (-1)
#define close_socket close
#define wait_for(list, count) poll(list, (nfds_t)(count), 1000)
static bool would_wait(void) {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
static void never_wait(Socket socket) {
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
}
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

enum { MOST_CONNECTIONS = 1000, LONGEST_HEAD = 64 * 1024, LONGEST_BODY = 10 * 1024 * 1024, PATIENCE = 30 };

typedef struct Connection {
    Socket socket;
    Buffer in, out;
    size_t sent;
    time_t last;
    bool closes; /* once everything is sent */
    void *tls;   /* OpenSSL's state of an HTTPS connection */
    bool shaking, wants_out; /* the TLS handshake is not done yet; OpenSSL waits until it can send */
} Connection;

/* HTTPS, with OpenSSL 3 from the system, which a program only loads when it calls use_https */
#define TLS_FUNCTIONS(F) \
    F(const void *, TLS_server_method, (void)) \
    F(void *, SSL_CTX_new, (const void *)) \
    F(long, SSL_CTX_ctrl, (void *, int, long, void *)) \
    F(int, SSL_CTX_use_certificate_chain_file, (void *, const char *)) \
    F(int, SSL_CTX_use_PrivateKey_file, (void *, const char *, int)) \
    F(int, SSL_CTX_check_private_key, (const void *)) \
    F(void *, SSL_new, (void *)) \
    F(int, SSL_set_fd, (void *, int)) \
    F(void, SSL_set_accept_state, (void *)) \
    F(int, SSL_do_handshake, (void *)) \
    F(int, SSL_read, (void *, void *, int)) \
    F(int, SSL_write, (void *, const void *, int)) \
    F(int, SSL_get_error, (const void *, int)) \
    F(void, SSL_free, (void *))

#define DECLARE_TLS(result, name, inputs) static result(*tls_##name) inputs;
TLS_FUNCTIONS(DECLARE_TLS)
enum { TLS_WANT_READ = 2, TLS_WANT_WRITE = 3, TLS_FILE_PEM = 1 };
static void *tls_context;

static bool load_tls(void) {
#ifdef _WIN32
    /* beside the program or on the PATH, then the copies that come with Git and with the OpenSSL installer */
    HMODULE library = LoadLibraryW(L"libssl-3-x64.dll");
    const wchar_t *places[] = {L"C:\\Program Files\\Git\\mingw64\\bin\\libssl-3-x64.dll",
                               L"C:\\Program Files\\OpenSSL-Win64\\bin\\libssl-3-x64.dll",
                               L"C:\\Program Files\\OpenSSL-Win64\\libssl-3-x64.dll"};
    for (size_t i = 0; !library && i < sizeof places / sizeof *places; i++) {
        library = LoadLibraryExW(places[i], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
#define FIND_TLS(name) (void *)GetProcAddress(library, name)
#else
    const char *places[] = {"libssl.so.3", "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib", "/usr/local/opt/openssl@3/lib/libssl.3.dylib"};
    void *library = NULL;
    for (size_t i = 0; !library && i < sizeof places / sizeof *places; i++) library = dlopen(places[i], RTLD_NOW);
#define FIND_TLS(name) dlsym(library, name)
#endif
    if (!library) return false;
    bool found = true;
#define LOAD_TLS(result, name, inputs) found &= (tls_##name = (result(*) inputs)FIND_TLS(#name)) != NULL;
    TLS_FUNCTIONS(LOAD_TLS)
    return found;
}

/* use_https("cert.pem", "key.pem"), before serve */
void rt_use_https(Text certificate, Text key, int line) {
    if (!tls_SSL_new && !load_tls()) {
        rt_fail("HTTPS needs OpenSSL 3. On Linux, install the package libssl3 (or openssl); on a Mac: brew install openssl@3; "
                "on Windows, put libssl-3-x64.dll and libcrypto-3-x64.dll beside the program, or install Git for Windows", line);
    }
    void *context = tls_SSL_CTX_new(tls_TLS_server_method());
    if (!context) rt_fail("OpenSSL cannot start", line);
    tls_SSL_CTX_ctrl(context, 123 /* the oldest version */, 0x0303 /* TLS 1.2 */, NULL);
    tls_SSL_CTX_ctrl(context, 33 /* modes */, 1 | 2 /* partial writes, from a buffer that moves */, NULL);
    if (!rt_file_exists(certificate)) rt_fail(rt_join("there is no certificate file ", certificate), line);
    if (!rt_file_exists(key)) rt_fail(rt_join("there is no key file ", key), line);
    if (tls_SSL_CTX_use_certificate_chain_file(context, certificate) != 1) {
        rt_fail(rt_join(certificate, " is not a certificate in PEM form, which starts with -----BEGIN CERTIFICATE-----"), line);
    }
    if (tls_SSL_CTX_use_PrivateKey_file(context, key, TLS_FILE_PEM) != 1) {
        rt_fail(rt_join(rt_join(key, " is not a private key in PEM form without a password, or not the key of "), certificate), line);
    }
    if (tls_SSL_CTX_check_private_key(context) != 1) rt_fail(rt_join(rt_join(key, " is not the key of "), certificate), line);
    tls_context = context;
}

/* After a TLS step that did not finish: whether to wait, or to give up on the connection */
static bool tls_waits(Connection *c, int result) {
    int problem = tls_SSL_get_error(c->tls, result);
    c->wants_out = problem == TLS_WANT_WRITE;
    return problem == TLS_WANT_READ || problem == TLS_WANT_WRITE;
}

static Socket listener = INVALID_SOCKET;
static Connection connections[MOST_CONNECTIONS];
static int connection_count, next_turn;
static Connection *asking; /* whose request is being answered */
static bool asking_head;   /* for HEAD, only the headers are sent */
static Text route = "";    /* the route that fits, such as "GET /users/:id" */

void rt_open(int64_t port, Text address, int line) {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    if (port < 1 || port > 65535) rt_fail("a port is a number from 1 to 65535", line);
    struct sockaddr_in place = {0};
    place.sin_family = AF_INET;
    place.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, strcmp(address, "localhost") ? address : "127.0.0.1", &place.sin_addr) != 1) {
        rt_fail("the address must be like \"127.0.0.1\", or \"0.0.0.0\" for every computer that can reach this one", line);
    }
    int yes = 1;
    listener = socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&yes, sizeof yes);
#else
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    fcntl(listener, F_SETFD, FD_CLOEXEC);
#endif
    char message[128];
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&place, sizeof place) || listen(listener, 128)) {
        write_text(message, sizeof message, "cannot use port %d; is another program using it?", (int)port);
        rt_fail(message, line);
    }
    never_wait(listener);
    write_text(message, sizeof message, "Serving on %s://%s:%d (press Ctrl+C to stop)\n", tls_context ? "https" : "http",
               strcmp(address, "0.0.0.0") ? address : "localhost", (int)port);
    fputs(message, stdout);
    fflush(stdout);
}

static void drop(int i) {
    if (connections[i].tls) tls_SSL_free(connections[i].tls);
    close_socket(connections[i].socket);
    free(connections[i].in.data);
    free(connections[i].out.data);
    connections[i] = connections[--connection_count];
    connections[connection_count] = (Connection){0};
}

static Text reason(int64_t status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 422: return "Unprocessable Content";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}

static bool through_https; /* the request came through a proxy that speaks HTTPS, so cookies can be Secure */
static char wished_tag[128]; /* If-None-Match: the browser has the file with this ETag already */
static char *allowed_origins;  /* sites whose pages may ask this server, one to a line, from allow_origin */
static char asking_origin[256]; /* the Origin of the request, the site of the page that asks */
static bool logs_requests = true;
static char asked_method[16], asked_path[200];
static uint64_t asked_at; /* in milliseconds */

static uint64_t milliseconds(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
#endif
}

void rt_log_requests(int64_t on) {
    logs_requests = on & 1;
}

/* allow_origin("https://myapp.com"), or "*" for every site */
void rt_allow_origin(Text origin, int line) {
    if (!*origin || strpbrk(origin, " \r\n,")) rt_fail("allow_origin needs one site, such as \"https://myapp.com\", or \"*\" for all", line);
    size_t old = allowed_origins ? strlen(allowed_origins) : 0;
    allowed_origins = realloc(allowed_origins, old + strlen(origin) + 2);
    if (!allowed_origins) out_of_memory();
    allowed_origins[old] = '\0';
    strcat(allowed_origins, origin);
    strcat(allowed_origins, "\n");
}

/* What Access-Control-Allow-Origin says for this request, or NULL if its site is not allowed */
static Text allowed_origin(void) {
    if (!allowed_origins || !*asking_origin) return NULL;
    for (Text at = allowed_origins; *at;) {
        size_t length = strcspn(at, "\n");
        if (length == 1 && *at == '*') return "*";
        if (length == strlen(asking_origin) && !strncmp(at, asking_origin, length)) return asking_origin;
        at += length + 1;
    }
    return NULL;
}

/* Puts an answer in line to be sent. */
static void answer_data(Connection *to, int64_t status, Text text, size_t length, Map *headers) {
    char line[128];
    Buffer *out = &to->out;
    write_text(line, sizeof line, "HTTP/1.1 %d ", (int)status);
    put_text(out, line);
    put_text(out, reason(status));
    put_text(out, "\r\n");
    for (int64_t i = -1; headers && (i = rt_map_next(headers, i + 1)) >= 0;) {
        Text name = rt_lower((Text)headers->entries[i].key);
        if (!strcmp(name, "content-length") || !strcmp(name, "connection") || !strcmp(name, "transfer-encoding")) continue;
        bool is_cookie = !strcmp(name, "set-cookie");
        for (Text value = (Text)headers->entries[i].value;;) { /* cookies are one to a line */
            size_t part = is_cookie ? strcspn(value, "\n") : strlen(value);
            put_text(out, (Text)headers->entries[i].key);
            put_text(out, ": ");
            put(out, value, part);
            if (is_cookie && through_https) put_text(out, "; Secure");
            put_text(out, "\r\n");
            if (!value[part]) break;
            value += part + 1;
        }
    }
    bool has_body = status != 204 && status != 304;
    if (has_body && !(headers && has_header(headers, "content-type"))) {
        put_text(out, "Content-Type: text/plain; charset=utf-8\r\n");
    }
    put_text(out, "X-Content-Type-Options: nosniff\r\n");
    Text origin = to == asking ? allowed_origin() : NULL;
    if (origin) {
        put_text(out, "Access-Control-Allow-Origin: ");
        put_text(out, origin);
        put_text(out, strcmp(origin, "*") ? "\r\nAccess-Control-Allow-Credentials: true\r\nVary: Origin\r\n" : "\r\n");
    }
    if (logs_requests && to == asking && *asked_method && status >= 200) {
        char entry[300];
        write_text(entry, sizeof entry, "%s %s %d (%llu ms)\n", asked_method, asked_path, (int)status,
                   (unsigned long long)(milliseconds() - asked_at));
        fputs(entry, stdout);
        fflush(stdout);
    }
    if (has_body) {
        write_text(line, sizeof line, "Content-Length: %llu\r\n", (unsigned long long)length);
        put_text(out, line);
    }
    put_text(out, to->closes ? "Connection: close\r\n\r\n" : "\r\n");
    if (has_body && !(to == asking && asking_head)) put(out, text, length);
}

static void answer(Connection *to, int64_t status, Text text, Map *headers) {
    answer_data(to, status, text, strlen(text), headers);
}

static void refuse(Connection *to, int status) {
    to->closes = true;
    answer(to, status, reason(status), NULL);
}

/* Takes out %20 and the like. Gives back NULL if that does not give text. */
static Text decoded(Text text, size_t length, bool plus_is_space) {
    char *result = rt_alloc(length + 1, false), *to = result;
    for (Text c = text; c < text + length; c++) {
        if (*c != '%') {
            *to++ = *c == '+' && plus_is_space ? ' ' : *c;
            continue;
        }
        int value = 0;
        for (int i = 1; i <= 2; i++) {
            char d = c + i < text + length ? c[i] : '\0';
            int digit = d >= '0' && d <= '9' ? d - '0' : d >= 'a' && d <= 'f' ? d - 'a' + 10 : d >= 'A' && d <= 'F' ? d - 'A' + 10 : -1;
            if (digit < 0) return NULL;
            value = value * 16 + digit;
        }
        if (!value) return NULL;
        *to++ = (char)value;
        c += 2;
    }
    *to = '\0';
    return result;
}

/* Compares a path with a pattern such as /users/:id. The pieces for names after : go in values. */
static bool path_fits(Text pattern, Text path, Map *values) {
    while (true) {
        size_t wanted = strcspn(pattern, "/"), length = strcspn(path, "/");
        Text part = decoded(path, length, false);
        if (!part) return false;
        if (wanted > 1 && pattern[0] == '*' && !pattern[wanted]) { /* the rest of the path, with its slashes */
            Text rest = decoded(path, strlen(path), false);
            if (!rest || !*rest) return false;
            rt_map_set(values, (int64_t)copy_part(pattern + 1, wanted - 1), (int64_t)rest);
            return true;
        }
        if (wanted > 1 && pattern[0] == ':') {
            if (!length) return false;
            rt_map_set(values, (int64_t)copy_part(pattern + 1, wanted - 1), (int64_t)part);
        } else if (strlen(part) != wanted || strncmp(part, pattern, wanted)) {
            return false;
        }
        pattern += wanted;
        path += length;
        if (!*pattern || !*path) return *pattern == *path;
        pattern++;
        path++;
    }
}

/* Looks for the route that fits. Gives back 200, 404, or 405 if only the method is wrong. */
static int find_route(List *routes, Request *request) {
    int status = 404;
    /* a pattern without names goes first, so that /users/new is not taken for /users/:id, and one with * last */
    for (int is_open = 0; is_open < 3; is_open++) {
        for (int64_t i = 0; i < routes->length; i++) {
            Text pattern = (Text)item_at(routes, i);
            size_t method = strcspn(pattern, " ");
            int openness = strstr(pattern, "/*") ? 2 : strstr(pattern, "/:") ? 1 : 0;
            if (openness != is_open || !pattern[method] || !strncmp(pattern, "EVERY ", 6)) continue;
            Map *values = rt_map(true, true);
            if (!path_fits(pattern + method + 1, request->path, values)) continue;
            status = 405;
            Text wanted = asking_head ? "GET" : request->method;
            if (strlen(wanted) != method || strncmp(wanted, pattern, method)) continue;
            request->values = values;
            int64_t found = rt_map_find(values, (int64_t)"id");
            if (found >= 0) {
                Text id = (Text)rt_map_value(values, found);
                char *end;
                long long number = strtoll(id, &end, 10);
                request->id = *id >= '0' && *id <= '9' && !*end ? number : 0;
            }
            route = pattern;
            return 200;
        }
    }
    return status;
}

static Request *refused(Connection *from, int status) {
    refuse(from, status);
    return NULL;
}

/* name=value&name=value, as in addresses and forms. false if that does not give text. */
static bool read_pairs(Text text, size_t length, Map *into) {
    for (size_t at = 0; at < length;) {
        size_t part = 0, name = 0;
        while (at + part < length && text[at + part] != '&') part++;
        while (name < part && text[at + name] != '=') name++;
        Text key = decoded(text + at, name, true);
        Text value = name < part ? decoded(text + at + name + 1, part - name - 1, true) : "";
        if (!key || !value) return false;
        if (part) rt_map_set(into, (int64_t)key, (int64_t)value);
        at += part + 1;
    }
    return true;
}

/* The header Cookie: a=1; b="2" */
static void read_cookies(Text header, Map *into) {
    for (Text at = header; *at;) {
        at += strspn(at, " ;");
        size_t part = strcspn(at, ";"), name = 0;
        while (name < part && at[name] != '=') name++;
        if (name && name < part) {
            Text value = rt_trim(copy_part(at + name + 1, part - name - 1));
            size_t length = strlen(value);
            if (length >= 2 && value[0] == '"' && value[length - 1] == '"') value = copy_part(value + 1, length - 2);
            Text plain = decoded(value, strlen(value), false); /* cookie(...) writes other letters as %20 and the like */
            if (plain) value = plain;
            rt_map_set(into, (int64_t)rt_trim(copy_part(at, name)), (int64_t)value);
        }
        at += part;
    }
}

/* One value in a header such as: form-data; name="photo"; filename="a.png". NULL if it is not there. */
static Text header_part(Text header, Text name) {
    Text lower = rt_lower(header);
    size_t length = strlen(name);
    for (Text at = lower; (at = strchr(at, ';')) != NULL;) {
        at++;
        at += strspn(at, " \t");
        if (strncmp(at, name, length) || at[length] != '=') continue;
        Text value = header + (at - lower) + length + 1;
        if (*value == '"') return copy_part(value + 1, strcspn(value + 1, "\""));
        return rt_trim(copy_part(value, strcspn(value, ";")));
    }
    return NULL;
}

static const char *find_bytes(const char *data, size_t length, Text wanted) {
    size_t size = strlen(wanted);
    for (size_t i = 0; i + size <= length; i++) {
        if (data[i] == wanted[0] && !memcmp(data + i, wanted, size)) return data + i;
    }
    return NULL;
}

/* Uploaded files wait in a folder of their own until the next request comes. */
static char upload_folder[4 * 260 + 64];
static char **upload_files;
static int upload_count, upload_room;

static void forget_uploads(void) {
    for (int i = 0; i < upload_count; i++) {
        rt_delete_file(upload_files[i]);
        free(upload_files[i]);
    }
    upload_count = 0;
}

static Upload *keep_upload(Text field, Text name, Text type, const char *data, size_t size) {
    if (!*upload_folder) {
#ifdef _WIN32
        wchar_t folder[MAX_PATH + 1];
        GetTempPathW(MAX_PATH + 1, folder);
        size_t length = (size_t)WideCharToMultiByte(CP_UTF8, 0, folder, -1, upload_folder, sizeof upload_folder - 40, NULL, NULL) - 1;
        write_text(upload_folder + length, sizeof upload_folder - length, "kurz%016llx", (unsigned long long)rt_random_bits());
        if (!CreateDirectoryW(wide(upload_folder), NULL)) *upload_folder = '\0';
#else
        strcpy(upload_folder, "/tmp/kurzXXXXXX");
        if (!mkdtemp(upload_folder)) *upload_folder = '\0';
#endif
        if (!*upload_folder) return NULL;
    }
    static uint64_t count;
    char path[sizeof upload_folder + 32];
    write_text(path, sizeof path, "%s/upload%llu", upload_folder, (unsigned long long)++count);
    FILE *file = open_file(path, "wb");
    bool written = file && fwrite(data, 1, size, file) == size;
    if (file && fclose(file)) written = false;
    if (upload_count == upload_room) {
        upload_room = upload_room * 2 + 8;
        upload_files = realloc(upload_files, (size_t)upload_room * sizeof *upload_files);
        if (!upload_files) out_of_memory();
    }
    upload_files[upload_count] = malloc(strlen(path) + 1);
    if (!upload_files[upload_count]) out_of_memory();
    strcpy(upload_files[upload_count++], path);
    if (!written) return NULL;
    Upload *upload = rt_alloc(sizeof *upload, true);
    *upload = (Upload){field, name, type, (int64_t)size, rt_copy(path)};
    return upload;
}

/* A form with files: parts between lines of --boundary. false if it is broken. */
static bool read_multipart(Request *request, const char *data, size_t size, Text boundary) {
    Text first = rt_join("--", boundary), between = rt_join("\r\n--", boundary);
    const char *end = data + size, *at = find_bytes(data, size, first);
    if (!at) return false;
    at += strlen(first);
    while (true) {
        if (end - at >= 2 && !memcmp(at, "--", 2)) return true;
        if (end - at < 2 || memcmp(at, "\r\n", 2)) return false;
        at += 2;
        const char *head_end = find_bytes(at, (size_t)(end - at), "\r\n\r\n");
        if (!head_end) return false;
        Text head = copy_part(at, (size_t)(head_end - at));
        if (strlen(head) != (size_t)(head_end - at)) return false;
        const char *body = head_end + 4, *next = find_bytes(body, (size_t)(end - body), between);
        if (!next) return false;
        Text disposition = "", type = "application/octet-stream";
        for (Text line = head; *line;) {
            size_t length = strcspn(line, "\r\n"), colon = 0;
            while (colon < length && line[colon] != ':') colon++;
            if (colon < length) {
                Text key = rt_lower(copy_part(line, colon)), value = rt_trim(copy_part(line + colon + 1, length - colon - 1));
                if (!strcmp(key, "content-disposition")) disposition = value;
                else if (!strcmp(key, "content-type")) type = value;
            }
            line += length;
            line += strspn(line, "\r\n");
        }
        Text field = header_part(disposition, "name"), name = header_part(disposition, "filename");
        size_t length = (size_t)(next - body);
        if (!field) return false;
        if (name) {
            for (Text c = name; *c; c++) { /* some browsers send the folders too */
                if (*c == '/' || *c == '\\') name = c + 1;
            }
            if (!strcmp(name, ".") || !strcmp(name, "..")) name = "";
            if (*name || length) {
                Upload *upload = keep_upload(field, name, type, body, length);
                if (!upload) return false;
                rt_list_add(request->files, (int64_t)upload);
            }
        } else {
            Text value = copy_part(body, length);
            if (strlen(value) != length) return false;
            rt_map_set(request->form, (int64_t)field, (int64_t)value);
        }
        at = next + strlen(between);
    }
}

/* Takes one whole request out of what a connection has received. NULL if there is none yet, or if it was refused. */
static Request *take_request(Connection *from) {
    if (!from->in.length || from->closes) return NULL;
    char *data = from->in.data, *end = strstr(data, "\r\n\r\n");
    if (!end) {
        if (from->in.length > LONGEST_HEAD) return refused(from, 431);
        return strlen(data) != from->in.length ? refused(from, 400) : NULL;
    }
    size_t head = end + 4 - data;
    if (head > LONGEST_HEAD) return refused(from, 431);
    Text text = copy_part(data, head - 2);
    size_t method = strcspn(text, " \r\n");
    if (!method || text[method] != ' ') return refused(from, 400);
    Text target = text + method + 1;
    size_t length = strcspn(target, " \r\n");
    if (*target != '/' || target[length] != ' ') return refused(from, 400);
    Text version = target + length + 1;
    bool is_old = !strncmp(version, "HTTP/1.0\r\n", 10);
    if (!is_old && strncmp(version, "HTTP/1.1\r\n", 10)) return refused(from, 400);
    Request *request = rt_alloc(sizeof *request, true);
    request->method = copy_part(text, method);
    request->text = "";
    request->values = rt_map(true, true);
    request->query = rt_map(true, true);
    request->headers = rt_map(true, true);
    request->cookies = rt_map(true, true);
    request->form = rt_map(true, true);
    request->files = rt_list(0, true);
    size_t path = 0;
    while (path < length && target[path] != '?') path++;
    request->path = copy_part(target, path);
    if (path < length && !read_pairs(target + path + 1, length - path - 1, request->query)) return refused(from, 400);
    bool has_length = false;
    size_t size = 0;
    for (Text at = version + 10; *at;) {
        size_t all = strcspn(at, "\r\n"), name = 0;
        while (name < all && at[name] != ':') name++;
        if (name == all || strncmp(at + all, "\r\n", 2)) return refused(from, 400);
        Text key = rt_lower(copy_part(at, name)), value = rt_trim(copy_part(at + name + 1, all - name - 1));
        if (!is_token(key)) return refused(from, 400);
        if (!strcmp(key, "transfer-encoding")) return refused(from, 501);
        if (!strcmp(key, "content-length")) {
            if (has_length || !*value || value[strspn(value, "0123456789")]) return refused(from, 400);
            has_length = true;
            size = strlen(value) > 9 ? LONGEST_BODY + 1 : strtoull(value, NULL, 10);
        }
        rt_map_set(request->headers, (int64_t)key, (int64_t)value);
        at += all + 2;
    }
    if (size > LONGEST_BODY) return refused(from, 413);
    if (from->in.length < head + size) {
        Text wish = (Text)rt_map_get_or(request->headers, (int64_t)"expect", (int64_t)"");
        if (!strcmp(wish, "100-continue") && from->in.length == head && !from->out.length) {
            put_text(&from->out, "HTTP/1.1 100 Continue\r\n\r\n");
        }
        return NULL;
    }
    forget_uploads();
    read_cookies((Text)rt_map_get_or(request->headers, (int64_t)"cookie", (int64_t)""), request->cookies);
    through_https = tls_context || !strcmp(rt_lower((Text)rt_map_get_or(request->headers, (int64_t)"x-forwarded-proto", (int64_t)"")), "https");
    write_text(wished_tag, sizeof wished_tag, "%s", (Text)rt_map_get_or(request->headers, (int64_t)"if-none-match", (int64_t)""));
    write_text(asking_origin, sizeof asking_origin, "%s", (Text)rt_map_get_or(request->headers, (int64_t)"origin", (int64_t)""));
    write_text(asked_method, sizeof asked_method, "%s", request->method);
    write_text(asked_path, sizeof asked_path, "%s", request->path);
    asked_at = milliseconds();
    Text type = (Text)rt_map_get_or(request->headers, (int64_t)"content-type", (int64_t)""), lower_type = rt_lower(type);
    request->text = "";
    if (!strncmp(lower_type, "multipart/form-data", 19)) {
        Text boundary = header_part(type, "boundary");
        if (!boundary || !*boundary || !read_multipart(request, data + head, size, boundary)) return refused(from, 400);
    } else {
        Text text = copy_part(data + head, size);
        if (strlen(text) == size) {
            request->text = text;
            if (!strncmp(lower_type, "application/x-www-form-urlencoded", 33) && !read_pairs(text, size, request->form)) {
                return refused(from, 400);
            }
        } else { /* not text, such as a picture that was sent by itself */
            Upload *upload = keep_upload("", "", *type ? type : "application/octet-stream", data + head, size);
            if (!upload) return refused(from, 500);
            rt_list_add(request->files, (int64_t)upload);
        }
    }
    Text connection = rt_lower((Text)rt_map_get_or(request->headers, (int64_t)"connection", (int64_t)""));
    from->closes = is_old || strstr(connection, "close");
    memmove(data, data + head + size, from->in.length - head - size + 1);
    from->in.length -= head + size;
    return request;
}

static void receive(Connection *from) {
    char part[16384];
    if (from->tls) {
        if (from->shaking) {
            int result = tls_SSL_do_handshake(from->tls);
            if (result != 1) {
                if (!tls_waits(from, result)) from->closes = true;
                return;
            }
            from->shaking = from->wants_out = false;
        }
        while (from->in.length <= LONGEST_HEAD + LONGEST_BODY) { /* OpenSSL can hold more than the socket shows */
            int count = tls_SSL_read(from->tls, part, sizeof part);
            if (count > 0) {
                put(&from->in, part, (size_t)count);
                from->last = time(NULL);
            } else {
                if (!tls_waits(from, count)) {
                    from->closes = true;
                    from->in.length = 0;
                }
                return;
            }
        }
        return;
    }
    while (from->in.length <= LONGEST_HEAD + LONGEST_BODY) {
        int count = (int)recv(from->socket, part, sizeof part, 0);
        if (count > 0) {
            put(&from->in, part, (size_t)count);
            from->last = time(NULL);
            if (count < (int)sizeof part) return;
        } else {
            if (count == 0 || !would_wait()) {
                from->closes = true;
                from->in.length = 0;
            }
            return;
        }
    }
}

static void send_out(Connection *to) {
    while (to->sent < to->out.length) {
        size_t left = to->out.length - to->sent;
        int size = (int)(left > 1 << 20 ? 1 << 20 : left);
        int count = to->tls ? tls_SSL_write(to->tls, to->out.data + to->sent, size)
                            : (int)send(to->socket, to->out.data + to->sent, size, MSG_NOSIGNAL);
        if (count <= 0) {
            if (to->tls ? tls_waits(to, count) : would_wait()) return;
            to->closes = true;
            break;
        }
        to->sent += (size_t)count;
        to->last = time(NULL);
    }
    to->out.length = to->sent = 0;
}

static void accept_all(void) {
    while (connection_count < MOST_CONNECTIONS) {
        Socket new = accept(listener, NULL, NULL);
        if (new == INVALID_SOCKET) return;
        never_wait(new);
        int yes = 1;
        setsockopt(new, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes);
#ifdef SO_NOSIGPIPE
        setsockopt(new, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
#ifndef _WIN32
        fcntl(new, F_SETFD, FD_CLOEXEC);
#endif
        connections[connection_count] = (Connection){0};
        connections[connection_count].socket = new;
        if (tls_context) {
            void *tls = tls_SSL_new(tls_context);
            if (!tls) {
                close_socket(new);
                continue;
            }
            tls_SSL_set_fd(tls, (int)new);
            tls_SSL_set_accept_state(tls);
            connections[connection_count].tls = tls;
            connections[connection_count].shaking = true;
        }
        connections[connection_count++].last = time(NULL);
    }
}

/* Jobs from routes such as "EVERY 10 minutes", which run between requests */
typedef struct Job {
    Text pattern;
    int64_t every;
    time_t next;
} Job;

static Job *jobs;
static int job_count = -1;

static void find_jobs(List *routes) {
    if (job_count >= 0) return;
    job_count = 0;
    jobs = calloc((size_t)routes->length + 1, sizeof *jobs);
    if (!jobs) out_of_memory();
    for (int64_t i = 0; i < routes->length; i++) {
        Text pattern = (Text)item_at(routes, i);
        if (strncmp(pattern, "EVERY ", 6)) continue;
        char *end;
        long long count = strtoll(pattern + 6, &end, 10);
        if (end == pattern + 6) count = 1;
        Text unit = end + strspn(end, " ");
        Text units[] = {"second", "seconds", "minute", "minutes", "hour", "hours", "day", "days"};
        int64_t sizes[] = {1, 1, 60, 60, 3600, 3600, 86400, 86400}, size = 0;
        for (int u = 0; u < 8; u++) {
            if (!strcmp(unit, units[u])) size = sizes[u];
        }
        if (!size || count < 1 || count > 100000) {
            fflush(stdout);
            fputs("error: \"", stderr);
            fputs(pattern, stderr);
            fputs("\" must be like \"EVERY 10 minutes\", with seconds, minutes, hours or days\n", stderr);
            _Exit(1);
        }
        jobs[job_count++] = (Job){pattern, (int64_t)count * size, time(NULL) + (time_t)(count * size)};
    }
}

static Request *due_job(void) {
    time_t now = time(NULL);
    for (int i = 0; i < job_count; i++) {
        if (now < jobs[i].next) continue;
        jobs[i].next = now + (time_t)jobs[i].every;
        Request *request = rt_alloc(sizeof *request, true);
        *request = (Request){"EVERY", "", "", rt_map(true, true), rt_map(true, true), rt_map(true, true), 0,
                             rt_map(true, true), rt_map(true, true), rt_list(0, true)};
        route = jobs[i].pattern;
        asking = NULL;
        asked_at = milliseconds();
        return request;
    }
    return NULL;
}

/* The value of a cookie, with the letters that a cookie cannot hold written as %20 and the like */
Text rt_cookie_value(Text value) {
    Buffer out = {0};
    for (Text c = value; *c; c++) {
        if (strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~!$&'()*+/:<=>?@[]^`{|}", *c)) {
            put(&out, c, 1);
        } else {
            char code[4];
            write_text(code, sizeof code, "%%%02X", (unsigned char)*c);
            put_text(&out, code);
        }
    }
    return out.length ? take_text(&out) : "";
}

/* Waits for the next request that has a route. */
Request *rt_next_request(List *routes) {
    static struct pollfd waiting[MOST_CONNECTIONS + 1];
    find_jobs(routes);
    while (true) {
        asking = NULL;
        for (int i = 0; i < connection_count; i++) {
            int turn = (next_turn + i) % connection_count;
            Connection *from = &connections[turn];
            while (!from->out.length) { /* answers go out in the order of the requests */
                Request *request = take_request(from);
                if (!request) {
                    if (from->out.length) send_out(from);
                    break;
                }
                asking = from;
                asking_head = !strcmp(request->method, "HEAD");
                next_turn = turn + 1;
                Text wish = (Text)rt_map_get_or(request->headers, (int64_t)"access-control-request-method", (int64_t)"");
                if (!strcmp(request->method, "OPTIONS") && *wish && allowed_origin()) { /* a browser asks before it sends */
                    Map *headers = rt_map(true, true);
                    rt_map_set(headers, (int64_t)"Access-Control-Allow-Methods", (int64_t)"GET, POST, PUT, PATCH, DELETE");
                    Text wanted = (Text)rt_map_get_or(request->headers, (int64_t)"access-control-request-headers", (int64_t)"");
                    if (*wanted && !strpbrk(wanted, "\r\n")) rt_map_set(headers, (int64_t)"Access-Control-Allow-Headers", (int64_t)wanted);
                    rt_map_set(headers, (int64_t)"Access-Control-Max-Age", (int64_t)"86400");
                    answer(from, 204, "", headers);
                    asking = NULL;
                    send_out(from);
                    continue;
                }
                int status = find_route(routes, request);
                if (status == 200) return request;
                answer(from, status, reason(status), NULL);
                asking = NULL;
                send_out(from);
            }
        }
        Request *job = due_job();
        if (job) return job;
        time_t now = time(NULL);
        for (int i = connection_count - 1; i >= 0; i--) {
            if ((connections[i].closes && !connections[i].out.length) || now - connections[i].last > PATIENCE) drop(i);
        }
        int count = connection_count;
        waiting[0].fd = listener;
        waiting[0].events = count < MOST_CONNECTIONS ? POLLIN : 0;
        for (int i = 0; i < count; i++) {
            waiting[i + 1].fd = connections[i].socket;
            waiting[i + 1].events = connections[i].out.length || connections[i].wants_out ? POLLOUT : POLLIN;
        }
        if (wait_for(waiting, count + 1) <= 0) continue;
        for (int i = 0; i < count; i++) {
            if (!waiting[i + 1].revents) continue;
            if (connections[i].out.length) send_out(&connections[i]);
            else receive(&connections[i]);
        }
        if (waiting[0].revents) accept_all();
    }
}

Text rt_route(void) {
    return route;
}

/* Any value that a route gives becomes a Response. */
Response *rt_reply(int64_t status, Text text, int64_t is_json) {
    Response *result = rt_alloc(sizeof *result, true);
    result->status = status;
    result->text = text;
    result->headers = rt_map(true, true);
    result->file = "";
    if (is_json) rt_map_set(result->headers, (int64_t)"Content-Type", (int64_t)"application/json");
    return result;
}

static Text type_of_file(Text path) {
    Text dot = strrchr(path, '.'), slash = strrchr(path, '/');
    Text ending = dot && (!slash || dot > slash) ? rt_lower(dot + 1) : "";
    static const char *types[][2] = {
        {"html", "text/html; charset=utf-8"}, {"htm", "text/html; charset=utf-8"}, {"css", "text/css; charset=utf-8"},
        {"js", "text/javascript; charset=utf-8"}, {"mjs", "text/javascript; charset=utf-8"},
        {"json", "application/json"}, {"txt", "text/plain; charset=utf-8"}, {"csv", "text/csv; charset=utf-8"},
        {"xml", "application/xml"}, {"svg", "image/svg+xml"}, {"png", "image/png"}, {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"}, {"avif", "image/avif"}, {"ico", "image/x-icon"},
        {"pdf", "application/pdf"}, {"zip", "application/zip"}, {"wasm", "application/wasm"}, {"mp3", "audio/mpeg"},
        {"wav", "audio/wav"}, {"ogg", "audio/ogg"}, {"mp4", "video/mp4"}, {"webm", "video/webm"}, {"woff", "font/woff"},
        {"woff2", "font/woff2"}, {"ttf", "font/ttf"}, {"otf", "font/otf"}};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        if (!strcmp(ending, types[i][0])) return types[i][1];
    }
    return "application/octet-stream";
}

/* A tag that changes when the file changes, from its size and the time it was written */
static Text file_tag(Text path) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(wide(path), GetFileExInfoStandard, &data)) return "";
    uint64_t size = (uint64_t)data.nFileSizeHigh << 32 | data.nFileSizeLow;
    uint64_t written = (uint64_t)data.ftLastWriteTime.dwHighDateTime << 32 | data.ftLastWriteTime.dwLowDateTime;
#else
    struct stat details;
    if (stat(path, &details)) return "";
    uint64_t size = (uint64_t)details.st_size, written = (uint64_t)details.st_mtime;
#endif
    char tag[64];
    write_text(tag, sizeof tag, "\"%llx-%llx\"", (unsigned long long)size, (unsigned long long)written);
    return rt_copy(tag);
}

/* file("public/logo.png") as the answer. A path with .. in it is never sent, so that an address cannot reach
   other folders. */
static void send_file(Response *response, int line) {
    Text path = response->file;
    bool allowed = true;
    for (Text part = path; *part;) {
        size_t length = strcspn(part, "/\\");
        if (length == 2 && !strncmp(part, "..", 2)) allowed = false;
        part += length;
        part += strspn(part, "/\\");
    }
    FILE *file = allowed && rt_file_exists(path) ? open_file(path, "rb") : NULL;
    if (!file) {
        next_status = 404;
        rt_fail("there is no such file", line);
    }
    Map *headers = rt_map_copy(response->headers);
    if (!has_header(headers, "content-type")) rt_map_set(headers, (int64_t)"Content-Type", (int64_t)type_of_file(path));
    /* the browser asks each time whether the file changed, and gets 304 without the file if it did not */
    Text tag = file_tag(path);
    if (*tag && response->status == 200) {
        rt_map_set(headers, (int64_t)"ETag", (int64_t)tag);
        if (!has_header(headers, "cache-control")) rt_map_set(headers, (int64_t)"Cache-Control", (int64_t)"no-cache");
        if (!strcmp(tag, wished_tag)) {
            fclose(file);
            answer_data(asking, 304, "", 0, headers);
            send_out(asking);
            return;
        }
    }
    Buffer data = {0};
    char part[16384];
    size_t count;
    while ((count = fread(part, 1, sizeof part, file)) > 0) put(&data, part, count);
    fclose(file);
    answer_data(asking, response->status, data.length ? data.data : "", data.length, headers);
    free(data.data);
    send_out(asking);
}

void rt_answer(Response *response, int line) {
    check_headers(response->headers, line);
    if (response->status < 200 || response->status > 599) {
        rt_fail("the status of a response is a number from 200 to 599", line);
    }
    if (!asking) { /* a job, which answers nobody */
        if (logs_requests) {
            char entry[300];
            write_text(entry, sizeof entry, "%s (%llu ms)\n", route, (unsigned long long)(milliseconds() - asked_at));
            fputs(entry, stdout);
            fflush(stdout);
        }
        return;
    }
    if (*response->file) {
        send_file(response, line);
        return;
    }
    answer(asking, response->status, response->text, response->headers);
    send_out(asking);
}

/* upload.save(path): a copy, so that it can be saved in more than one place */
void rt_save_upload(Text from, Text to, int line) {
    FILE *in = open_file(from, "rb"), *out = in ? open_file(to, "wb") : NULL;
    bool worked = in && out;
    char part[16384];
    size_t count;
    while (worked && (count = fread(part, 1, sizeof part, in)) > 0) worked = fwrite(part, 1, count, out) == count;
    if (in) fclose(in);
    if (out && fclose(out)) worked = false;
    if (!in) rt_fail("this upload is gone: uploads can only be saved while their request is answered", line);
    if (!worked) rt_fail(rt_join("cannot write ", to), line);
}

/* Something failed while a request was being answered. Only a wrong request is explained to the one who sent it. */
void rt_answer_problem(void) {
    int status = problem_status;
    if (status == 500 || !asking) {
        char place[300];
        write_place(place, sizeof place, problem_line);
        rt_warn(rt_join(rt_join(rt_join(rt_join("error in ", route), place), ": "), problem));
    }
    if (!asking) return;
    answer(asking, status, status == 500 ? reason(status) : problem, NULL);
    send_out(asking);
}

#pragma clang attribute pop
#endif
