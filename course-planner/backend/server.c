/*
 * Automatic Course Prerequisite Planner  -  backend written in C
 *
 *  - tiny HTTP server (sockets)            -> serves the frontend and a JSON API
 *  - file database (planner.db)            -> courses, prerequisites, saved plans (no libraries needed)
 *  - graph algorithms                      -> Kahn's topological sort, cycle detection,
 *                                             semester allocation under a credit limit
 *
 * Build :  make          (or:  gcc -O2 -o planner backend/server.c   [Windows: add -lws2_32])
 * Run   :  ./planner            (http://localhost:8080)
 *          ./planner 9000 my.db public
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <time.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  typedef SOCKET sock_t;
  #define CLOSESOCK closesocket
  #define BADSOCK INVALID_SOCKET
#else
  #include <unistd.h>
  #include <signal.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  typedef int sock_t;
  #define CLOSESOCK close
  #define BADSOCK (-1)
#endif

#define MAXC 200          /* max courses            */
#define MAXE 4000         /* max prerequisite edges */
#define MAXPRE 20         /* max prerequisites per course */
#define REQ_MAX 65536

static const char *pubdir = "public";

/* ------------------------------------------------------------------ */
/*  Growable string buffer                                             */
/* ------------------------------------------------------------------ */
typedef struct { char *d; size_t len, cap; } Buf;

static void b_init(Buf *b) { b->cap = 1024; b->len = 0; b->d = malloc(b->cap); b->d[0] = 0; }
static void b_reset(Buf *b) { b->len = 0; b->d[0] = 0; }
static void b_add(Buf *b, const char *s) {
    size_t n = strlen(s);
    if (b->len + n + 1 > b->cap) {
        while (b->len + n + 1 > b->cap) b->cap *= 2;
        b->d = realloc(b->d, b->cap);
    }
    memcpy(b->d + b->len, s, n + 1);
    b->len += n;
}
static void b_addf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    b_add(b, tmp);
}
static void b_str(Buf *b, const char *s) {           /* JSON string */
    b_add(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') b_add(b, "\\\"");
        else if (c == '\\') b_add(b, "\\\\");
        else if (c == '\n') b_add(b, "\\n");
        else if (c == '\r') b_add(b, "\\r");
        else if (c == '\t') b_add(b, "\\t");
        else if (c < 0x20) b_addf(b, "\\u%04x", c);
        else { char t[2] = { (char)c, 0 }; b_add(b, t); }
    }
    b_add(b, "\"");
}

/* ------------------------------------------------------------------ */
/*  Minimal JSON reading (flat objects, string arrays)                 */
/* ------------------------------------------------------------------ */
static const char *find_key(const char *body, const char *key) {
    char pat[64];
    const char *p = body;
    snprintf(pat, sizeof pat, "\"%s\"", key);
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + strlen(pat);
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q == ':') {
            q++;
            while (*q && isspace((unsigned char)*q)) q++;
            return q;
        }
        p++;
    }
    return NULL;
}
static int json_str(const char *body, const char *key, char *out, size_t n) {
    const char *p = find_key(body, key);
    size_t i = 0;
    if (!p || *p != '"') return 0;
    p++;
    while (*p && *p != '"') {
        char c = *p;
        if (c == '\\' && p[1]) { p++; c = *p; if (c == 'n') c = '\n'; else if (c == 't') c = '\t'; }
        if (i + 1 < n) out[i++] = c;
        p++;
    }
    out[i] = 0;
    return 1;
}
static int json_int(const char *body, const char *key, int *out) {
    const char *p = find_key(body, key);
    char *end;
    long v;
    if (!p) return 0;
    v = strtol(p, &end, 10);
    if (end == p) return 0;
    *out = (int)v;
    return 1;
}
static int json_bool(const char *body, const char *key, int *out) {
    const char *p = find_key(body, key);
    if (!p) return 0;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    return json_int(body, key, out);
}
/* returns number of strings, or -1 if the key is missing / not an array */
static int json_str_array(const char *body, const char *key, char out[][16], int max) {
    const char *p = find_key(body, key);
    int n = 0;
    if (!p || *p != '[') return -1;
    p++;
    while (*p && *p != ']') {
        size_t i = 0;
        char tmp[16];
        while (*p && *p != '"' && *p != ']') p++;
        if (*p != '"') break;
        p++;
        while (*p && *p != '"') { if (i < 15) tmp[i++] = *p; p++; }
        tmp[i] = 0;
        if (*p == '"') p++;
        if (n < max) { strcpy(out[n], tmp); n++; }
    }
    return n;
}

/* ------------------------------------------------------------------ */
/*  Small helpers                                                      */
/* ------------------------------------------------------------------ */
static void trim(char *s) {
    size_t n = strlen(s), a = 0;
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    while (s[a] && isspace((unsigned char)s[a])) a++;
    if (a) memmove(s, s + a, strlen(s + a) + 1);
}
/* uppercase + validate a course code; returns 1 if valid */
static int norm_code(char *s) {
    size_t i, n;
    trim(s);
    n = strlen(s);
    if (n < 1 || n > 15) return 0;
    for (i = 0; i < n; i++) {
        if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '_') return 0;
        s[i] = (char)toupper((unsigned char)s[i]);
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/*  Data store: tables kept in memory and saved to a text database file */
/*                                                                     */
/*    courses(code, title, credits, completed)                         */
/*    prerequisites(course, requires)      <- the edges of the graph   */
/*    plans(id, credit_limit, semesters, courses_planned, created_at)  */
/*                                                                     */
/*  File format (one record per line, fields separated by '|'):        */
/*    C|code|title|credits|completed                                   */
/*    P|course|requires                                                */
/*    H|id|limit|semesters|courses|timestamp                           */
/* ------------------------------------------------------------------ */
typedef struct { char code[16], title[64]; int credits, completed; } Course;
static Course C[MAXC];
static int nc;
static int ea[MAXE], eb[MAXE];   /* edge: course ea[e] must be done before course eb[e] */
static int ne;

typedef struct { int id, limit, semesters, courses; char at[24]; } Hist;
#define MAXH 50
static Hist H[MAXH];
static int nh, next_plan_id = 1;

static char dbfile[512] = "planner.db";

static int find_course(const char *code) {
    int i;
    for (i = 0; i < nc; i++) if (strcmp(C[i].code, code) == 0) return i;
    return -1;
}
static void clean_text(char *s) {            /* keep the data file one-record-per-line */
    for (; *s; s++) if (*s == '|' || (unsigned char)*s < 0x20) *s = ' ';
}
static void db_save(void) {
    char tmp[560];
    FILE *f;
    int i;
    snprintf(tmp, sizeof tmp, "%s.tmp", dbfile);
    f = fopen(tmp, "w");
    if (!f) { fprintf(stderr, "Cannot write %s\n", tmp); return; }
    for (i = 0; i < nc; i++) fprintf(f, "C|%s|%s|%d|%d\n", C[i].code, C[i].title, C[i].credits, C[i].completed);
    for (i = 0; i < ne; i++) fprintf(f, "P|%s|%s\n", C[eb[i]].code, C[ea[i]].code);
    for (i = 0; i < nh; i++) fprintf(f, "H|%d|%d|%d|%d|%s\n", H[i].id, H[i].limit, H[i].semesters, H[i].courses, H[i].at);
    fclose(f);
    remove(dbfile);                           /* needed on Windows, harmless elsewhere */
    rename(tmp, dbfile);
}
static void db_load(void) {
    char line[400];
    FILE *f = fopen(dbfile, "r");
    nc = ne = nh = 0; next_plan_id = 1;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *fld[8];
        int n = 0;
        char *p = line;
        line[strcspn(line, "\r\n")] = 0;
        fld[n++] = p;
        while (*p && n < 8) { if (*p == '|') { *p = 0; fld[n++] = p + 1; } p++; }
        if (fld[0][0] == 'C' && n == 5 && nc < MAXC) {
            snprintf(C[nc].code, sizeof C[nc].code, "%.15s", fld[1]);
            snprintf(C[nc].title, sizeof C[nc].title, "%.63s", fld[2]);
            C[nc].credits = atoi(fld[3]); C[nc].completed = atoi(fld[4]) ? 1 : 0;
            nc++;
        } else if (fld[0][0] == 'P' && n == 3) {
            int b = find_course(fld[1]), a = find_course(fld[2]);
            if (a >= 0 && b >= 0 && ne < MAXE) { ea[ne] = a; eb[ne] = b; ne++; }
        } else if (fld[0][0] == 'H' && n == 6 && nh < MAXH) {
            H[nh].id = atoi(fld[1]); H[nh].limit = atoi(fld[2]); H[nh].semesters = atoi(fld[3]);
            H[nh].courses = atoi(fld[4]); snprintf(H[nh].at, sizeof H[nh].at, "%.23s", fld[5]);
            if (H[nh].id >= next_plan_id) next_plan_id = H[nh].id + 1;
            nh++;
        }
    }
    fclose(f);
}

static int add_edge(int pre, int course) {   /* returns 1 if added */
    int e;
    for (e = 0; e < ne; e++) if (ea[e] == pre && eb[e] == course) return 0;
    if (ne >= MAXE) return 0;
    ea[ne] = pre; eb[ne] = course; ne++;
    return 1;
}
static void remove_course(int d) {
    int i, e, k = 0;
    for (i = d; i < nc - 1; i++) C[i] = C[i + 1];
    nc--;
    for (e = 0; e < ne; e++) {
        if (ea[e] == d || eb[e] == d) continue;
        ea[k] = ea[e] > d ? ea[e] - 1 : ea[e];
        eb[k] = eb[e] > d ? eb[e] - 1 : eb[e];
        k++;
    }
    ne = k;
}

/* true if the whole prerequisite graph contains a cycle (Kahn's algorithm) */
static int has_cycle(void) {
    int indeg[MAXC] = {0}, q[MAXC], qh = 0, qt = 0, i, e;
    for (e = 0; e < ne; e++) indeg[eb[e]]++;
    for (i = 0; i < nc; i++) if (indeg[i] == 0) q[qt++] = i;
    while (qh < qt) {
        int u = q[qh++];
        for (e = 0; e < ne; e++) if (ea[e] == u && --indeg[eb[e]] == 0) q[qt++] = eb[e];
    }
    return qt != nc;
}

/* ------------------------------------------------------------------ */
/*  The planner: topological order + semester allocation               */
/* ------------------------------------------------------------------ */
typedef struct {
    int ok;
    char err[300];
    int order[MAXC], norder;        /* topological order of remaining courses */
    int sem[MAXC];                  /* semester number per course (0 = none)  */
    int semcred[MAXC + 1], nsem;
    int blocked[MAXC], nblocked;
} Plan;

static int *g_height;
static int cmp_prio(const void *a, const void *b) {     /* tallest remaining chain first */
    int x = *(const int *)a, y = *(const int *)b;
    if (g_height[x] != g_height[y]) return g_height[y] - g_height[x];
    return x - y;
}

static void make_plan(int limit, Plan *P) {
    int indeg[MAXC] = {0}, active[MAXC], height[MAXC] = {0}, q[MAXC];
    int qh = 0, qt = 0, nactive = 0, i, e, k;

    memset(P, 0, sizeof *P);
    P->ok = 1;
    for (i = 0; i < nc; i++) { active[i] = !C[i].completed; nactive += active[i]; }

    /* Kahn's algorithm on the courses that are still to be taken */
    for (e = 0; e < ne; e++) if (active[ea[e]] && active[eb[e]]) indeg[eb[e]]++;
    for (i = 0; i < nc; i++) if (active[i] && indeg[i] == 0) q[qt++] = i;
    while (qh < qt) {
        int u = q[qh++];
        P->order[P->norder++] = u;
        for (e = 0; e < ne; e++)
            if (ea[e] == u && active[eb[e]] && --indeg[eb[e]] == 0) q[qt++] = eb[e];
    }
    if (P->norder != nactive) {
        size_t len;
        P->ok = 0;
        snprintf(P->err, sizeof P->err, "Circular prerequisite detected among:");
        for (i = 0; i < nc; i++) if (active[i] && indeg[i] > 0) {
            len = strlen(P->err);
            if (len + 20 < sizeof P->err) snprintf(P->err + len, sizeof P->err - len, " %.15s", C[i].code);
        }
        return;
    }

    /* height = length of the longest chain that still depends on a course */
    for (k = P->norder - 1; k >= 0; k--) {
        int u = P->order[k];
        for (e = 0; e < ne; e++)
            if (ea[e] == u && active[eb[e]] && height[eb[e]] + 1 > height[u]) height[u] = height[eb[e]] + 1;
    }

    /* semester allocation: a course is eligible only when every prerequisite
       was completed earlier or is placed in a strictly earlier semester */
    {
        int scheduled = 0, cur = 0;
        while (scheduled < nactive) {
            int elig[MAXC], nel = 0, used = 0, placed = 0;
            cur++;
            for (i = 0; i < nc; i++) {
                int ready = 1;
                if (!active[i] || P->sem[i]) continue;
                for (e = 0; e < ne; e++)
                    if (eb[e] == i && active[ea[e]] && !(P->sem[ea[e]] && P->sem[ea[e]] < cur)) { ready = 0; break; }
                if (ready) elig[nel++] = i;
            }
            g_height = height;
            qsort(elig, nel, sizeof(int), cmp_prio);
            for (k = 0; k < nel; k++) {
                int c = elig[k];
                if (used + C[c].credits <= limit) { P->sem[c] = cur; used += C[c].credits; placed++; }
            }
            if (!placed) { cur--; break; }
            P->semcred[cur - 1] = used;
            scheduled += placed;
        }
        P->nsem = cur;
    }
    for (i = 0; i < nc; i++) if (active[i] && !P->sem[i]) P->blocked[P->nblocked++] = i;
}

/* ------------------------------------------------------------------ */
/*  API handlers                                                       */
/* ------------------------------------------------------------------ */
static void api_error(Buf *r, int *st, int status, const char *msg) {
    *st = status;
    b_reset(r);
    b_add(r, "{\"error\":");
    b_str(r, msg);
    b_add(r, "}");
}

static void api_list(Buf *r) {
    int i, e;
    b_add(r, "{\"courses\":[");
    for (i = 0; i < nc; i++) {
        int first = 1;
        if (i) b_add(r, ",");
        b_add(r, "{\"code\":"); b_str(r, C[i].code);
        b_add(r, ",\"title\":"); b_str(r, C[i].title);
        b_addf(r, ",\"credits\":%d,\"completed\":%s,\"pre\":[", C[i].credits, C[i].completed ? "true" : "false");
        for (e = 0; e < ne; e++) if (eb[e] == i) {
            if (!first) b_add(r, ",");
            b_str(r, C[ea[e]].code);
            first = 0;
        }
        b_add(r, "]}");
    }
    b_add(r, "]}");
}

/* validates a list of prerequisite codes; returns 1 if all fine, otherwise writes the error */
static int check_prereqs(char pre[][16], int np, const char *self, Buf *r, int *st) {
    int i;
    for (i = 0; i < np; i++) {
        if (!norm_code(pre[i])) { api_error(r, st, 400, "Invalid prerequisite code."); return 0; }
        if (strcmp(pre[i], self) == 0) { api_error(r, st, 400, "A course cannot be its own prerequisite."); return 0; }
        if (find_course(pre[i]) < 0) { api_error(r, st, 400, "Unknown prerequisite course."); return 0; }
    }
    return 1;
}

static void api_add(const char *body, Buf *r, int *st) {
    char code[64] = "", title[128] = "", pre[MAXPRE][16];
    int credits = 0, np, i;

    if (!json_str(body, "code", code, sizeof code) || !json_str(body, "title", title, sizeof title) ||
        !json_int(body, "credits", &credits)) { api_error(r, st, 400, "Enter a course code, course name and credits."); return; }
    if (!norm_code(code)) { api_error(r, st, 400, "Course code must be 1-15 letters, digits, '-' or '_'."); return; }
    clean_text(title); trim(title);
    if (!title[0] || strlen(title) > 63) { api_error(r, st, 400, "Course name must be 1-63 characters."); return; }
    if (credits < 1 || credits > 10) { api_error(r, st, 400, "Credits must be between 1 and 10."); return; }
    if (nc >= MAXC) { api_error(r, st, 400, "Course limit reached."); return; }
    if (find_course(code) >= 0) { api_error(r, st, 409, "That course code already exists."); return; }
    np = json_str_array(body, "pre", pre, MAXPRE);
    if (np < 0) np = 0;
    if (!check_prereqs(pre, np, code, r, st)) return;

    snprintf(C[nc].code, sizeof C[nc].code, "%s", code);
    snprintf(C[nc].title, sizeof C[nc].title, "%s", title);
    C[nc].credits = credits; C[nc].completed = 0;
    nc++;
    for (i = 0; i < np; i++) add_edge(find_course(pre[i]), nc - 1);
    db_save();
    *st = 201;
    b_add(r, "{\"ok\":true}");
}

static void api_set_prereqs(const char *code, const char *body, Buf *r, int *st) {
    char pre[MAXPRE][16];
    int np, i, c = find_course(code), e, k = 0;
    static int bea[MAXE], beb[MAXE];
    int bne;
    if (c < 0) { api_error(r, st, 404, "Course not found."); return; }
    np = json_str_array(body, "pre", pre, MAXPRE);
    if (np < 0) { api_error(r, st, 400, "Send the prerequisites as an array."); return; }
    if (!check_prereqs(pre, np, code, r, st)) return;

    memcpy(bea, ea, sizeof(int) * (size_t)ne); memcpy(beb, eb, sizeof(int) * (size_t)ne); bne = ne;   /* backup */
    for (e = 0; e < ne; e++) if (eb[e] != c) { ea[k] = ea[e]; eb[k] = eb[e]; k++; }
    ne = k;
    for (i = 0; i < np; i++) add_edge(find_course(pre[i]), c);
    if (has_cycle()) {
        memcpy(ea, bea, sizeof(int) * (size_t)bne); memcpy(eb, beb, sizeof(int) * (size_t)bne); ne = bne;
        api_error(r, st, 409, "That change would create a circular prerequisite, so it was not saved.");
        return;
    }
    db_save();
    b_add(r, "{\"ok\":true}");
}

static void api_set_completed(const char *code, const char *body, Buf *r, int *st) {
    int v = 0, c = find_course(code);
    if (c < 0) { api_error(r, st, 404, "Course not found."); return; }
    if (!json_bool(body, "completed", &v)) { api_error(r, st, 400, "Send completed as true or false."); return; }
    C[c].completed = v ? 1 : 0;
    db_save();
    b_add(r, "{\"ok\":true}");
}

static void api_delete(const char *code, Buf *r, int *st) {
    int c = find_course(code);
    if (c < 0) { api_error(r, st, 404, "Course not found."); return; }
    remove_course(c);
    db_save();
    b_add(r, "{\"ok\":true}");
}

static void load_sample(void) {
    static const char *rows[][3] = {
        {"CS101","Intro to Programming","3"},{"MA101","Discrete Mathematics","3"},{"CS201","Data Structures","3"},
        {"CS202","Database Systems","3"},{"CS301","Algorithms","4"},{"CS302","Web Engineering","3"},{"CS401","AI Fundamentals","3"}};
    static const char *edges[][2] = {{"CS201","CS101"},{"CS202","CS101"},{"CS301","CS201"},{"CS301","MA101"},{"CS302","CS202"},{"CS401","CS301"}};
    size_t i;
    nc = ne = nh = 0;
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        snprintf(C[nc].code, sizeof C[nc].code, "%s", rows[i][0]);
        snprintf(C[nc].title, sizeof C[nc].title, "%s", rows[i][1]);
        C[nc].credits = atoi(rows[i][2]); C[nc].completed = 0; nc++;
    }
    for (i = 0; i < sizeof edges / sizeof edges[0]; i++) add_edge(find_course(edges[i][1]), find_course(edges[i][0]));
    db_save();
}

static void api_plan(const char *body, Buf *r, int *st) {
    static Plan P;
    int limit = 0, i, s, k, first;

    if (!json_int(body, "limit", &limit) || limit < 1 || limit > 60) {
        api_error(r, st, 400, "Enter a semester credit limit between 1 and 60."); return;
    }
    if (nc == 0) { api_error(r, st, 400, "Add courses first."); return; }
    make_plan(limit, &P);
    if (!P.ok) { api_error(r, st, 422, P.err); return; }

    b_addf(r, "{\"ok\":true,\"limit\":%d,\"order\":[", limit);
    for (k = 0; k < P.norder; k++) { if (k) b_add(r, ","); b_str(r, C[P.order[k]].code); }
    b_add(r, "],\"semesters\":[");
    for (s = 1; s <= P.nsem; s++) {
        if (s > 1) b_add(r, ",");
        b_addf(r, "{\"number\":%d,\"credits\":%d,\"courses\":[", s, P.semcred[s - 1]);
        first = 1;
        for (k = 0; k < P.norder; k++) if (P.sem[P.order[k]] == s) {
            if (!first) b_add(r, ",");
            b_str(r, C[P.order[k]].code);
            first = 0;
        }
        b_add(r, "]}");
    }
    b_add(r, "],\"blocked\":[");
    for (k = 0; k < P.nblocked; k++) {
        i = P.blocked[k];
        if (k) b_add(r, ",");
        b_add(r, "{\"code\":"); b_str(r, C[i].code);
        b_add(r, ",\"reason\":");
        if (C[i].credits > limit) {
            char msg[128];
            snprintf(msg, sizeof msg, "Needs %d credits, which is more than the %d-credit limit.", C[i].credits, limit);
            b_str(r, msg);
        } else b_str(r, "Waiting on a prerequisite that cannot be scheduled.");
        b_add(r, "}");
    }
    {
        int done = 0;
        for (i = 0; i < nc; i++) done += C[i].completed;
        b_addf(r, "],\"completedCount\":%d,\"remaining\":%d}", done, P.norder);
    }

    /* save to history (keep the newest MAXH) */
    if (nh == MAXH) { memmove(H, H + 1, sizeof(Hist) * (MAXH - 1)); nh--; }
    H[nh].id = next_plan_id++; H[nh].limit = limit; H[nh].semesters = P.nsem; H[nh].courses = P.norder - P.nblocked;
    { time_t t = time(NULL); strftime(H[nh].at, sizeof H[nh].at, "%Y-%m-%d %H:%M:%S", localtime(&t)); }
    nh++;
    db_save();
}

static void api_plans(Buf *r) {
    int i, shown = 0;
    b_add(r, "{\"plans\":[");
    for (i = nh - 1; i >= 0 && shown < 5; i--, shown++) {
        if (shown) b_add(r, ",");
        b_addf(r, "{\"id\":%d,\"limit\":%d,\"semesters\":%d,\"courses\":%d,\"createdAt\":", H[i].id, H[i].limit, H[i].semesters, H[i].courses);
        b_str(r, H[i].at);
        b_add(r, "}");
    }
    b_add(r, "]}");
}

/* ------------------------------------------------------------------ */
/*  HTTP plumbing                                                      */
/* ------------------------------------------------------------------ */
static void send_all(sock_t s, const char *d, size_t n) {
    while (n > 0) {
        int k = (int)send(s, d, (int)n, 0);
        if (k <= 0) return;
        d += k; n -= (size_t)k;
    }
}
static void send_resp(sock_t s, int st, const char *ctype, const char *body, size_t n) {
    char h[320];
    const char *txt = st == 200 ? "OK" : st == 201 ? "Created" : st == 400 ? "Bad Request" :
                      st == 404 ? "Not Found" : st == 409 ? "Conflict" : st == 422 ? "Unprocessable Entity" :
                      st == 413 ? "Payload Too Large" : "Internal Server Error";
    int hl = snprintf(h, sizeof h,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
        st, txt, ctype, (unsigned long)n);
    send_all(s, h, (size_t)hl);
    send_all(s, body, n);
}

static const char *mime(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (!strcmp(dot, ".html")) return "text/html; charset=utf-8";
    if (!strcmp(dot, ".css")) return "text/css; charset=utf-8";
    if (!strcmp(dot, ".js")) return "text/javascript; charset=utf-8";
    if (!strcmp(dot, ".svg")) return "image/svg+xml";
    if (!strcmp(dot, ".json")) return "application/json";
    return "application/octet-stream";
}

static void serve_static(sock_t s, const char *path) {
    char fp[600];
    FILE *f;
    long n;
    char *data;
    if (!strcmp(path, "/")) path = "/index.html";
    if (strstr(path, "..") || strchr(path, '\\')) { send_resp(s, 404, "text/plain", "Not found", 9); return; }
    snprintf(fp, sizeof fp, "%s%s", pubdir, path);
    f = fopen(fp, "rb");
    if (!f) { send_resp(s, 404, "text/plain", "Not found", 9); return; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n + 1);
    if (!data) { fclose(f); send_resp(s, 500, "text/plain", "Error", 5); return; }
    n = (long)fread(data, 1, (size_t)n, f);
    fclose(f);
    send_resp(s, 200, mime(fp), data, (size_t)n);
    free(data);
}

static void route(sock_t s, const char *method, char *path, const char *body) {
    Buf r;
    int st = 200;
    char *q = strchr(path, '?');
    if (q) *q = 0;

    if (strncmp(path, "/api/", 5) != 0) {
        if (!strcmp(method, "GET")) serve_static(s, path);
        else send_resp(s, 404, "text/plain", "Not found", 9);
        return;
    }
    b_init(&r);
    if (!strcmp(path, "/api/courses") && !strcmp(method, "GET")) api_list(&r);
    else if (!strcmp(path, "/api/courses") && !strcmp(method, "POST")) api_add(body, &r, &st);
    else if (!strncmp(path, "/api/courses/", 13)) {
        char code[64];
        char *action = strchr(path + 13, '/');
        if (action) *action++ = 0;
        snprintf(code, sizeof code, "%.63s", path + 13);
        if (!norm_code(code)) api_error(&r, &st, 400, "Invalid course code.");
        else if (!action && !strcmp(method, "DELETE")) api_delete(code, &r, &st);
        else if (action && !strcmp(action, "completed") && !strcmp(method, "PUT")) api_set_completed(code, body, &r, &st);
        else if (action && !strcmp(action, "prereqs") && !strcmp(method, "PUT")) api_set_prereqs(code, body, &r, &st);
        else api_error(&r, &st, 404, "Unknown endpoint.");
    }
    else if (!strcmp(path, "/api/sample") && !strcmp(method, "POST")) { load_sample(); b_add(&r, "{\"ok\":true}"); }
    else if (!strcmp(path, "/api/clear") && !strcmp(method, "POST")) { nc = ne = nh = 0; db_save(); b_add(&r, "{\"ok\":true}"); }
    else if (!strcmp(path, "/api/plan") && !strcmp(method, "POST")) api_plan(body, &r, &st);
    else if (!strcmp(path, "/api/plans") && !strcmp(method, "GET")) api_plans(&r);
    else api_error(&r, &st, 404, "Unknown endpoint.");

    send_resp(s, st, "application/json", r.d, r.len);
    free(r.d);
}

static void handle_client(sock_t s) {
    static char req[REQ_MAX + 1];
    int total = 0, hdr_end = -1, content_len = 0;
    char method[8] = "", path[300] = "";

    while (total < REQ_MAX) {
        int k = (int)recv(s, req + total, REQ_MAX - total, 0);
        if (k <= 0) break;
        total += k;
        req[total] = 0;
        if (hdr_end < 0) {
            char *e = strstr(req, "\r\n\r\n");
            if (e) {
                char *cl;
                size_t i, hl;
                hdr_end = (int)(e - req) + 4;
                hl = (size_t)hdr_end;
                /* case-insensitive search for Content-Length inside the header block */
                for (cl = req; cl < req + hl; cl++) {
                    if (strncmp(cl, "\r\n", 2) == 0 || cl == req) {
                        const char *h = (cl == req) ? cl : cl + 2;
                        const char *name = "content-length:";
                        for (i = 0; name[i] && tolower((unsigned char)h[i]) == name[i]; i++) ;
                        if (!name[i]) { content_len = atoi(h + i); break; }
                    }
                }
            }
        }
        if (hdr_end >= 0 && total >= hdr_end + content_len) break;
    }
    if (hdr_end < 0) return;
    if (content_len > REQ_MAX - hdr_end) { send_resp(s, 413, "text/plain", "Too large", 9); return; }
    req[total] = 0;
    if (sscanf(req, "%7s %299s", method, path) != 2) return;
    route(s, method, path, req + hdr_end);
}


int main(int argc, char **argv) {
    int port = 8080;
    sock_t srv;
    struct sockaddr_in addr;
    int yes = 1;

    if (argc > 1) port = atoi(argv[1]);
    if (argc > 2) snprintf(dbfile, sizeof dbfile, "%.500s", argv[2]);
    if (argc > 3) pubdir = argv[3];

#ifdef _WIN32
    { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); }
#else
    signal(SIGPIPE, SIG_IGN);
#endif

    db_load();

    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == BADSOCK) { perror("socket"); return 1; }
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);      /* local machine only */
    addr.sin_port = htons((unsigned short)port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "Cannot use port %d (is the planner already running?). Try: planner 9000\n", port);
        return 1;
    }
    if (listen(srv, 16) < 0) { perror("listen"); return 1; }

    printf("Course Prerequisite Planner running at http://localhost:%d\n", port);
    printf("Database file: %s   Frontend folder: %s   (Ctrl+C to stop)\n", dbfile, pubdir);
    fflush(stdout);

    for (;;) {
        sock_t c = accept(srv, NULL, NULL);
        if (c == BADSOCK) continue;
        handle_client(c);
        CLOSESOCK(c);
    }
}
