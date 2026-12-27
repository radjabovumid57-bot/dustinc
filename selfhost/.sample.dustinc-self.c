/* written by selfhost/dustc.dust */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#ifndef _WIN32
#include <pthread.h>
#include <semaphore.h>
#endif
typedef long long I;
typedef struct { void (*drop)(void*); void* (*clone)(void*); } FEnvHead;
typedef struct { const char* p; I n; } Str;
#define S(x) ((Str){x, (I)sizeof(x) - 1})
static void die(int line, const char* m) { fflush(stdout); fprintf(stderr, "panic at line %d: %s\n", line, m); exit(101); }
static I add_(I a, I b, int l) { I r; if (__builtin_add_overflow(a, b, &r)) die(l, "integer overflow"); return r; }
static I sub_(I a, I b, int l) { I r; if (__builtin_sub_overflow(a, b, &r)) die(l, "integer overflow"); return r; }
static I mul_(I a, I b, int l) { I r; if (__builtin_mul_overflow(a, b, &r)) die(l, "integer overflow"); return r; }
static I div_(I a, I b, int l) { if (!b) die(l, "division by zero"); if (b == -1) return sub_(0, a, l); return a / b; }
static I mod_(I a, I b, int l) { if (!b) die(l, "division by zero"); if (b == -1) return 0; return a % b; }
static Str join_(const char* a, I m, const char* b, I n) { char* p = malloc(m + n + 1); memcpy(p, a, m); memcpy(p + m, b, n); p[m + n] = 0; Str r = {p, m + n}; return r; }
static Str cat(Str a, Str b) { return join_(a.p, a.n, b.p, b.n); }
static int same(Str a, Str b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }
static Str num(I v) { char b[32]; int n = sprintf(b, "%lld", v); return join_(b, n, "", 0); }
static Str numf(double v) { char b[40]; int n = sprintf(b, "%.15g", v); if (!strpbrk(b, ".einE")) { b[n] = '.'; b[n + 1] = '0'; n += 2; } return join_(b, n, "", 0); }
static I float_to_int_(double v, int l) { if (!(v >= -9223372036854775808.0 && v < 9223372036854775808.0)) die(l, "float value does not fit in the integer type"); return (I)v; }
static Str flag(int v) { return v ? S("true") : S("false"); }
static Str chr_(int c) { char b = (char)c; return join_(&b, 1, "", 0); }
static int byte_(Str s, I i, int l) { if (i < 0 || i >= s.n) die(l, "string index out of bounds"); return (unsigned char)s.p[i]; }
static Str slice_(Str s, I a, I b, int l) { if (a < 0 || b < a || b > s.n) die(l, "slice out of bounds"); return join_(s.p + a, b - a, "", 0); }
static void show(Str s) { fwrite(s.p, 1, s.n, stdout); }
static Str input_(Str prompt) { char b[4096]; show(prompt); fflush(stdout); if (!fgets(b, sizeof b, stdin)) return S(""); b[strcspn(b, "\r\n")] = 0; return join_(b, strlen(b), "", 0); }
static Str file_read(Str path, int* ok) { FILE* f = fopen(path.p, "rb"); *ok = 0; if (!f) return S(""); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); char* p = malloc(n + 1); *ok = fread(p, 1, n, f) == (size_t)n; p[n] = 0; fclose(f); Str r = {p, n}; return r; }
static int file_write(Str path, Str text, int append) { FILE* f = fopen(path.p, append ? "ab" : "wb"); if (!f) return 0; int ok = fwrite(text.p, 1, text.n, f) == (size_t)text.n; return !fclose(f) && ok; }
static int dust_argc;
static char** dust_argv;
static I args_count_(void) { return dust_argc > 0 ? dust_argc - 1 : 0; }
static Str arg_at_(I i, int l) { if (i < 0 || i + 1 >= dust_argc) die(l, "command-line argument index out of bounds"); return join_(dust_argv[i + 1], strlen(dust_argv[i + 1]), "", 0); }
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void*, char*, unsigned long);
__declspec(dllimport) unsigned long __stdcall GetFileAttributesA(const char*);
#ifdef _WIN64
typedef struct { unsigned long cb; unsigned char reserved[100]; } DUST_STARTUPINFOA;
#else
typedef struct { unsigned long cb; unsigned char reserved[64]; } DUST_STARTUPINFOA;
#endif
typedef struct { void* hProcess; void* hThread; unsigned long pid, tid; } DUST_PROCESS_INFORMATION;
__declspec(dllimport) int __stdcall CreateProcessA(const char*, char*, void*, void*, int, unsigned long, void*, const char*, DUST_STARTUPINFOA*, DUST_PROCESS_INFORMATION*);
__declspec(dllimport) int __stdcall GetExitCodeProcess(void*, unsigned long*);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void*, unsigned long);
__declspec(dllimport) int __stdcall CloseHandle(void*);
#else
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>
#endif
static Str exe_path_(void) {
#ifdef _WIN32
    char buf[4096]; unsigned long n = GetModuleFileNameA(0, buf, sizeof buf);
    return join_(buf, n, "", 0);
#else
    char buf[4096]; long n = readlink("/proc/self/exe", buf, sizeof buf);
    return join_(buf, n > 0 ? n : 0, "", 0);
#endif
}
static int path_exists_(Str path) {
#ifdef _WIN32
    return GetFileAttributesA(path.p) != 0xFFFFFFFFul;
#else
    struct stat st; return stat(path.p, &st) == 0;
#endif
}
static I run_process_(Str* items, I count) {
    if (!count) return 127;
#ifdef _WIN32
    I cap = 1;
    for (I a = 0; a < count; ++a) cap += items[a].n * 4 + 3;
    char* cmd = malloc((size_t)cap);
    if (!cmd) return -1;
    I n = 0;
    for (I a = 0; a < count; ++a) {
        if (a) cmd[n++] = ' ';
        cmd[n++] = '"';
        I slashes = 0;
        for (I k = 0; k < items[a].n; ++k) {
            char c = items[a].p[k];
            if (a == 0 && c == '/') c = '\\';
            if (c == '\\') { ++slashes; continue; }
            I reps = c == '"' ? slashes * 2 + 1 : slashes;
            for (I r = 0; r < reps; ++r) cmd[n++] = '\\';
            slashes = 0;
            cmd[n++] = c;
        }
        for (I r = 0; r < slashes * 2; ++r) cmd[n++] = '\\';
        cmd[n++] = '"';
    }
    cmd[n] = 0;
    DUST_STARTUPINFOA startup;
    DUST_PROCESS_INFORMATION process;
    memset(&startup, 0, sizeof startup);
    memset(&process, 0, sizeof process);
    startup.cb = sizeof startup;
    I code = 127;
    if (CreateProcessA(0, cmd, 0, 0, 1, 0, 0, 0, &startup, &process)) {
        WaitForSingleObject(process.hProcess, 0xFFFFFFFFul);
        unsigned long exit_code = 1;
        GetExitCodeProcess(process.hProcess, &exit_code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        code = (I)exit_code;
    }
    free(cmd);
    return code;
#else
    char** argv = malloc((size_t)(count + 1) * sizeof(char*));
    if (!argv) return -1;
    I made = 0;
    for (; made < count; ++made) {
        char* copy = malloc((size_t)items[made].n + 1);
        if (!copy) break;
        memcpy(copy, items[made].p, (size_t)items[made].n);
        copy[items[made].n] = 0;
        argv[made] = copy;
    }
    I code = -1;
    if (made == count) {
        argv[count] = 0;
        code = 127;
        pid_t pid = fork();
        if (pid == 0) { execvp(argv[0], argv); _exit(127); }
        if (pid > 0) { int status; waitpid(pid, &status, 0); if (WIFEXITED(status)) code = WEXITSTATUS(status); }
    }
    for (I i = 0; i < made; ++i) free(argv[i]);
    free(argv);
    return code;
#endif
}
typedef struct dust_job {
    void (*run)(struct dust_job*);
#ifdef _WIN32
    void* thread;
#else
    pthread_t thread;
#endif
} dust_job;
#ifdef _WIN32
__declspec(dllimport) void* __stdcall CreateThread(void*, size_t, unsigned long(__stdcall*)(void*), void*, unsigned long, unsigned long*);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void*, unsigned long);
__declspec(dllimport) int __stdcall CloseHandle(void*);
static unsigned long __stdcall dust_thread_main(void* job) { ((dust_job*)job)->run((dust_job*)job); return 0; }
#else
static void* dust_thread_main(void* job) { ((dust_job*)job)->run((dust_job*)job); return 0; }
#endif
static void dust_job_start(dust_job* job, void (*run)(dust_job*)) {
    int started;
    job->run = run;
    fflush(stdout);
#ifdef _WIN32
    job->thread = CreateThread(0, 0, dust_thread_main, job, 0, 0);
    started = job->thread != 0;
#else
    started = pthread_create(&job->thread, 0, dust_thread_main, job) == 0;
#endif
    if (!started) die(0, "cannot start a thread");
}
static void dust_job_wait(dust_job* job) {
#ifdef _WIN32
    WaitForSingleObject(job->thread, 0xFFFFFFFFul);
    CloseHandle(job->thread);
#else
    pthread_join(job->thread, 0);
#endif
}
#ifdef _WIN32
__declspec(dllimport) void* __stdcall CreateSemaphoreA(void*, long, long, const char*);
__declspec(dllimport) int __stdcall ReleaseSemaphore(void*, long, long*);
typedef void* dust_sem;
static void dust_sem_init(dust_sem* s, long count) { *s = CreateSemaphoreA(0, count, 0x7FFFFFFF, 0); if (!*s) die(0, "cannot create a channel"); }
static void dust_sem_wait(dust_sem* s) { WaitForSingleObject(*s, 0xFFFFFFFFul); }
static void dust_sem_post(dust_sem* s) { ReleaseSemaphore(*s, 1, 0); }
static void dust_sem_free(dust_sem* s) { CloseHandle(*s); }
#else
typedef sem_t dust_sem;
static void dust_sem_init(dust_sem* s, long count) { sem_init(s, 0, (unsigned)count); }
static void dust_sem_wait(dust_sem* s) { while (sem_wait(s) != 0) {} }
static void dust_sem_post(dust_sem* s) { sem_post(s); }
static void dust_sem_free(dust_sem* s) { sem_destroy(s); }
#endif
typedef struct dust_node { struct dust_node* next; } dust_node;
typedef struct { dust_sem lock, ready; dust_node *head, *tail; long refs; bool closed; } dust_queue;
static dust_queue* dust_queue_new(void) {
    dust_queue* q = (dust_queue*)malloc(sizeof *q);
    dust_sem_init(&q->lock, 1);
    dust_sem_init(&q->ready, 0);
    q->head = q->tail = NULL;
    q->refs = 1;
    q->closed = false;
    return q;
}
static void dust_queue_put(dust_queue* q, dust_node* node, int line) {
    node->next = NULL;
    dust_sem_wait(&q->lock);
    if (q->closed) die(line, "send on a closed channel");
    if (q->tail) q->tail->next = node; else q->head = node;
    q->tail = node;
    dust_sem_post(&q->lock);
    dust_sem_post(&q->ready);
}
static dust_node* dust_queue_take(dust_queue* q) {
    dust_node* node;
    dust_sem_wait(&q->ready);
    dust_sem_wait(&q->lock);
    node = q->head;
    if (node) { q->head = node->next; if (!q->head) q->tail = NULL; }
    dust_sem_post(&q->lock);
    if (!node) dust_sem_post(&q->ready);
    return node;
}
static void dust_queue_close(dust_queue* q) {
    bool first;
    dust_sem_wait(&q->lock);
    first = !q->closed;
    q->closed = true;
    dust_sem_post(&q->lock);
    if (first) dust_sem_post(&q->ready);
}
typedef struct L_Item L_Item;
typedef struct L_int L_int;
typedef struct L_L_int L_L_int;
typedef struct {
    Str m_name;
    I m_count;
} T_Item;
typedef struct {
    L_Item* m_items;
    I m_sold;
} T_Shop;
typedef struct {
    int tag;
} T_Color;
typedef struct {
    int tag;
    I m_Leaf_value;
    L_int* m_Many_values;
} T_Tree;
static void L_Item_drop(L_Item* a);
static L_Item* L_Item_clone(L_Item* a);
static void L_int_drop(L_int* a);
static L_int* L_int_clone(L_int* a);
static void L_L_int_drop(L_L_int* a);
static L_L_int* L_L_int_clone(L_L_int* a);
static void T_Shop_drop(T_Shop v);
static T_Shop T_Shop_clone(T_Shop v);
static void T_Tree_drop(T_Tree v);
static T_Tree T_Tree_clone(T_Tree v);
struct L_Item { T_Item* data; I len, cap; };
static L_Item* L_Item_new(void) { return calloc(1, sizeof(L_Item)); }
static void L_Item_push(L_Item* a, T_Item v) { if (a->len == a->cap) { a->cap = a->cap ? a->cap * 2 : 8; a->data = realloc(a->data, a->cap * sizeof v); } a->data[a->len++] = v; }
static T_Item L_Item_pop(L_Item* a, int l) { if (!a->len) die(l, "pop from an empty list"); return a->data[--a->len]; }
static T_Item* L_Item_at(L_Item* a, I i, int l) { if (i < 0 || i >= a->len) die(l, "list index out of bounds"); return &a->data[i]; }
static L_Item* L_Item_clone(L_Item* a) { L_Item* r = calloc(1, sizeof(L_Item)); r->len = r->cap = a->len; r->data = malloc((r->cap ? r->cap : 1) * sizeof(T_Item)); memcpy(r->data, a->data, r->len * sizeof(T_Item)); return r; }
static void L_Item_drop(L_Item* a) { free(a->data); free(a); }
struct L_int { I* data; I len, cap; };
static L_int* L_int_new(void) { return calloc(1, sizeof(L_int)); }
static void L_int_push(L_int* a, I v) { if (a->len == a->cap) { a->cap = a->cap ? a->cap * 2 : 8; a->data = realloc(a->data, a->cap * sizeof v); } a->data[a->len++] = v; }
static I L_int_pop(L_int* a, int l) { if (!a->len) die(l, "pop from an empty list"); return a->data[--a->len]; }
static I* L_int_at(L_int* a, I i, int l) { if (i < 0 || i >= a->len) die(l, "list index out of bounds"); return &a->data[i]; }
static L_int* L_int_clone(L_int* a) { L_int* r = calloc(1, sizeof(L_int)); r->len = r->cap = a->len; r->data = malloc((r->cap ? r->cap : 1) * sizeof(I)); memcpy(r->data, a->data, r->len * sizeof(I)); return r; }
static void L_int_drop(L_int* a) { free(a->data); free(a); }
struct L_L_int { L_int** data; I len, cap; };
static L_L_int* L_L_int_new(void) { return calloc(1, sizeof(L_L_int)); }
static void L_L_int_push(L_L_int* a, L_int* v) { if (a->len == a->cap) { a->cap = a->cap ? a->cap * 2 : 8; a->data = realloc(a->data, a->cap * sizeof v); } a->data[a->len++] = v; }
static L_int* L_L_int_pop(L_L_int* a, int l) { if (!a->len) die(l, "pop from an empty list"); return a->data[--a->len]; }
static L_int** L_L_int_at(L_L_int* a, I i, int l) { if (i < 0 || i >= a->len) die(l, "list index out of bounds"); return &a->data[i]; }
static L_L_int* L_L_int_clone(L_L_int* a) { L_L_int* r = calloc(1, sizeof(L_L_int)); r->len = r->cap = a->len; r->data = malloc((r->cap ? r->cap : 1) * sizeof(L_int*)); for (I i = 0; i < a->len; ++i) r->data[i] = L_int_clone(a->data[i]); return r; }
static void L_L_int_drop(L_L_int* a) { for (I i = 0; i < a->len; ++i) L_int_drop(a->data[i]); free(a->data); free(a); }
static void T_Shop_drop(T_Shop v) {
    L_Item_drop(v.m_items);
}
static T_Shop T_Shop_clone(T_Shop v) {
    T_Shop r = v;
    r.m_items = L_Item_clone(v.m_items);
    return r;
}
static void T_Tree_drop(T_Tree v) {
    switch (v.tag) {
    case 0:
        break;
    case 1:
        L_int_drop(v.m_Many_values);
        break;
    case 2:
        break;
    }
}
static T_Tree T_Tree_clone(T_Tree v) {
    T_Tree r = v;
    switch (v.tag) {
    case 0:
        break;
    case 1:
        r.m_Many_values = L_int_clone(v.m_Many_values);
        break;
    case 2:
        break;
    }
    return r;
}
static I f_total(T_Tree v_tree_0);
static Str f_word(I v_n_0);
static void f_add(T_Shop* v_shop_0, Str v_name_1, I v_count_2);
static int f_sell(T_Shop* v_shop_0, Str v_name_1);
static I f_gcd(I v_a_0, I v_b_1);
static void f_main(void);
static I f_total(T_Tree v_tree_0) {
I v_value_1;
L_int* v_values_2;
I v_sum_3;
I v_i_4;
{ T_Tree match_1 = v_tree_0;
if (match_1.tag == 0) {
v_value_1 = match_1.m_Leaf_value;
return v_value_1;
}
else if (match_1.tag == 1) {
v_values_2 = match_1.m_Many_values;
v_sum_3 = ((I)0LL);
{ I end_1 = (v_values_2)->len;
for (v_i_4 = ((I)0LL); v_i_4 < end_1; ++v_i_4) {
v_sum_3 = add_(v_sum_3, (*L_int_at(v_values_2, v_i_4, 27)), 27);
} }
return v_sum_3;
}
else if (match_1.tag == 2) {
I ret_1 = ((I)0LL);
return ret_1;
}
else die(0, "unreachable");
}
}
static Str f_word(I v_n_0) {
{ I match_2 = v_n_0;
if (match_2 == -1LL) {
Str ret_2 = S("minus one");
return ret_2;
}
else if (match_2 == 0LL) {
Str ret_3 = S("zero");
return ret_3;
}
else if (1) {
Str ret_4 = S("many");
return ret_4;
}
}
}
static void f_add(T_Shop* v_shop_0, Str v_name_1, I v_count_2) {
L_Item_push(((*v_shop_0)).m_items, ((T_Item){.m_name = v_name_1, .m_count = v_count_2, }));
}
static int f_sell(T_Shop* v_shop_0, Str v_name_1) {
I v_i_2;
{ I end_2 = (((*v_shop_0)).m_items)->len;
for (v_i_2 = ((I)0LL); v_i_2 < end_2; ++v_i_2) {
if ((same(((*L_Item_at(((*v_shop_0)).m_items, v_i_2, 46))).m_name, v_name_1) && (((*L_Item_at(((*v_shop_0)).m_items, v_i_2, 46))).m_count > ((I)0LL)))) {
((*L_Item_at(((*v_shop_0)).m_items, v_i_2, 47))).m_count = sub_(((*L_Item_at(((*v_shop_0)).m_items, v_i_2, 47))).m_count, ((I)1LL), 47);
((*v_shop_0)).m_sold = add_(((*v_shop_0)).m_sold, ((I)1LL), 48);
int ret_5 = 1;
return ret_5;
}
} }
int ret_6 = 0;
return ret_6;
}
static I f_gcd(I v_a_0, I v_b_1) {
I v_rest_2;
I v_a2_3;
I v_b2_4;
while ((v_b_1 != ((I)0LL))) {
v_rest_2 = mod_(v_a_0, v_b_1, 54);
v_a2_3 = v_b_1;
v_b2_4 = v_rest_2;
I ret_7 = f_gcd(v_a2_3, v_b2_4);
return ret_7;
}
return v_a_0;
}
static void f_main(void) {
T_Shop v_shop_0;
I v_turn_1;
Str v_text_2;
I v_i_3;
L_L_int* v_grid_4;
I v_y_5;
L_int* v_row_6;
I v_x_7;
L_int* v_kids_8;
T_Color v_color_9;
I v_x_10;
I v_x_11;
v_shop_0 = ((T_Shop){.m_items = L_Item_new(), .m_sold = ((I)0LL), });
f_add(&(v_shop_0), S("apple"), ((I)2LL));
f_add(&(v_shop_0), S("pear"), ((I)1LL));
{ I end_3 = ((I)3LL);
for (v_turn_1 = ((I)0LL); v_turn_1 < end_3; ++v_turn_1) {
(show(S("apple")), putchar(' '), show(flag(f_sell(&(v_shop_0), S("apple")))), putchar(' '), show(S("pear")), putchar(' '), show(flag(f_sell(&(v_shop_0), S("pear")))), putchar(10));
} }
(show(S("sold")), putchar(' '), show(num((v_shop_0).m_sold)), putchar(' '), show(S("kinds")), putchar(' '), show(num(((v_shop_0).m_items)->len)), putchar(10));
v_text_2 = S("");
{ I end_4 = ((v_shop_0).m_items)->len;
for (v_i_3 = ((I)0LL); v_i_3 < end_4; ++v_i_3) {
v_text_2 = cat(v_text_2, cat(cat(cat(((*L_Item_at((v_shop_0).m_items, v_i_3, 69))).m_name, S("=")), num(((*L_Item_at((v_shop_0).m_items, v_i_3, 69))).m_count)), S(";")));
} }
(show(v_text_2), putchar(' '), show(num((v_text_2).n)), putchar(' '), show(slice_(v_text_2, ((I)0LL), ((I)5LL), 70)), putchar(' '), show(chr_(byte_(v_text_2, ((I)0LL), 70))), putchar(10));
(show(num(f_gcd(((I)1071LL), ((I)462LL)))), putchar(' '), show(num(div_(sub_(0, ((I)7LL), 71), ((I)2LL), 71))), putchar(' '), show(num(mod_(sub_(0, ((I)7LL), 71), ((I)2LL), 71))), putchar(' '), show(flag((!(1) || 0))), putchar(10));
v_grid_4 = L_L_int_new();
{ I end_5 = ((I)3LL);
for (v_y_5 = ((I)0LL); v_y_5 < end_5; ++v_y_5) {
v_row_6 = L_int_new();
{ I end_6 = ((I)3LL);
for (v_x_7 = ((I)0LL); v_x_7 < end_6; ++v_x_7) {
L_int_push(v_row_6, mul_(v_x_7, v_y_5, 76));
} }
L_L_int_push(v_grid_4, v_row_6);
} }
(show(num((*L_int_at((*L_L_int_at(v_grid_4, ((I)2LL), 78)), ((I)2LL), 78)))), putchar(' '), show(num((*L_int_at((*L_L_int_at(v_grid_4, ((I)1LL), 78)), ((I)2LL), 78)))), putchar(' '), show(num((v_grid_4)->len)), putchar(10));
v_kids_8 = L_int_new();
L_int_push(v_kids_8, ((I)3LL));
L_int_push(v_kids_8, ((I)39LL));
(show(num(f_total(((T_Tree){.tag = 1, .m_Many_values = v_kids_8, })))), putchar(' '), show(num(f_total(((T_Tree){.tag = 0, .m_Leaf_value = ((I)7LL), })))), putchar(' '), show(num(f_total(((T_Tree){.tag = 2, })))), putchar(10));
(show(f_word(sub_(0, ((I)1LL), 83))), putchar(' '), show(f_word(((I)0LL))), putchar(' '), show(f_word(((I)7LL))), putchar(10));
v_color_9 = ((T_Color){.tag = 1, });
(show(flag(((v_color_9).tag == (((T_Color){.tag = 1, })).tag))), putchar(' '), show(flag(((v_color_9).tag != (((T_Color){.tag = 0, })).tag))), putchar(10));
v_x_10 = ((I)100LL);
{ T_Tree match_3 = ((T_Tree){.tag = 0, .m_Leaf_value = ((I)5LL), });
if (match_3.tag == 0) {
v_x_11 = match_3.m_Leaf_value;
(show(S("inside")), putchar(' '), show(num(v_x_11)), putchar(10));
}
else if (1) {
;
}
}
(show(S("outside")), putchar(' '), show(num(v_x_10)), putchar(10));
T_Shop_drop(v_shop_0);
L_L_int_drop(v_grid_4);
}
int main(int argc, char** argv) { dust_argc = argc, dust_argv = argv; f_main(); return 0; }
