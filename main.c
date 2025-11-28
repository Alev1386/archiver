#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>

#ifdef _WIN32
  #include <direct.h>
  #define MKDIR(p) _mkdir(p)
  #define PATH_SEP '\\'
#else
  #include <unistd.h>
  #define MKDIR(p) mkdir(p, 0777)
  #define PATH_SEP '/'
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MAX_PASSWORD_LEN 256

/* ===== Little-endian helpers: прототипы ===== */
static int write_u32_le(FILE* f, uint32_t v);
static int read_u32_le(FILE* f, uint32_t* out);

/* ===================== Utilities ===================== */

static char* c_strdup(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char* p = (char*)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int is_directory(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return S_ISDIR(st.st_mode) ? 1 : 0;
}

static long get_file_size(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0L;
    return (long)st.st_size;
}

static void get_current_time_str(char out[20]) {
    time_t t = time(NULL);
    struct tm* tmv = localtime(&t);
    if (tmv) strftime(out, 20, "%Y-%m-%d %H:%M:%S", tmv);
    else snprintf(out, 20, "0000-00-00 00:00:00");
}

/* ===================== Path helpers ===================== */

static void normalize_seps(char* s) {
    for (; *s; ++s) {
#ifdef _WIN32
        if (*s == '/') *s = '\\';
#else
        if (*s == '\\') *s = '/';
#endif
    }
}

#ifdef _WIN32
static int is_abs_path(const char* p) {
    if (!p || !p[0]) return 0;
    if ((p[0] && p[1] == ':') && (p[2] == '\\' || p[2] == '/')) return 1;
    if ((p[0] == '\\' && p[1] == '\\')) return 1;
    if (p[0] == '/' || p[0] == '\\') return 1;
    return 0;
}
#else
static int is_abs_path(const char* p) { return p && p[0] == '/'; }
#endif

static void make_relative_to_base(const char* base, const char* path, char* out, size_t outsz) {
    char bbuf[PATH_MAX], pbuf[PATH_MAX];
    snprintf(bbuf, sizeof(bbuf), "%s", base);
    snprintf(pbuf, sizeof(pbuf), "%s", path);
    normalize_seps(bbuf);
    normalize_seps(pbuf);

    size_t blen = strlen(bbuf);
    if (blen > 0 && strncmp(pbuf, bbuf, blen) == 0) {
        const char* p = pbuf + blen;
        if (*p == PATH_SEP) ++p;
        snprintf(out, outsz, "%s", p);
    } else {
        snprintf(out, outsz, "%s", path);
    }
}

/* ===================== mkdir -p ===================== */

static int mkdir_p_dir(const char* dirpath) {
    char tmp[PATH_MAX];
    size_t len = strlen(dirpath);
    if (len == 0 || len >= sizeof(tmp)) return 0;

    strcpy(tmp, dirpath);
    normalize_seps(tmp);

    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] == PATH_SEP) {
            tmp[i] = '\0';
            if (tmp[0] != '\0') {
                MKDIR(tmp);
            }
            tmp[i] = PATH_SEP;
        }
    }
    if (tmp[0] != '\0') {
        MKDIR(tmp);
    }
    return 1;
}

static int mkdir_p_for_file(const char* filepath) {
    char buf[PATH_MAX];
    size_t n = strlen(filepath);
    if (n == 0 || n >= sizeof(buf)) return 0;

    strcpy(buf, filepath);
    normalize_seps(buf);

    char* slash = strrchr(buf, PATH_SEP);
    if (!slash) return 1;
    *slash = '\0';
    if (buf[0] == '\0') return 1;

    return mkdir_p_dir(buf);
}

/* ===================== File list ===================== */

typedef struct {
    char* path;
    char* name;
    long  size;
    int   is_dir;
} FileInfo;

typedef struct {
    FileInfo* items;
    size_t size;
    size_t capacity;
} FileList;

static void filelist_init(FileList* fl) {
    fl->items = NULL;
    fl->size = 0;
    fl->capacity = 0;
}

static void filelist_free(FileList* fl) {
    if (!fl) return;
    for (size_t i = 0; i < fl->size; ++i) {
        free(fl->items[i].path);
        free(fl->items[i].name);
    }
    free(fl->items);
    fl->items = NULL;
    fl->size = fl->capacity = 0;
}

static int filelist_push(FileList* fl, const FileInfo* fi) {
    if (fl->size == fl->capacity) {
        size_t nc = fl->capacity ? fl->capacity * 2 : 64;
        FileInfo* np = (FileInfo*)realloc(fl->items, nc * sizeof(FileInfo));
        if (!np) return 0;
        fl->items = np;
        fl->capacity = nc;
    }
    fl->items[fl->size++] = *fi;
    return 1;
}

/* ===================== Archiver struct ===================== */

typedef struct {
    FileList files;
    char archive_time[20];
} Archiver;

static void archiver_init(Archiver* a) {
    filelist_init(&a->files);
    get_current_time_str(a->archive_time);
}
static void archiver_destroy(Archiver* a) {
    filelist_free(&a->files);
}

/* ===================== Little-endian helpers (реализация) ===================== */

static int write_u32_le(FILE* f, uint32_t v) {
    unsigned char b[4] = {
        (unsigned char)(v & 0xFF),
        (unsigned char)((v >> 8) & 0xFF),
        (unsigned char)((v >> 16) & 0xFF),
        (unsigned char)((v >> 24) & 0xFF)
    };
    return fwrite(b,1,4,f)==4;
}

static int read_u32_le(FILE* f, uint32_t* out) {
    unsigned char b[4];
    if (fread(b,1,4,f)!=4) return 0;
    *out = (uint32_t)b[0]
         | ((uint32_t)b[1]<<8)
         | ((uint32_t)b[2]<<16)
         | ((uint32_t)b[3]<<24);
    return 1;
}

/* ===================== Password helpers ===================== */

static int write_password(FILE* f, const char* password) {
    uint32_t len = (uint32_t)strlen(password);
    if (len > MAX_PASSWORD_LEN - 1)
        len = MAX_PASSWORD_LEN - 1;

    if (!write_u32_le(f, len)) return 0;
    if (fwrite(password, 1, len, f) != len) return 0;
    return 1;
}

static int read_password(FILE* f, char* out, size_t out_sz) {
    uint32_t len = 0;
    if (!read_u32_le(f, &len)) return 0;
    if (len >= out_sz) {
        fprintf(stderr, "Stored password too long.\n");
        return 0;
    }
    if (fread(out, 1, len, f) != len) return 0;
    out[len] = '\0';
    return 1;
}

/* ===================== Collect files ===================== */

static void collect_files_recursive(Archiver* a, const char* directory) {
    DIR* d = opendir(directory);
    if (!d) {
        perror("opendir");
        fprintf(stderr, "Failed to open directory: %s\n", directory);
        return;
    }
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        char full_path[PATH_MAX];
        snprintf(full_path, sizeof(full_path), "%s%c%s", directory, PATH_SEP, ent->d_name);

        FileInfo info;
        info.path = c_strdup(full_path);
        info.name = c_strdup(ent->d_name);
        info.is_dir = is_directory(full_path);
        info.size = info.is_dir ? 0L : get_file_size(full_path);

        if (!info.path || !info.name || !filelist_push(&a->files, &info)) {
            fprintf(stderr, "Memory/error while adding %s\n", full_path);
            free(info.path);
            free(info.name);
        }

        if (info.is_dir) collect_files_recursive(a, full_path);
    }
    closedir(d);
}

/* ===================== Create archive (with password) ===================== */

enum { ENTRY_FILE=0, ENTRY_DIR=1 };

static int create_archive(const char* source_dir, const char* archive_name, const char* password) {
    Archiver arc;
    archiver_init(&arc);

    DIR* d = opendir(source_dir);
    if (!d) {
        perror("opendir");
        fprintf(stderr, "Error: directory '%s' does not exist!\n", source_dir);
        archiver_destroy(&arc);
        return 0;
    }
    closedir(d);

    collect_files_recursive(&arc, source_dir);
    if (arc.files.size == 0) {
        fprintf(stderr, "Error: no files to archive in '%s'!\n", source_dir);
        archiver_destroy(&arc);
        return 0;
    }

    FILE* af = fopen(archive_name, "wb");
    if (!af) {
        perror("fopen");
        fprintf(stderr, "Error: failed to create archive '%s'!\n", archive_name);
        archiver_destroy(&arc);
        return 0;
    }

    const char magic[6] = "SARC2";
    if (fwrite(magic,1,5,af) != 5) {
        fclose(af);
        archiver_destroy(&arc);
        return 0;
    }

    /* пароль в заголовке */
    if (!write_password(af, password)) {
        fprintf(stderr, "Error writing password.\n");
        fclose(af);
        archiver_destroy(&arc);
        return 0;
    }

    /* количество записей */
    if (!write_u32_le(af, (uint32_t)arc.files.size)) {
        fclose(af);
        archiver_destroy(&arc);
        return 0;
    }

    /* время архивации */
    char timebuf[20];
    get_current_time_str(timebuf);
    if (fwrite(timebuf,1,19,af) != 19) {
        fclose(af);
        archiver_destroy(&arc);
        return 0;
    }

    /* записи */
    for (size_t i = 0; i < arc.files.size; ++i) {
        FileInfo* fi = &arc.files.items[i];

        char rel[PATH_MAX];
        make_relative_to_base(source_dir, fi->path, rel, sizeof(rel));
        normalize_seps(rel);

        unsigned char type = fi->is_dir ? ENTRY_DIR : ENTRY_FILE;
        uint32_t plen = (uint32_t)strlen(rel);

        if (fwrite(&type,1,1,af) != 1) { fclose(af); archiver_destroy(&arc); return 0; }
        if (!write_u32_le(af, plen))   { fclose(af); archiver_destroy(&arc); return 0; }
        if (fwrite(rel,1,plen,af) != plen) { fclose(af); archiver_destroy(&arc); return 0; }

        if (type == ENTRY_FILE) {
            uint32_t size = (uint32_t)fi->size;
            if (!write_u32_le(af, size)) { fclose(af); archiver_destroy(&arc); return 0; }

            FILE* sf = fopen(fi->path, "rb");
            if (!sf) {
                perror("fopen");
                fprintf(stderr, "Skip file (cannot open): %s\n", fi->path);
                continue;
            }

            char buf[8192];
            size_t r;
            while ((r = fread(buf,1,sizeof(buf),sf)) > 0) {
                if (fwrite(buf,1,r,af) != r) {
                    fprintf(stderr,"Write error to archive.\n");
                    fclose(sf);
                    fclose(af);
                    archiver_destroy(&arc);
                    return 0;
                }
            }
            fclose(sf);
        }
    }

    fclose(af);
    printf("Archive created: %s\n", archive_name);
    printf("Files stored: %zu\n", arc.files.size);

    archiver_destroy(&arc);
    return 1;
}

/* ===================== Extract archive (with password) ===================== */

static int extract_archive(const char* archive_name, const char* target_dir, const char* password) {
    FILE* af = fopen(archive_name, "rb");
    if (!af) {
        perror("fopen");
        fprintf(stderr,"Error: archive '%s' not found!\n", archive_name);
        return 0;
    }

    char magic[5];
    if (fread(magic,1,5,af) != 5 || memcmp(magic,"SARC2",5) != 0) {
        fprintf(stderr,"Bad archive: wrong magic.\n");
        fclose(af);
        return 0;
    }

    char stored_password[MAX_PASSWORD_LEN];
    if (!read_password(af, stored_password, sizeof(stored_password))) {
        fprintf(stderr,"Error reading password from archive.\n");
        fclose(af);
        return 0;
    }

    if (strcmp(stored_password, password) != 0) {
        fprintf(stderr,"Wrong password. Extraction denied.\n");
        fclose(af);
        return 0;
    }

    uint32_t count = 0;
    if (!read_u32_le(af, &count)) {
        fprintf(stderr,"Bad archive: missing entry count.\n");
        fclose(af);
        return 0;
    }

    char t[20];
    if (fread(t,1,19,af) != 19) {
        fprintf(stderr,"Bad archive: missing time.\n");
        fclose(af);
        return 0;
    }
    t[19] = '\0';
    printf("Archive time: %s\n", t);

    if (!mkdir_p_dir(target_dir)) {
        fprintf(stderr,"Failed to create target dir: %s (errno=%d)\n", target_dir, errno);
        fclose(af);
        return 0;
    }

    for (uint32_t i = 0; i < count; ++i) {
        unsigned char type;
        if (fread(&type,1,1,af) != 1) {
            fprintf(stderr,"Unexpected EOF (type).\n");
            fclose(af);
            return 0;
        }

        uint32_t plen;
        if (!read_u32_le(af,&plen) || plen == 0 || plen >= PATH_MAX) {
            fprintf(stderr,"Bad path length.\n");
            fclose(af);
            return 0;
        }

        char rel[PATH_MAX];
        if (fread(rel,1,plen,af) != plen) {
            fprintf(stderr,"Unexpected EOF (path).\n");
            fclose(af);
            return 0;
        }
        rel[plen] = '\0';
        normalize_seps(rel);

        if (is_abs_path(rel)) {
            const char* p = rel;
            while (*p == '/' || *p == '\\') ++p;
            memmove(rel, p, strlen(p) + 1);
        }

        char out[PATH_MAX * 2];
        snprintf(out, sizeof(out), "%s%c%s", target_dir, PATH_SEP, rel);

        if (type == ENTRY_DIR) {
            mkdir_p_dir(out);
        } else if (type == ENTRY_FILE) {
            uint32_t size;
            if (!read_u32_le(af,&size)) {
                fprintf(stderr,"Unexpected EOF (file size).\n");
                fclose(af);
                return 0;
            }

            if (!mkdir_p_for_file(out)) {
                fprintf(stderr,"Failed parent dirs for: %s\n", out);
                fclose(af);
                return 0;
            }

            FILE* out_f = fopen(out,"wb");
            if (!out_f) {
                perror("fopen");
                fprintf(stderr,"Cannot create: %s\n", out);
                fclose(af);
                return 0;
            }

            char buf[8192];
            uint32_t left = size;
            while (left > 0) {
                size_t chunk = (left > sizeof(buf)) ? sizeof(buf) : left;
                if (fread(buf,1,chunk,af) != chunk) {
                    fprintf(stderr,"Unexpected EOF (payload).\n");
                    fclose(out_f);
                    fclose(af);
                    return 0;
                }
                if (fwrite(buf,1,chunk,out_f) != chunk) {
                    fprintf(stderr,"Write error: %s\n", out);
                    fclose(out_f);
                    fclose(af);
                    return 0;
                }
                left -= chunk;
            }
            fclose(out_f);
        } else {
            fprintf(stderr,"Unknown entry type %u\n", (unsigned)type);
            fclose(af);
            return 0;
        }
    }

    fclose(af);
    printf("Archive extracted to: %s\n", target_dir);
    return 1;
}

/* ===================== CLI ===================== */

int main(void) {
    setlocale(LC_ALL,"");

    printf("=== LAB #1 - ARCHIVER/EXTRACTOR (C, binary SARC2) ===\n");
    printf("Pack/unpack archive preserving folder structure\n");
    printf("Password is stored in archive header (no encryption)\n");
    printf("=====================================================\n");
    printf("1. Create archive\n");
    printf("2. Extract archive\n");
    printf("Choice: ");

    int ch = 0;
    if (scanf("%d",&ch) != 1) return 1;

    if (ch == 1) {
        char src[PATH_MAX];
        char dst[PATH_MAX];
        char password[MAX_PASSWORD_LEN];

        printf("Enter source dir: ");
        if (scanf("%s", src) != 1) return 1;

        printf("Enter archive name: ");
        if (scanf("%s", dst) != 1) return 1;

        printf("Enter password (no spaces, max %d chars): ", MAX_PASSWORD_LEN - 1);
        if (scanf("%255s", password) != 1) return 1;

        int ok = create_archive(src, dst, password);
        printf(ok ? "Archive created successfully.\n" : "Archive creation failed.\n");
    }
    else if (ch == 2) {
        char arc[PATH_MAX];
        char tgt[PATH_MAX];
        char password[MAX_PASSWORD_LEN];

        printf("Enter archive name: ");
        if (scanf("%s", arc) != 1) return 1;

        printf("Enter target dir: ");
        if (scanf("%s", tgt) != 1) return 1;

        printf("Enter password: ");
        if (scanf("%255s", password) != 1) return 1;

        int ok = extract_archive(arc, tgt, password);
        printf(ok ? "Extraction completed successfully.\n" : "Extraction failed.\n");
    }
    else {
        puts("Invalid choice");
    }

    return 0;
}
