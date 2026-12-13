#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pass.h"

struct pass_entry {
char *origin;
char *user;
char *pass;
};

static void wipe_mem(void *p, size_t n)
{
volatile unsigned char *v = (volatile unsigned char *)p;

while (n--)
*v++ = 0;
}

static void wipe_free(char *s)
{
if (!s)
return;
wipe_mem(s, strlen(s));
free(s);
}

static int allowed_origin(const char *origin)
{
return origin &&
       (!strncmp(origin, "https://", 8) || !strncmp(origin, "http://", 7));
}

static int pass_path(char *out, size_t size)
{
const char *c = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");

if (c && *c == '/')
return snprintf(out, size, "%s/soie/passwords", c) < (int)size;
if (h && *h)
return snprintf(out, size, "%s/.config/soie/passwords", h) < (int)size;
return 0;
}

static void ensure_parent_dirs(const char *filepath)
{
char dir[4096];
char *slash, *p;
size_t n;

slash = strrchr(filepath, '/');
if (!slash || slash == filepath)
return;
n = (size_t)(slash - filepath);
if (n >= sizeof(dir))
return;
memcpy(dir, filepath, n);
dir[n] = '\0';
for (p = dir + 1; *p; p++) {
if (*p == '/') {
*p = '\0';
(void)mkdir(dir, 0700);
*p = '/';
}
}
(void)mkdir(dir, 0700);
}

static void write_escaped(FILE *fp, const char *s)
{
for (; *s; s++) {
switch (*s) {
case '\\': fputs("\\\\", fp); break;
case '\t': fputs("\\t", fp);  break;
case '\n': fputs("\\n", fp);  break;
case '\r': fputs("\\r", fp);  break;
default:   fputc((unsigned char)*s, fp); break;
}
}
}

static void unescape_field(const char *src, size_t len, char *out, size_t outsz)
{
size_t i = 0, j = 0;

if (!outsz)
return;
while (i < len && j + 1 < outsz) {
if (src[i] == '\\' && i + 1 < len) {
i++;
switch (src[i]) {
case 't':  out[j++] = '\t'; break;
case 'n':  out[j++] = '\n'; break;
case 'r':  out[j++] = '\r'; break;
case '\\': out[j++] = '\\'; break;
default:   out[j++] = src[i]; break;
}
} else {
out[j++] = src[i];
}
i++;
}
out[j] = '\0';
}

static int parse_line(const char *line, char *orig, size_t osz,
                      char *user, size_t usz, char *pass, size_t psz)
{
const char *t1, *t2, *end;

t1 = strchr(line, '\t');
if (!t1)
return 0;
t2 = strchr(t1 + 1, '\t');
if (!t2)
return 0;
end = t2 + 1 + strcspn(t2 + 1, "\r\n");
unescape_field(line, (size_t)(t1 - line), orig, osz);
unescape_field(t1 + 1, (size_t)(t2 - (t1 + 1)), user, usz);
unescape_field(t2 + 1, (size_t)(end - (t2 + 1)), pass, psz);
return orig[0] != '\0' && pass[0] != '\0';
}

static void free_entries(struct pass_entry *list, size_t n)
{
size_t i;

for (i = 0; i < n; i++) {
free(list[i].origin);
wipe_free(list[i].user);
wipe_free(list[i].pass);
}
free(list);
}

void pass_save(const char *origin, const char *user, const char *pass)
{
char path[4096], tmp[4112], line[8192];
char o[512], u[512], p[1024];
struct pass_entry *list = NULL;
size_t n = 0, cap = 0, i;
int found = 0, fd;
FILE *fp;

if (!allowed_origin(origin) || !pass || !*pass)
return;
if (!user)
user = "";
if (!pass_path(path, sizeof(path)))
return;

fp = fopen(path, "r");
if (fp) {
while (fgets(line, sizeof(line), fp)) {
if (!parse_line(line, o, sizeof(o), u, sizeof(u), p, sizeof(p)))
continue;
if (n == cap) {
size_t ncap = cap ? cap * 2 : 16;
struct pass_entry *nl = realloc(list, ncap * sizeof(*nl));
if (!nl)
break;
list = nl;
cap = ncap;
}
list[n].origin = strdup(o);
list[n].user = strdup(u);
list[n].pass = strdup(p);
if (!list[n].origin || !list[n].user || !list[n].pass) {
free(list[n].origin);
wipe_free(list[n].user);
wipe_free(list[n].pass);
break;
}
n++;
}
fclose(fp);
wipe_mem(line, sizeof(line));
wipe_mem(u, sizeof(u));
wipe_mem(p, sizeof(p));
}

for (i = 0; i < n; i++) {
if (!strcmp(list[i].origin, origin)) {
if (*user) {
char *nu = strdup(user);
if (nu) {
wipe_free(list[i].user);
list[i].user = nu;
}
}
{
char *np = strdup(pass);
if (np) {
wipe_free(list[i].pass);
list[i].pass = np;
}
}
found = 1;
break;
}
}
if (!found) {
struct pass_entry *nl = realloc(list, (n + 1) * sizeof(*nl));
if (nl) {
list = nl;
list[n].origin = strdup(origin);
list[n].user = strdup(user);
list[n].pass = strdup(pass);
if (list[n].origin && list[n].user && list[n].pass) {
n++;
} else {
free(list[n].origin);
wipe_free(list[n].user);
wipe_free(list[n].pass);
}
}
}

ensure_parent_dirs(path);
snprintf(tmp, sizeof(tmp), "%s.tmp", path);
fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
if (fd < 0) {
free_entries(list, n);
return;
}
(void)fchmod(fd, 0600);
fp = fdopen(fd, "w");
if (!fp) {
close(fd);
unlink(tmp);
free_entries(list, n);
return;
}
for (i = 0; i < n; i++) {
write_escaped(fp, list[i].origin);
fputc('\t', fp);
write_escaped(fp, list[i].user);
fputc('\t', fp);
write_escaped(fp, list[i].pass);
fputc('\n', fp);
}
fflush(fp);
(void)fsync(fileno(fp));
if (fclose(fp) == 0)
(void)rename(tmp, path);
else
unlink(tmp);
free_entries(list, n);
}

int pass_lookup(const char *origin, char *user, size_t usize,
                char *pass, size_t psize)
{
char path[4096], line[8192];
char o[512], u[512], p[1024];
FILE *fp;
int found = 0;

if (!allowed_origin(origin) || !user || !usize || !pass || !psize)
return 0;
user[0] = '\0';
pass[0] = '\0';
if (!pass_path(path, sizeof(path)))
return 0;
fp = fopen(path, "r");
if (!fp)
return 0;
while (fgets(line, sizeof(line), fp)) {
if (!parse_line(line, o, sizeof(o), u, sizeof(u), p, sizeof(p)))
continue;
if (!strcmp(o, origin)) {
snprintf(user, usize, "%s", u);
snprintf(pass, psize, "%s", p);
found = 1;
break;
}
}
fclose(fp);
wipe_mem(line, sizeof(line));
wipe_mem(u, sizeof(u));
wipe_mem(p, sizeof(p));
return found;
}

void pass_clear(void)
{
char path[4096], tmp[4112];

if (!pass_path(path, sizeof(path)))
return;
unlink(path);
snprintf(tmp, sizeof(tmp), "%s.tmp", path);
unlink(tmp);
}
