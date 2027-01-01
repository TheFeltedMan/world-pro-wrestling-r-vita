// The PS2 memory card, kept as ordinary files in the "save" folder next to the game data.
#include "rt.h"
#undef LEAN
#define LEAN(a) static void body_##a(LP); extern "C" void native_##a(LP) { KGuard k(ctx); body_##a(ram, ctx); } static void body_##a(LP)
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>
#define A(i) ((uint32_t)LO(i))
#define P(i) (ram + (A(i) & 0x1ffffff))
#define G32(a) (*(uint32_t *)(ram + ((a) & 0x1ffffff)))
#define RETV(v) do { LO(2) = (uint64_t)(int64_t)(int32_t)(v); return; } while (0)
static bool pend; static int pOp, pRes; static FILE *fds[8];
static void done(int op, int res, const char *what = "") { static int n; if (n++ < 300) hostLog("memory card request %d %s -> %d", op, what, res); pend = true; pOp = op; pRes = res; }
static std::string root() { std::string s = std::string(hostDir()) + "save"; static bool made; if (!made) { made = true; mkdir(s.c_str(), 0777); } return s; }
static std::string full(const char *n) { std::string s = root(), r; for (const char *p = n; *p;) { while (*p == '/') ++p; std::string part; while (*p && *p != '/') part += *p++; if (part.empty() || part == "." || part == "..") continue; for (char &c : part) if ((uint8_t)c < 32 || strchr("<>:\"\\|", c)) c = '_'; r += "/" + part; } return s + r; } // stays inside the save folder
static bool match(const char *p, const char *s) { if (!*p) return !*s; if (*p == '*') { do if (match(p + 1, s)) return true; while (*s++); return false; } return *s && (*p == '?' || *p == *s) && match(p + 1, s + 1); }
LEAN(1219c8) { root(); LO(2) = 0; } LEAN(121c60) { LO(2) = 0; }
LEAN(1224e0) { if (!pend) RETV(-1); pend = false; if (A(5)) G32(A(5)) = pOp; if (A(6)) G32(A(6)) = pRes; LO(2) = 1; }
LEAN(122600) { const bool ok = A(4) == 0 && A(5) == 0; if (A(6)) G32(A(6)) = ok ? 2 : 0; if (A(7)) G32(A(7)) = ok ? 0x1f00 : 0; if (A(8)) G32(A(8)) = ok; pend = true; pOp = 1; pRes = ok ? 0 : -10; LO(2) = 0; } // card in the first slot, formatted, 8 MB free
LEAN(121ea0)
{ // open: 1 read, 2 write, 0x200 create
    const char *n = (const char *)P(6); const uint32_t m = A(7); const std::string f = full(n); int fd = -1; if (A(4) == 0) for (int i = 0; i < 8; ++i) if (!fds[i]) { FILE *h = fopen(f.c_str(), "r+b"); if (!h && (m & 0x200)) h = fopen(f.c_str(), "w+b"); if (h) { setvbuf(h, nullptr, _IOFBF, 256 * 1024); /* the card is read and written in large pieces */ fds[i] = h; fd = i; } break; } done(2, A(4) ? -10 : fd < 0 ? -4 : fd, n); LO(2) = 0;
}
LEAN(121fc8) { const char *n = (const char *)P(6); struct stat st; const std::string f = full(n); const int r = A(4) ? -10 : !stat(f.c_str(), &st) ? -4 : mkdir(f.c_str(), 0777) ? -3 : 0; done(11, r, n); LO(2) = 0; }
static FILE *get(uint32_t i) { return i < 8 ? fds[i] : nullptr; }
LEAN(122000) { FILE *f = get(A(4)); int r = -4; if (f) { r = fclose(f) ? -5 : 0; fds[A(4)] = nullptr; } done(3, r); LO(2) = 0; }
LEAN(1220c0) { FILE *f = get(A(4)); int r = -4; if (f) { fseek(f, (int)A(5), A(6) == 0 ? SEEK_SET : A(6) == 1 ? SEEK_CUR : SEEK_END); r = ftell(f); } done(4, r); LO(2) = 0; }
LEAN(122250) { FILE *f = get(A(4)); done(5, f ? (int)fread(P(5), 1, std::min<uint32_t>(A(6), 0x2000000 - (A(5) & 0x1ffffff)), f) : -4, "read"); LO(2) = 0; }
LEAN(122368) { FILE *f = get(A(4)); done(6, f ? (int)fwrite(P(5), 1, std::min<uint32_t>(A(6), 0x2000000 - (A(5) & 0x1ffffff)), f) : -4, "write"); LO(2) = 0; }
LEAN(122d00) { FILE *f = get(A(4)); if (f) fflush(f); done(10, f ? 0 : -4); LO(2) = 0; }
LEAN(1229d0) { if (A(7)) strcpy((char *)P(7), "/"); done(12, 0); LO(2) = 0; }
LEAN(1227f0)
{ // folder listing with wildcards; mode 1 continues the previous one
    struct Ent { std::string name; bool dir; uint32_t size; time_t t; }; static std::vector<Ent> list; static size_t at; const char *n = (const char *)P(6); int r = 0;
    if (A(4) == 0 && !(A(7) & 1))
    {
        list.clear(); at = 0; std::string q = n; const size_t k = q.rfind('/'); const std::string dir = k == std::string::npos ? "" : q.substr(0, k), pat = k == std::string::npos ? q : q.substr(k + 1); std::string where = dir;
        if (dir.find('*') != std::string::npos || dir.find('?') != std::string::npos) { if (DIR *d = opendir(root().c_str())) { while (dirent *e = readdir(d)) if (match(dir.c_str() + (dir[0] == '/'), e->d_name)) where = e->d_name; closedir(d); } }
        const std::string f = full(where.c_str()); if (DIR *d = opendir(f.c_str())) { if (where.size() > 1) for (const char *s : {".", ".."}) if (match(pat.c_str(), s)) list.push_back({s, true, 0, time(nullptr)}); while (dirent *e = readdir(d)) { if (e->d_name[0] == '.' || !match(pat.c_str(), e->d_name)) continue; struct stat st; if (stat((f + "/" + e->d_name).c_str(), &st)) continue; list.push_back({e->d_name, S_ISDIR(st.st_mode), (uint32_t)st.st_size, st.st_mtime}); } closedir(d); } else r = -4;
    }
    if (A(4)) r = -10; else if (r == 0) { uint8_t *o = P(9); while (at < list.size() && r < (int)A(8)) { const Ent &e = list[at++]; memset(o, 0, 64); struct tm t = *localtime(&e.t); const uint8_t ts[6] = {0, (uint8_t)t.tm_sec, (uint8_t)t.tm_min, (uint8_t)t.tm_hour, (uint8_t)t.tm_mday, (uint8_t)(t.tm_mon + 1)}; const uint16_t y = t.tm_year + 1900; for (int k = 0; k < 2; ++k) { memcpy(o + k * 8, ts, 6); memcpy(o + k * 8 + 6, &y, 2); } memcpy(o + 16, &e.size, 4); const uint16_t attr = e.dir ? 0x8427 : 0x8497; memcpy(o + 20, &attr, 2); strncpy((char *)o + 32, e.name.c_str(), 31); o += 64; ++r; } }
    done(13, r, n); LO(2) = 0;
}
LEAN(122be0) { const char *n = (const char *)P(6); done(15, A(4) ? -10 : remove(full(n).c_str()) ? -4 : 0, n); LO(2) = 0; }
LEAN(122b10) { done(16, 0, "format (ignored)"); LO(2) = 0; } LEAN(122dc0) { done(14, 0); LO(2) = 0; } LEAN(1231b8) { done(18, 100); LO(2) = 0; }
