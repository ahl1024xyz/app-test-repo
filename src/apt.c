#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <urlmon.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>

#ifndef stricmp
#define stricmp _stricmp
#endif

#define MAX_VALUE 4096

typedef struct {
    char package[128];
    char version[128];
    char architecture[64];
    char description[512];
    char filename[MAX_VALUE];
} AptPackage;

static void trim(char *text) {
    char *end;
    while (isspace((unsigned char)*text)) memmove(text, text + 1, strlen(text) + 1);
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = '\0';
}

static void slash(char *text) {
    char *p;
    for (p = text; *p; ++p) if (*p == '/') *p = '\\';
}

static int path_join(char *out, size_t size, const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 2;
    if (n > size) return 0;
    snprintf(out, size, "%s%s%s", a,
             (a[0] && a[strlen(a)-1] != '\\' && a[strlen(a)-1] != '/') ? "\\" : "", b);
    slash(out);
    return 1;
}

static int make_dirs(const char *path) {
    char temp[MAX_VALUE];
    char *p;
    if (strlen(path) >= sizeof(temp)) return 0;
    snprintf(temp, sizeof(temp), "%s", path);
    slash(temp);
    for (p = temp + 3; *p; ++p) {
        if (*p == '\\') {
            *p = '\0';
            if (temp[0] && _mkdir(temp) != 0) {
                struct _stat st;
                if (_stat(temp, &st) != 0 || !(st.st_mode & _S_IFDIR)) {
                    *p = '\\';
                    return 0;
                }
            }
            *p = '\\';
        }
    }
    if (_mkdir(temp) != 0) {
        struct _stat st;
        if (_stat(temp, &st) != 0 || !(st.st_mode & _S_IFDIR)) return 0;
    }
    return 1;
}

static int dir_exists(const char *path) {
    struct _stat st;
    return _stat(path, &st) == 0 && (st.st_mode & _S_IFDIR);
}

static const char *lists_dir(void);
static AptPackage *next_package(FILE *f);

static const char *repo_json_path(void) {
    static char path[MAX_VALUE];
    DWORD n = GetEnvironmentVariableA("APT_REPO_JSON", path, sizeof(path));
    if (n) return path;
    path_join(path, sizeof(path), lists_dir(), "repo.json");
    return path;
}

static const char *list_json_path(void) {
    static char path[MAX_VALUE];
    DWORD n = GetEnvironmentVariableA("APT_LIST_JSON", path, sizeof(path));
    if (n) return path;
    path_join(path, sizeof(path), lists_dir(), "list.json");
    return path;
}

static const char *installed_json_path(void) {
    static char path[MAX_VALUE];
    DWORD n = GetEnvironmentVariableA("APT_INSTALLED_JSON", path, sizeof(path));
    if (n) return path;
    path_join(path, sizeof(path), lists_dir(), "installed.json");
    return path;
}

static int file_exists(const char *path) {
    struct _stat st;
    return _stat(path, &st) == 0 && !(st.st_mode & _S_IFDIR);
}

static const char *lists_dir(void) {
    static char path[MAX_VALUE];
    DWORD n = GetEnvironmentVariableA("DPKG_ADMINDIR", path, sizeof(path));
    if (!n) snprintf(path, sizeof(path), "C:\\dpkg");
    slash(path);
    if (strlen(path) + 5 < sizeof(path)) strcat(path, "\\apt");
    make_dirs(path);
    return path;
}

static const char *sources_file(void) {
    static char path[MAX_VALUE];
    DWORD n = GetEnvironmentVariableA("APT_SOURCES", path, sizeof(path));
    if (n) return path;
    path_join(path, sizeof(path), lists_dir(), "sources.list");
    return path;
}

static int run_process(const char *executable, const char *arguments) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char command[MAX_VALUE];
    DWORD exit_code;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    snprintf(command, sizeof(command), "\"%s\" %s", executable, arguments);
    if (!CreateProcessA(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return exit_code == 0;
}

static int download_url(const char *url, const char *destination) {
    HRESULT hr = URLDownloadToFileA(NULL, url, destination, 0, NULL);
    return SUCCEEDED(hr) && file_exists(destination);
}

static int lowercase_suffix(const char *path, const char *suffix) {
    size_t n = strlen(path), m = strlen(suffix);
    if (n < m) return 0;
    for (size_t i = 0; i < m; ++i) {
        if (tolower((unsigned char)path[n-m+i]) != tolower((unsigned char)suffix[i])) return 0;
    }
    return 1;
}

static void write_ps_literal(FILE *f, const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    fputc('\'', f);
    while (*p) {
        if (*p == '\'') fputc('\'', f);
        fputc(*p++, f);
    }
    fputc('\'', f);
}

static int decompress_gzip(const char *source, const char *destination) {
    char script_path[MAX_VALUE], source_full[MAX_VALUE], destination_full[MAX_VALUE], arguments[MAX_VALUE];
    FILE *script;
    int ok;
    if (!_fullpath(source_full, source, sizeof(source_full)) ||
        !_fullpath(destination_full, destination, sizeof(destination_full))) return 0;
    slash(source_full);
    slash(destination_full);
    if (snprintf(script_path, sizeof(script_path), "%s.ps1", destination_full) >= (int)sizeof(script_path))
        return 0;
    script = fopen(script_path, "w");
    if (!script) return 0;
    fputs("$ErrorActionPreference='Stop';$src=[IO.File]::OpenRead(", script);
    write_ps_literal(script, source_full);
    fputs(");$dst=[IO.File]::Create(", script);
    write_ps_literal(script, destination_full);
    fputs(");try{$gz=[IO.Compression.GzipStream]::new($src,[IO.Compression.CompressionMode]::Decompress);try{$gz.CopyTo($dst)}finally{$gz.Dispose()}}finally{$dst.Dispose();$src.Dispose()}\n", script);
    if (fclose(script) != 0) {
        DeleteFileA(script_path);
        return 0;
    }
    snprintf(arguments, sizeof(arguments), "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"%s\"", script_path);
    ok = run_process("powershell.exe", arguments);
    DeleteFileA(script_path);
    return ok && file_exists(destination_full);
}

static int is_direct_packages_url(const char *url) {
    return strstr(url, "/Packages") != NULL;
}

static void derive_packages_urls(const char *source, char *packages, size_t packages_size,
                                 char *archive, size_t archive_size) {
    char base[MAX_VALUE];
    snprintf(base, sizeof(base), "%s", source);
    trim(base);
    if (is_direct_packages_url(base)) {
        snprintf(packages, packages_size, "%s", base);
        snprintf(archive, archive_size, "%s", base);
        return;
    }
    while (base[strlen(base)-1] == '/') base[strlen(base)-1] = '\0';
    snprintf(packages, packages_size, "%s/dists/stable/main/binary-amd64/Packages.gz", base);
    snprintf(archive, archive_size, "%s/dists/stable/main/binary-amd64/", base);
}

static int repository_url_base(const char *url, char *base, size_t size) {
    const char *dists = strstr(url, "/dists/");
    if (dists) {
        size_t n = (size_t)(dists - url);
        if (n + 1 >= size) return 0;
        memcpy(base, url, n);
        base[n] = '/';
        base[n + 1] = '\0';
        return 1;
    }
    snprintf(base, size, "%s", url);
    return 1;
}

static int update_repository(const char *source, int index) {
    char packages_url[MAX_VALUE], archive_prefix[MAX_VALUE], raw[MAX_VALUE], decompressed[MAX_VALUE];
    char cache_name[64];
    if (is_direct_packages_url(source)) {
        snprintf(packages_url, sizeof(packages_url), "%s", source);
        repository_url_base(source, archive_prefix, sizeof(archive_prefix));
    } else {
        char base[MAX_VALUE];
        snprintf(base, sizeof(base), "%s", source);
        trim(base);
        while (base[strlen(base)-1] == '/') base[strlen(base)-1] = '\0';
        snprintf(packages_url, sizeof(packages_url),
                 "%s/dists/stable/main/binary-amd64/Packages.gz", base);
        snprintf(archive_prefix, sizeof(archive_prefix), "%s/", base);
    }
    make_dirs(lists_dir());
    snprintf(cache_name, sizeof(cache_name), "Packages.%d", index);
    path_join(raw, sizeof(raw), lists_dir(), cache_name);
    snprintf(decompressed, sizeof(decompressed), "%s.pkg", raw);
    printf("Get: %s\n", packages_url);
    if (!download_url(packages_url, raw)) {
        fprintf(stderr, "error: could not download %s\n", packages_url);
        return 0;
    }
    if (lowercase_suffix(packages_url, ".gz")) {
        if (!decompress_gzip(raw, decompressed)) {
            fprintf(stderr, "error: could not decompress package index\n");
            return 0;
        }
    } else {
        if (!CopyFileA(raw, decompressed, FALSE)) return 0;
    }
    return 1;
}

static int update_all(void) {
    int count = 0;
    FILE *repos = fopen(repo_json_path(), "rb");
    if (repos) {
        char *text;
        long length;
        fseek(repos, 0, SEEK_END);
        length = ftell(repos);
        rewind(repos);
        text = (char *)calloc((size_t)length + 1, 1);
        if (!text) {
            fclose(repos);
            return 0;
        }
        fread(text, 1, (size_t)length, repos);
        fclose(repos);
        {
            char *cursor = text;
            while ((cursor = strstr(cursor, "\"url\"")) != NULL) {
                char *colon = strchr(cursor, ':');
                char *quote;
                char url[MAX_VALUE];
                char *end;
                char *object_start = cursor;
                char *enabled;
                if (!colon) break;
                quote = strchr(colon + 1, '"');
                if (!quote) break;
                end = strchr(quote + 1, '"');
                if (!end) break;
                size_t n = (size_t)(end - quote - 1);
                if (n >= sizeof(url)) break;
                memcpy(url, quote + 1, n);
                url[n] = '\0';
                enabled = strstr(object_start - 256 < text ? text : object_start - 256, "\"enabled\"");
                cursor = end + 1;
                if (enabled && enabled < cursor) {
                    char *value = strchr(enabled + 9, ':');
                    if (value && strstr(value, "false") && (strstr(value, "false") < cursor)) continue;
                }
                if (update_repository(url, count)) count++;
            }
        }
        free(text);
    } else {
        FILE *f = fopen(sources_file(), "r");
        char line[1024];
        if (!f) {
            fprintf(stderr, "error: no repository configuration: %s\n", repo_json_path());
            fprintf(stderr, "create repo.json or add URLs to %s\n", sources_file());
            return 0;
        }
        while (fgets(line, sizeof(line), f)) {
            char *comment;
            trim(line);
            comment = strchr(line, '#');
            if (comment) *comment = '\0';
            trim(line);
            if (!line[0]) continue;
            if (update_repository(line, count)) count++;
        }
        fclose(f);
    }
    if (!count) {
        FILE *f = fopen(sources_file(), "r");
        char line[1024];
        if (f) {
            while (fgets(line, sizeof(line), f)) {
                char *comment;
                trim(line);
                comment = strchr(line, '#');
                if (comment) *comment = '\0';
                trim(line);
                if (!line[0]) continue;
                if (update_repository(line, count)) count++;
            }
            fclose(f);
        }
    }
    if (count) {
        WIN32_FIND_DATAA fd;
        char pattern[MAX_VALUE], path[MAX_VALUE];
        FILE *out = fopen(list_json_path(), "w");
        HANDLE h;
        int first = 1;
        if (!out) return 0;
        fprintf(out, "[\n");
        path_join(pattern, sizeof(pattern), lists_dir(), "*.pkg");
        h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                FILE *in;
                AptPackage *pkg;
                path_join(path, sizeof(path), lists_dir(), fd.cFileName);
                in = fopen(path, "r");
                if (!in) continue;
                while ((pkg = next_package(in)) != NULL) {
                    if (!first) fprintf(out, ",\n");
                    fprintf(out,
                            "  {\"package\":\"%s\",\"version\":\"%s\",\"architecture\":\"%s\",\"description\":\"%s\",\"filename\":\"%s\"}",
                            pkg->package, pkg->version, pkg->architecture, pkg->description, pkg->filename);
                    first = 0;
                }
                fclose(in);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        fprintf(out, "\n]\n");
        fclose(out);
    }
    if (!count) fprintf(stderr, "error: no package indexes downloaded\n");
    return count > 0;
}

static AptPackage *next_package(FILE *f) {
    static AptPackage pkg;
    char line[2048];
    memset(&pkg, 0, sizeof(pkg));
    while (fgets(line, sizeof(line), f)) {
        char *colon;
        trim(line);
        if (!line[0]) break;
        colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        trim(line);
        trim(colon + 1);
        if (!stricmp(line, "Package")) snprintf(pkg.package, sizeof(pkg.package), "%s", colon + 1);
        else if (!stricmp(line, "Version")) snprintf(pkg.version, sizeof(pkg.version), "%s", colon + 1);
        else if (!stricmp(line, "Architecture")) snprintf(pkg.architecture, sizeof(pkg.architecture), "%s", colon + 1);
        else if (!stricmp(line, "Description")) snprintf(pkg.description, sizeof(pkg.description), "%s", colon + 1);
        else if (!stricmp(line, "Filename")) snprintf(pkg.filename, sizeof(pkg.filename), "%s", colon + 1);
    }

    return pkg.package[0] ? &pkg : NULL;
}

static char *json_field_value(char *object, const char *key, char *out, size_t size) {
    char needle[128];
    char *p, *quote, *end;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(object, needle);
    if (!p) return NULL;
    p = strchr(p + strlen(needle), ':');
    if (!p) return NULL;
    quote = strchr(p + 1, '"');
    if (!quote) return NULL;
    end = strchr(quote + 1, '"');
    if (!end) return NULL;
    if ((size_t)(end - quote - 1) >= size) return NULL;
    memcpy(out, quote + 1, (size_t)(end - quote - 1));
    out[end - quote - 1] = '\0';
    return out;
}

static void json_write_string(FILE *f, const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    fputc('"', f);
    while (*p) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
            fputc(*p, f);
        } else if (*p < 0x20) {
            fprintf(f, "\\u%04x", *p);
        } else {
            fputc(*p, f);
        }
        ++p;
    }
    fputc('"', f);
}

static char *json_object_end(char *object) {
    int in_string = 0;
    int escaped = 0;
    char *p;
    if (*object != '{') return NULL;
    for (p = object + 1; *p; ++p) {
        if (escaped) {
            escaped = 0;
        } else if (in_string && *p == '\\') {
            escaped = 1;
        } else if (*p == '"') {
            in_string = !in_string;
        } else if (!in_string && *p == '}') {
            return p;
        }
    }
    return NULL;
}

static int update_installed(const AptPackage *pkg, const char *remove_name) {
    const char *path = installed_json_path();
    char temp_path[MAX_VALUE];
    char *contents = NULL;
    FILE *in = fopen(path, "rb");
    FILE *out;
    long length = 0;
    int first = 1;
    int found = 0;

    snprintf(temp_path, sizeof(temp_path), "%s.tmp", path);
    if (in) {
        fseek(in, 0, SEEK_END);
        length = ftell(in);
        rewind(in);
        contents = (char *)calloc((size_t)length + 1, 1);
        if (!contents) {
            fclose(in);
            fprintf(stderr, "error: cannot allocate installed package index\n");
            return 0;
        }
        if (fread(contents, 1, (size_t)length, in) != (size_t)length && ferror(in)) {
            fclose(in);
            free(contents);
            fprintf(stderr, "error: cannot read %s\n", path);
            return 0;
        }
        fclose(in);
    }

    out = fopen(temp_path, "w");
    if (!out) {
        free(contents);
        fprintf(stderr, "error: cannot write %s\n", temp_path);
        return 0;
    }
    fputs("[\n", out);
    if (contents) {
        char *cursor = contents;
        while ((cursor = strchr(cursor, '{')) != NULL) {
            char *end = json_object_end(cursor);
            char *saved;
            char existing_name[128] = "";
            if (!end) break;
            saved = end + 1;
            *saved = '\0';
            json_field_value(cursor, "package", existing_name, sizeof(existing_name));
            *saved = '}';
            if (remove_name && !stricmp(existing_name, remove_name)) {
                found = 1;
            } else if (!remove_name && pkg && !stricmp(existing_name, pkg->package)) {
                found = 1;
                if (!first) fputs(",\n", out);
                fprintf(out, "  {\"package\":");
                json_write_string(out, pkg->package);
                fprintf(out, ",\"version\":");
                json_write_string(out, pkg->version);
                fprintf(out, ",\"architecture\":");
                json_write_string(out, pkg->architecture);
                fprintf(out, ",\"description\":");
                json_write_string(out, pkg->description);
                fprintf(out, ",\"filename\":");
                json_write_string(out, pkg->filename);
                fputc('}', out);
                first = 0;
            } else {
                if (!first) fputs(",\n", out);
                fprintf(out, "%.*s", (int)(end - cursor + 1), cursor);
                first = 0;
            }
            cursor = end + 1;
        }
    }
    if (!remove_name && pkg && !found) {
        if (!first) fputs(",\n", out);
        fprintf(out, "  {\"package\":");
        json_write_string(out, pkg->package);
        fprintf(out, ",\"version\":");
        json_write_string(out, pkg->version);
        fprintf(out, ",\"architecture\":");
        json_write_string(out, pkg->architecture);
        fprintf(out, ",\"description\":");
        json_write_string(out, pkg->description);
        fprintf(out, ",\"filename\":");
        json_write_string(out, pkg->filename);
        fputc('}', out);
    }
    fputs("\n]\n", out);
    if (fclose(out) != 0) {
        free(contents);
        fprintf(stderr, "error: failed writing %s\n", temp_path);
        return 0;
    }
    free(contents);
    if (!MoveFileExA(temp_path, path, MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "error: cannot replace %s\n", path);
        return 0;
    }
    return 1;
}

static int search(const char *pattern) {
    FILE *json = fopen(list_json_path(), "rb");
    if (json) {
        char *text;
        char *cursor;
        long length;
        int count = 0;
        fseek(json, 0, SEEK_END);
        length = ftell(json);
        rewind(json);
        text = (char *)calloc((size_t)length + 1, 1);
        if (!text) {
            fclose(json);
            return 0;
        }
        fread(text, 1, (size_t)length, json);
        fclose(json);
        cursor = text;
        while ((cursor = strstr(cursor, "{\"package\"")) != NULL) {
            char *object_end = strchr(cursor, '}');
            char pkg_name[128], version[128], architecture[64], description[512], filename[MAX_VALUE];
            if (!object_end) break;
            *object_end = '\0';
            memset(pkg_name, 0, sizeof(pkg_name));
            memset(version, 0, sizeof(version));
            memset(description, 0, sizeof(description));
            json_field_value(cursor, "package", pkg_name, sizeof(pkg_name));
            json_field_value(cursor, "version", version, sizeof(version));
            json_field_value(cursor, "architecture", architecture, sizeof(architecture));
            json_field_value(cursor, "description", description, sizeof(description));
            json_field_value(cursor, "filename", filename, sizeof(filename));
            if (pkg_name[0] && (!pattern || strstr(pkg_name, pattern) || strstr(description, pattern))) {
                printf("%s %s %s\n", pkg_name, version, description);
                count++;
            }
            *object_end = '}';
            cursor = object_end + 1;
        }
        free(text);
        if (count) return 1;
    }

    WIN32_FIND_DATAA fd;
    char search_path[MAX_VALUE];
    HANDLE h;
    int count = 0;
    path_join(search_path, sizeof(search_path), lists_dir(), "*.pkg");
    h = FindFirstFileA(search_path, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "package index not available; run apt update\n");
        return 0;
    }
    do {
        char path[MAX_VALUE];
        FILE *f;
        AptPackage *pkg;
        path_join(path, sizeof(path), lists_dir(), fd.cFileName);
        f = fopen(path, "r");
        if (!f) continue;
        while ((pkg = next_package(f)) != NULL) {
            if (!pattern || strstr(pkg->package, pattern) || strstr(pkg->description, pattern)) {
                printf("%s %s %s\n", pkg->package, pkg->version, pkg->description);
                count++;
            }
        }
        fclose(f);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return count > 0;
}

static AptPackage *find_package(const char *name) {
    static AptPackage found;
    FILE *json = fopen(list_json_path(), "rb");
    memset(&found, 0, sizeof(found));
    if (json) {
        char *text;
        char *cursor;
        long length;
        fseek(json, 0, SEEK_END);
        length = ftell(json);
        rewind(json);
        text = (char *)calloc((size_t)length + 1, 1);
        if (text) {
            fread(text, 1, (size_t)length, json);
            cursor = text;
            while ((cursor = strstr(cursor, "{\"package\"")) != NULL) {
                char *object_end = strchr(cursor, '}');
                if (!object_end) break;
                *object_end = '\0';
                json_field_value(cursor, "package", found.package, sizeof(found.package));
                if (!stricmp(found.package, name)) {
                    json_field_value(cursor, "version", found.version, sizeof(found.version));
                    json_field_value(cursor, "architecture", found.architecture, sizeof(found.architecture));
                    json_field_value(cursor, "description", found.description, sizeof(found.description));
                    json_field_value(cursor, "filename", found.filename, sizeof(found.filename));
                    *object_end = '}';
                    fclose(json);
                    free(text);
                    return &found;
                }
                *object_end = '}';
                cursor = object_end + 1;
            }
            free(text);
        }
        fclose(json);
    }
    WIN32_FIND_DATAA fd;
    char search_path[MAX_VALUE];
    HANDLE h;
    memset(&found, 0, sizeof(found));
    path_join(search_path, sizeof(search_path), lists_dir(), "*.pkg");
    h = FindFirstFileA(search_path, &fd);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    do {
        char path[MAX_VALUE];
        FILE *f;
        AptPackage *pkg;
        path_join(path, sizeof(path), lists_dir(), fd.cFileName);
        f = fopen(path, "r");
        if (!f) continue;
        while ((pkg = next_package(f)) != NULL) {
            if (!stricmp(pkg->package, name)) {
                found = *pkg;
                fclose(f);
                FindClose(h);
                return &found;
            }
        }
        fclose(f);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return NULL;
}

static int resolve_repository_base(const char *filename, char *url, size_t size) {
    FILE *repos = fopen(repo_json_path(), "rb");
    if (repos) {
        char *text;
        long length;
        fseek(repos, 0, SEEK_END);
        length = ftell(repos);
        rewind(repos);
        text = (char *)calloc((size_t)length + 1, 1);
        if (text) {
            char *cursor;
            fread(text, 1, (size_t)length, repos);
            cursor = text;
            while ((cursor = strstr(cursor, "\"url\"")) != NULL) {
                char *colon = strchr(cursor, ':');
                char *quote, *end;
                char base[MAX_VALUE];
                if (!colon) break;
                quote = strchr(colon + 1, '"');
                if (!quote) break;
                end = strchr(quote + 1, '"');
                if (!end) break;
                size_t n = (size_t)(end - quote - 1);
                if (n >= sizeof(base)) break;
                memcpy(base, quote + 1, n);
                base[n] = '\0';
                if (strstr(base, "/dists/")) {
                    char *dists = strstr(base, "/dists/");
                    *dists = '\0';
                    if (strlen(base) + strlen(filename) + 2 < size) {
                        snprintf(url, size, "%s/%s", base, filename);
                        free(text);
                        fclose(repos);
                        return 1;
                    }
                } else {
                    if (strlen(base) + strlen(filename) + 2 < size) {
                        snprintf(url, size, "%s/%s", base, filename);
                        free(text);
                        fclose(repos);
                        return 1;
                    }
                }
                cursor = end + 1;
            }
            free(text);
        }
        fclose(repos);
    }
    FILE *f = fopen(sources_file(), "r");
    char line[1024];
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        char *comment;
        trim(line);
        comment = strchr(line, '#');
        if (comment) *comment = '\0';
        trim(line);
        if (!line[0]) continue;
        if (strstr(line, "/Packages")) {
            const char *dists = strstr(line, "/dists/");
            if (dists) {
                size_t n = (size_t)(dists - line);
                if (n + strlen(filename) + 2 >= size) continue;
                memcpy(url, line, n);
                url[n] = '/';
                url[n + 1] = '\0';
                strcat(url, filename);
                fclose(f);
                return 1;
            }
        } else {
            size_t n = strlen(line);
            while (n && line[n-1] == '/') line[--n] = '\0';
            if (n + strlen(filename) + 2 >= size) continue;
            snprintf(url, size, "%s/%s", line, filename);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int apt_install(const char *name) {
    AptPackage *pkg = find_package(name);
    char url[MAX_VALUE], deb[MAX_VALUE], args[MAX_VALUE];
    char dpkg_path[MAX_VALUE];
    DWORD exe_name = GetModuleFileNameA(NULL, dpkg_path, sizeof(dpkg_path));
    char *slash_pos;
    if (!pkg) {
        fprintf(stderr, "package not found: %s\n", name);
        return 0;
    }
    if (!resolve_repository_base(pkg->filename, url, sizeof(url))) {
        fprintf(stderr, "could not resolve package URL: %s\n", pkg->filename);
        return 0;
    }
    snprintf(deb, sizeof(deb), "%s\\%s.deb", lists_dir(), name);
    printf("Download: %s\n", url);
    if (!download_url(url, deb)) {
        fprintf(stderr, "error: package download failed\n");
        return 0;
    }
    if (!exe_name) return 0;
    slash_pos = strrchr(dpkg_path, '\\');
    if (slash_pos) *slash_pos = '\0';
    path_join(dpkg_path, sizeof(dpkg_path), dpkg_path, "dpkg.exe");
    snprintf(args, sizeof(args), "-i \"%s\"", deb);
    if (!run_process(dpkg_path, args)) {
        fprintf(stderr, "error: dpkg installation failed\n");
        return 0;
    }
    return update_installed(pkg, NULL);
}

static int apt_remove(const char *name) {
    char dpkg_path[MAX_VALUE], args[MAX_VALUE];
    char *slash_pos;
    if (!GetModuleFileNameA(NULL, dpkg_path, sizeof(dpkg_path))) return 0;
    slash_pos = strrchr(dpkg_path, '\\');
    if (slash_pos) *slash_pos = '\0';
    path_join(dpkg_path, sizeof(dpkg_path), dpkg_path, "dpkg.exe");
    snprintf(args, sizeof(args), "-r %s", name);
    if (!run_process(dpkg_path, args)) return 0;
    return update_installed(NULL, name);
}

static int apt_repo_add(const char *name, const char *url) {
    const char *path = repo_json_path();
    char temp_path[MAX_VALUE];
    char *contents = NULL;
    char *last;
    FILE *in = fopen(path, "rb");
    FILE *out;
    long length = 0;
    int has_entries = 0;

    if (!name[0] || !url[0] || strchr(name, '\r') || strchr(name, '\n') ||
        strchr(url, '\r') || strchr(url, '\n')) {
        fprintf(stderr, "error: repository name and URL must be non-empty single-line values\n");
        return 0;
    }
    if (in) {
        fseek(in, 0, SEEK_END);
        length = ftell(in);
        rewind(in);
        contents = (char *)calloc((size_t)length + 1, 1);
        if (!contents) {
            fclose(in);
            fprintf(stderr, "error: cannot allocate repository configuration\n");
            return 0;
        }
        if (fread(contents, 1, (size_t)length, in) != (size_t)length && ferror(in)) {
            fclose(in);
            free(contents);
            fprintf(stderr, "error: cannot read %s\n", path);
            return 0;
        }
        fclose(in);
    } else {
        contents = (char *)calloc(3, 1);
        if (!contents) return 0;
        strcpy(contents, "[]");
        length = 2;
    }

    while (length > 0 && isspace((unsigned char)contents[length - 1])) contents[--length] = '\0';
    if (length < 2 || contents[0] != '[' || contents[length - 1] != ']') {
        fprintf(stderr, "error: %s must contain a JSON array\n", path);
        free(contents);
        return 0;
    }
    last = contents + length - 1;
    for (char *cursor = contents; (cursor = strchr(cursor, '{')) != NULL && cursor < last;) {
        char *end = json_object_end(cursor);
        char existing_name[128] = "";
        if (!end || end >= last) {
            fprintf(stderr, "error: malformed repository JSON object\n");
            free(contents);
            return 0;
        }
        *end = '\0';
        json_field_value(cursor, "name", existing_name, sizeof(existing_name));
        *end = '}';
        if (existing_name[0] && !stricmp(existing_name, name)) {
            fprintf(stderr, "error: repository already exists: %s\n", name);
            free(contents);
            return 0;
        }
        cursor = end + 1;
        has_entries = 1;
    }

    snprintf(temp_path, sizeof(temp_path), "%s.tmp", path);
    out = fopen(temp_path, "w");
    if (!out) {
        free(contents);
        fprintf(stderr, "error: cannot write %s\n", temp_path);
        return 0;
    }
    last = contents + length - 1;
    *last = '\0';
    fputs(contents, out);
    if (has_entries) fputs(",\n", out);
    fputs("  {\"name\":", out);
    json_write_string(out, name);
    fputs(",\"url\":", out);
    json_write_string(out, url);
    fputs(",\"enabled\":true}\n]\n", out);
    if (fclose(out) != 0) {
        free(contents);
        fprintf(stderr, "error: failed writing %s\n", temp_path);
        return 0;
    }
    free(contents);
    if (!MoveFileExA(temp_path, path, MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "error: cannot replace %s\n", path);
        return 0;
    }
    printf("Added repository %s\n", name);
    return 1;
}

static int list_installed(const char *pattern) {
    FILE *f = fopen(installed_json_path(), "rb");
    char *contents;
    long length;
    char *cursor;
    int count = 0;
    if (!f) {
        fprintf(stderr, "installed package list not found: %s\n", installed_json_path());
        return 0;
    }
    fseek(f, 0, SEEK_END);
    length = ftell(f);
    rewind(f);
    contents = (char *)calloc((size_t)length + 1, 1);
    if (!contents) {
        fclose(f);
        fprintf(stderr, "error: cannot allocate installed package list\n");
        return 0;
    }
    fread(contents, 1, (size_t)length, f);
    fclose(f);
    cursor = contents;
    while ((cursor = strchr(cursor, '{')) != NULL) {
        char *end = json_object_end(cursor);
        char name[128] = "", version[128] = "", description[512] = "";
        if (!end) break;
        *end = '\0';
        json_field_value(cursor, "package", name, sizeof(name));
        json_field_value(cursor, "version", version, sizeof(version));
        json_field_value(cursor, "description", description, sizeof(description));
        *end = '}';
        if (name[0] && (!pattern || strstr(name, pattern))) {
            printf("%s %s %s\n", name, version, description);
            count++;
        }
        cursor = end + 1;
    }
    free(contents);
    return count > 0 || !pattern;
}

static int same_path(const char *left, const char *right) {
    char full_left[MAX_VALUE], full_right[MAX_VALUE];
    if (!_fullpath(full_left, left, sizeof(full_left)) ||
        !_fullpath(full_right, right, sizeof(full_right))) return 0;
    slash(full_left);
    slash(full_right);
    return !_stricmp(full_left, full_right);
}

static int clean_cache_pattern(const char *pattern, unsigned long long *removed_bytes,
                               unsigned int *removed_files) {
    char search_path[MAX_VALUE], file_path[MAX_VALUE];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int ok = 1;
    path_join(search_path, sizeof(search_path), lists_dir(), pattern);
    h = FindFirstFileA(search_path, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!path_join(file_path, sizeof(file_path), lists_dir(), fd.cFileName)) {
            fprintf(stderr, "error: cache path is too long\n");
            ok = 0;
            continue;
        }
        if (!DeleteFileA(file_path)) {
            fprintf(stderr, "error: cannot delete %s (Windows error %lu)\n",
                    file_path, GetLastError());
            ok = 0;
            continue;
        }
        *removed_bytes += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        (*removed_files)++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return ok;
}

static int apt_clean(void) {
    unsigned long long removed_bytes = 0;
    unsigned int removed_files = 0;
    int ok = 1;
    const char *package_index = list_json_path();
    if (same_path(package_index, repo_json_path()) ||
        same_path(package_index, installed_json_path()) ||
        same_path(package_index, sources_file())) {
        fprintf(stderr, "error: APT_LIST_JSON points to a configuration file; refusing to remove it\n");
        return 0;
    }
    ok &= clean_cache_pattern("*.deb", &removed_bytes, &removed_files);
    ok &= clean_cache_pattern("Packages.*", &removed_bytes, &removed_files);
    ok &= clean_cache_pattern("*.pkg", &removed_bytes, &removed_files);
    if (file_exists(package_index)) {
        WIN32_FILE_ATTRIBUTE_DATA attributes;
        if (!GetFileAttributesExA(package_index, GetFileExInfoStandard, &attributes)) {
            fprintf(stderr, "error: cannot read cache file information for %s\n", package_index);
            ok = 0;
        } else if (!DeleteFileA(package_index)) {
            fprintf(stderr, "error: cannot delete %s (Windows error %lu)\n",
                    package_index, GetLastError());
            ok = 0;
        } else {
            removed_bytes += ((unsigned long long)attributes.nFileSizeHigh << 32) |
                             attributes.nFileSizeLow;
            removed_files++;
        }
    }
    if (ok) {
        printf("Removed %u cached files (%.2f MiB). Installed packages and repository settings were kept.\n",
               removed_files, (double)removed_bytes / (1024.0 * 1024.0));
    }
    return ok;
}

static void print_help(void) {
    printf("Usage:\n");
    printf("  apt update\n");
    printf("  apt clean\n");
    printf("  apt search <pattern>\n");
    printf("  apt install <package>\n");
    printf("  apt remove <package>\n");
    printf("  apt list [pattern]\n");
    printf("  apt list --installed [pattern]\n");
    printf("  apt repo add <name> <url>\n");
    printf("\nSources file: %s\n", sources_file());
}

int main(int argc, char **argv) {
    make_dirs(lists_dir());
    if (argc < 2) {
        print_help();
        return 1;
    }
    if (!stricmp(argv[1], "update")) return update_all() ? 0 : 1;
    if (!stricmp(argv[1], "clean")) return apt_clean() ? 0 : 1;
    if (!stricmp(argv[1], "search")) return search(argc > 2 ? argv[2] : NULL) ? 0 : 1;
    if (!stricmp(argv[1], "install")) {
        if (argc < 3) return fprintf(stderr, "error: package name required\n"), 1;
        return apt_install(argv[2]) ? 0 : 1;
    }
    if (!stricmp(argv[1], "remove") || !stricmp(argv[1], "uninstall")) {
        if (argc < 3) return fprintf(stderr, "error: package name required\n"), 1;
        return apt_remove(argv[2]) ? 0 : 1;
    }
    if (!stricmp(argv[1], "repo")) {
        if (argc == 5 && !stricmp(argv[2], "add"))
            return apt_repo_add(argv[3], argv[4]) ? 0 : 1;
        fprintf(stderr, "usage: apt repo add <name> <url>\n");
        return 1;
    }
    if (!stricmp(argv[1], "list")) {
        if (argc > 2 && !stricmp(argv[2], "--installed"))
            return list_installed(argc > 3 ? argv[3] : NULL) ? 0 : 1;
        return search(argc > 2 ? argv[2] : NULL) ? 0 : 1;
    }
    print_help();
    return 1;
}
