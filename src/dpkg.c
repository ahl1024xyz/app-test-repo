#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>

#ifndef stricmp
#define stricmp _stricmp
#endif

#define ADMIN_DIR_NAME "var\\lib\\dpkg"
#define BUFFER_SIZE 65536

typedef struct {
    char package[128];
    char version[128];
    char architecture[64];
    char description[256];
} PackageInfo;

static char g_admin_dir[MAX_PATH];
static char g_status_file[MAX_PATH];

static int dir_exists(const char *path);
static int remove_status(const char *name);

static void trim(char *text) {
    char *end;
    while (isspace((unsigned char)*text)) memmove(text, text + 1, strlen(text) + 1);
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = '\0';
}

static void set_separator(char *path) {
    char *p;
    for (p = path; *p; ++p) if (*p == '/') *p = '\\';
}

static int path_join(char *out, size_t size, const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la + lb + 2 > size) return 0;
    snprintf(out, size, "%s%s%s", a, (la && a[la - 1] != '\\' && a[la - 1] != '/') ? "\\" : "", b);
    set_separator(out);
    return 1;
}

static int make_dirs(const char *path) {
    char temp[MAX_PATH];
    char *p;
    size_t n = strlen(path);
    if (n >= sizeof(temp)) return 0;
    memcpy(temp, path, n + 1);
    set_separator(temp);
    for (p = temp + 3; *p; ++p) {
        if (*p == '\\') {
            *p = '\0';
            if (strlen(temp) && _mkdir(temp) != 0) {
                if (!dir_exists(temp)) return 0;
            }
            *p = '\\';
        }
    }
    if (_mkdir(temp) != 0) {
        if (!dir_exists(temp)) return 0;
    }
    return 1;
}

static int file_exists(const char *path) {
    struct _stat st;
    return _stat(path, &st) == 0 && !(st.st_mode & _S_IFDIR);
}

static int dir_exists(const char *path) {
    struct _stat st;
    return _stat(path, &st) == 0 && (st.st_mode & _S_IFDIR);
}

static int copy_file(const char *source, const char *dest) {
    char dest_dir[MAX_PATH];
    char *slash;
    FILE *in = fopen(source, "rb");
    FILE *out;
    char buffer[BUFFER_SIZE];
    size_t count;

    if (!in) return 0;
    snprintf(dest_dir, sizeof(dest_dir), "%s", dest);
    slash = strrchr(dest_dir, '\\');
    if (slash) {
        *slash = '\0';
        if (!make_dirs(dest_dir)) {
            fclose(in);
            return 0;
        }
    }
    out = fopen(dest, "wb");
    if (!out) {
        fclose(in);
        return 0;
    }
    while ((count = fread(buffer, 1, sizeof(buffer), in)) != 0)
        fwrite(buffer, 1, count, out);
    fclose(in);
    fclose(out);
    return 1;
}

static int copy_tree(const char *source, const char *dest) {
    char search[MAX_PATH], source_path[MAX_PATH], dest_path[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    if (!make_dirs(dest)) return 0;
    if (!path_join(search, sizeof(search), source, "*")) return 0;
    h = FindFirstFileA(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (!path_join(source_path, sizeof(source_path), source, fd.cFileName)) goto fail;
        if (!path_join(dest_path, sizeof(dest_path), dest, fd.cFileName)) goto fail;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_tree(source_path, dest_path)) goto fail;
        } else if (!copy_file(source_path, dest_path)) {
            goto fail;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 1;
fail:
    FindClose(h);
    return 0;
}

static int remove_file(const char *path) {
    return DeleteFileA(path) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

static int remove_tree(const char *path) {
    char search[MAX_PATH], child[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    if (!path_join(search, sizeof(search), path, "*")) return 0;
    h = FindFirstFileA(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (!path_join(child, sizeof(child), path, fd.cFileName)) {
            FindClose(h);
            return 0;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!remove_tree(child)) {
                FindClose(h);
                return 0;
            }
        } else {
            remove_file(child);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    RemoveDirectoryA(path);
    return 1;
}

static int parse_control(const char *path, PackageInfo *info) {
    FILE *f = fopen(path, "r");
    char line[1024];
    if (!f) return 0;
    memset(info, 0, sizeof(*info));
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        char *value;
        if (!colon) continue;
        *colon = '\0';
        value = colon + 1;
        trim(line);
        trim(value);
        if (!stricmp(line, "Package")) snprintf(info->package, sizeof(info->package), "%s", value);
        else if (!stricmp(line, "Version")) snprintf(info->version, sizeof(info->version), "%s", value);
        else if (!stricmp(line, "Architecture")) snprintf(info->architecture, sizeof(info->architecture), "%s", value);
        else if (!stricmp(line, "Description")) snprintf(info->description, sizeof(info->description), "%s", value);
    }
    fclose(f);
    return info->package[0] != '\0';
}

static int get_field(const char *control, const char *key, char *out, size_t size) {
    FILE *f = fopen(control, "r");
    char line[1024];
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        trim(line);
        if (!stricmp(line, key)) {
            snprintf(out, size, "%s", colon + 1);
            trim(out);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int run_process(const char *executable, const char *arguments) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char command[MAX_PATH * 2];
    DWORD result;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    snprintf(command, sizeof(command), "\"%s\" %s", executable, arguments);
    if (!CreateProcessA(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &result);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return result == 0;
}

static int run_script(const char *script, const char *argument, const char *root) {
    char path[MAX_PATH], args[1024];
    char lower[MAX_PATH];
    const char *ext;
    char *p;
    if (!file_exists(script)) return 1;
    snprintf(path, sizeof(path), "%s", script);
    set_separator(path);
    snprintf(lower, sizeof(lower), "%s", path);
    for (p = lower; *p; ++p) *p = (char)tolower((unsigned char)*p);
    ext = strrchr(lower, '.');
    if (ext && (!strcmp(ext, ".bat") || !strcmp(ext, ".cmd"))) {
        snprintf(args, sizeof(args), "/d /c \"\"%s\" %s\"", path, argument);
        return run_process("cmd.exe", args);
    }
    snprintf(args, sizeof(args), "%s", argument);
    return run_process(path, args);
}

static int ensure_admin() {
    char package_dir[MAX_PATH], info_dir[MAX_PATH];
    char root[MAX_PATH];
    if (!make_dirs(g_admin_dir)) return 0;
    path_join(package_dir, sizeof(package_dir), g_admin_dir, "info");
    path_join(info_dir, sizeof(info_dir), g_admin_dir, "updates");
    make_dirs(package_dir);
    make_dirs(info_dir);
    if (GetEnvironmentVariableA("DPKG_ROOT", root, sizeof(root))) {
        make_dirs(root);
    }
    return 1;
}

static void init_paths(void) {
    char root[MAX_PATH];
    DWORD n;
    n = GetEnvironmentVariableA("DPKG_ADMINDIR", g_admin_dir, sizeof(g_admin_dir));
    if (!n) {
        n = GetEnvironmentVariableA("DPKG_ROOT", root, sizeof(root));
        if (n) {
            path_join(g_admin_dir, sizeof(g_admin_dir), root, ADMIN_DIR_NAME);
        } else {
            snprintf(g_admin_dir, sizeof(g_admin_dir), "C:\\dpkg");
        }
    }
    set_separator(g_admin_dir);
    path_join(g_status_file, sizeof(g_status_file), g_admin_dir, "status");
    ensure_admin();
}

static const char *install_root(void) {
    static char root[MAX_PATH];
    DWORD n = GetEnvironmentVariableA("DPKG_ROOT", root, sizeof(root));
    if (!n) snprintf(root, sizeof(root), "C:\\dpkg-root");
    set_separator(root);
    return root;
}

static int update_status(const PackageInfo *info) {
    FILE *f = fopen(g_status_file, "a");
    if (!f) return 0;
    fprintf(f, "\nPackage: %s\nStatus: install ok installed\nArchitecture: %s\nVersion: %s\nDescription: %s\n",
            info->package, info->architecture, info->version, info->description);
    fclose(f);
    return 1;
}

static int get_status_package(const char *name, PackageInfo *info) {
    FILE *f = fopen(g_status_file, "r");
    char block[16384] = "";
    char line[1024];
    PackageInfo found;
    int package_match = 0;
    if (!f) return 0;
    memset(&found, 0, sizeof(found));
    while (fgets(line, sizeof(line), f)) {
        char *colon;
        if (line[0] == '\n' || line[0] == '\r') {
            if (package_match) break;
            memset(&found, 0, sizeof(found));
            package_match = 0;
            continue;
        }
        colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        trim(line);
        trim(colon + 1);
        if (!stricmp(line, "Package")) {
            snprintf(found.package, sizeof(found.package), "%s", colon + 1);
            package_match = !stricmp(found.package, name);
        } else if (!stricmp(line, "Version")) snprintf(found.version, sizeof(found.version), "%s", colon + 1);
        else if (!stricmp(line, "Architecture")) snprintf(found.architecture, sizeof(found.architecture), "%s", colon + 1);
        else if (!stricmp(line, "Description")) snprintf(found.description, sizeof(found.description), "%s", colon + 1);
    }
    fclose(f);
    if (package_match) {
        *info = found;
        return 1;
    }
    return 0;
}

static int write_manifest_recursive_helper(FILE *out, const char *base, const char *relative);

static int write_manifest(const char *package, const char *data_dir) {
    char manifest[MAX_PATH];
    FILE *out;
    path_join(manifest, sizeof(manifest), g_admin_dir, "info");
    make_dirs(manifest);
    snprintf(manifest + strlen(manifest), sizeof(manifest) - strlen(manifest), "\\%s.list", package);
    out = fopen(manifest, "w");
    if (!out) return 0;
    write_manifest_recursive_helper(out, data_dir, "");
    fclose(out);
    return 1;
}

static int write_manifest_recursive_helper(FILE *out, const char *base, const char *relative) {
    char search[MAX_PATH], source[MAX_PATH], child_relative[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char full[MAX_PATH];
    path_join(full, sizeof(full), base, relative);
    path_join(search, sizeof(search), full, "*");
    h = FindFirstFileA(search, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            path_join(source, sizeof(source), full, fd.cFileName);
            snprintf(child_relative, sizeof(child_relative), "%s%s%s",
                     relative[0] ? relative : "", relative[0] ? "\\" : "", fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                write_manifest_recursive_helper(out, base, child_relative);
            else
                fprintf(out, "/%s\n", child_relative);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return 1;
}

static int copy_script(const char *source, const char *package, const char *name) {
    char info_dir[MAX_PATH], dest[MAX_PATH];
    if (!file_exists(source)) return 1;
    path_join(info_dir, sizeof(info_dir), g_admin_dir, "info");
    make_dirs(info_dir);
    path_join(dest, sizeof(dest), info_dir, package);
    snprintf(dest + strlen(dest), sizeof(dest) - strlen(dest), ".%s", name);
    set_separator(dest);
    return copy_file(source, dest);
}

static int install_directory(const char *package_dir) {
    char control[MAX_PATH], dir_source[MAX_PATH], debian_source[MAX_PATH];
    char postinst[MAX_PATH], postrm[MAX_PATH];
    char root[MAX_PATH];
    PackageInfo info;
    path_join(control, sizeof(control), package_dir, "DEBIAN\\control");
    path_join(dir_source, sizeof(dir_source), package_dir, "dir");
    path_join(debian_source, sizeof(debian_source), package_dir, "DEBIAN");
    if (!parse_control(control, &info)) {
        fprintf(stderr, "error: invalid package directory: missing Package in DEBIAN/control\n");
        return 0;
    }
    snprintf(root, sizeof(root), "%s", install_root());
    if (!copy_tree(dir_source, root)) {
        fprintf(stderr, "error: could not copy package files\n");
        return 0;
    }
    path_join(postinst, sizeof(postinst), debian_source, "postinst");
    path_join(postrm, sizeof(postrm), debian_source, "postrm");
    copy_script(postinst, info.package, "postinst");
    copy_script(postrm, info.package, "postrm");
    if (!write_manifest(info.package, dir_source)) return 0;
    remove_status(info.package);
    if (!update_status(&info)) return 0;
    if (!run_script(postinst, "configure", root)) {
        fprintf(stderr, "error: postinst failed\n");
        return 0;
    }
    printf("Installed %s %s\n", info.package, info.version);
    return 1;
}

static char *field_value(char *value) {
    trim(value);
    return value;
}

static int extract_ar_member(FILE *archive, const char *temp_dir, const char *wanted_prefix, char *out, size_t out_size) {
    unsigned char header[61];
    char name[17], size_text[13];
    unsigned long long size;
    while (fread(header, 1, 60, archive) == 60) {
        header[60] = '\0';
        if (memcmp(header, "!<arch>\n", 8) == 0) continue;
        memcpy(name, header + 0, 16); name[16] = '\0';
        memcpy(size_text, header + 48, 10); size_text[10] = '\0';
        trim(name); trim(size_text);
        if (name[0] && name[strlen(name) - 1] == '/') name[strlen(name) - 1] = '\0';
        size = strtoull(size_text, NULL, 10);
        if (wanted_prefix && strncmp(name, wanted_prefix, strlen(wanted_prefix)) != 0) {
            if (fseek(archive, (long)(size + (size & 1)), SEEK_CUR) != 0) break;
            continue;
        }
        if (!wanted_prefix || name[0]) {
            char dest[MAX_PATH];
            FILE *out_file;
            unsigned char buffer[BUFFER_SIZE];
            unsigned long long remaining = size;
            path_join(dest, sizeof(dest), temp_dir, name);
            make_dirs(temp_dir);
            out_file = fopen(dest, "wb");
            if (!out_file) return 0;
            while (remaining) {
                size_t chunk = remaining > sizeof(buffer) ? sizeof(buffer) : (size_t)remaining;
                if (fread(buffer, 1, chunk, archive) != chunk) {
                    fclose(out_file);
                    return 0;
                }
                fwrite(buffer, 1, chunk, out_file);
                remaining -= chunk;
            }
            fclose(out_file);
            if (size & 1) fseek(archive, 1, SEEK_CUR);
            if (out) snprintf(out, out_size, "%s", dest);
            return 1;
        }
    }
    return 0;
}

static int create_temp_dir(char *out, size_t size) {
    char temp[MAX_PATH];
    DWORD n = GetTempPathA(sizeof(temp), temp);
    if (!n) snprintf(temp, sizeof(temp), "C:\\Windows\\Temp");
    set_separator(temp);
    snprintf(out, size, "%sdpkg-%lu-%lu", temp, GetTickCount(), GetCurrentProcessId());
    set_separator(out);
    return make_dirs(out);
}

static int extract_deb(const char *package_file) {
    char temp[MAX_PATH], control_archive[MAX_PATH], data_archive[MAX_PATH], control_dir[MAX_PATH], data_dir[MAX_PATH];
    char control[MAX_PATH], tar_args[MAX_PATH * 2];
    char postinst[MAX_PATH], postrm[MAX_PATH];
    char root[MAX_PATH];
    PackageInfo info;
    FILE *archive;
    char ar_magic[8];
    char member[MAX_PATH];

    if (!create_temp_dir(temp, sizeof(temp))) return 0;
    path_join(control_dir, sizeof(control_dir), temp, "control");
    path_join(data_dir, sizeof(data_dir), temp, "data");
    make_dirs(control_dir);
    make_dirs(data_dir);

    archive = fopen(package_file, "rb");
    if (!archive) {
        fprintf(stderr, "error: package not found: %s\n", package_file);
        return 0;
    }
    if (fread(ar_magic, 1, 8, archive) != 8 || memcmp(ar_magic, "!<arch>\n", 8)) {
        fclose(archive);
        fprintf(stderr, "error: not a valid .deb/ar package\n");
        return 0;
    }
    rewind(archive);
    fseek(archive, 8, SEEK_SET);
    if (!extract_ar_member(archive, temp, "control.tar.", control_archive, sizeof(control_archive))) {
        rewind(archive);
        fseek(archive, 8, SEEK_SET);
        if (!extract_ar_member(archive, temp, "control.tar", control_archive, sizeof(control_archive))) {
            fclose(archive);
            fprintf(stderr, "error: control.tar archive not found\n");
            return 0;
        }
    }
    rewind(archive);
    fseek(archive, 8, SEEK_SET);
    if (!extract_ar_member(archive, temp, "data.tar.", data_archive, sizeof(data_archive))) {
        rewind(archive);
        fseek(archive, 8, SEEK_SET);
        if (!extract_ar_member(archive, temp, "data.tar", data_archive, sizeof(data_archive))) {
            fclose(archive);
            fprintf(stderr, "error: data.tar archive not found\n");
            return 0;
        }
    }
    fclose(archive);

    snprintf(tar_args, sizeof(tar_args), "-xf \"%s\" -C \"%s\"", control_archive, control_dir);
    if (!run_process("tar.exe", tar_args)) {
        fprintf(stderr, "error: could not extract control archive\n");
        return 0;
    }
    snprintf(tar_args, sizeof(tar_args), "-xf \"%s\" -C \"%s\"", data_archive, data_dir);
    if (!run_process("tar.exe", tar_args)) {
        fprintf(stderr, "error: could not extract data archive\n");
        return 0;
    }

    path_join(control, sizeof(control), control_dir, "control");
    if (!parse_control(control, &info)) {
        fprintf(stderr, "error: invalid package control file\n");
        return 0;
    }
    snprintf(root, sizeof(root), "%s", install_root());
    if (!copy_tree(data_dir, root)) {
        fprintf(stderr, "error: could not install package data\n");
        return 0;
    }
    path_join(postinst, sizeof(postinst), control_dir, "postinst");
    path_join(postrm, sizeof(postrm), control_dir, "postrm");
    copy_script(postinst, info.package, "postinst");
    copy_script(postrm, info.package, "postrm");
    if (!write_manifest(info.package, data_dir)) return 0;
    remove_status(info.package);
    if (!update_status(&info)) return 0;
    if (!run_script(postinst, "configure", root)) {
        fprintf(stderr, "error: postinst failed\n");
        return 0;
    }
    printf("Installed %s %s\n", info.package, info.version);
    remove_tree(temp);
    return 1;
}

static int install_package(const char *path) {
    char full[MAX_PATH];
    set_separator(full);
    if (_fullpath(full, path, sizeof(full)) == NULL) snprintf(full, sizeof(full), "%s", path);
    set_separator(full);
    if (dir_exists(full)) return install_directory(full);
    if (file_exists(full)) return extract_deb(full);
    fprintf(stderr, "error: package not found: %s\n", path);
    return 0;
}

static int remove_status(const char *name) {
    FILE *in = fopen(g_status_file, "r");
    FILE *out;
    char temp[MAX_PATH];
    char block[16384];
    char line[1024];
    char block_name[128] = "";
    int skip;
    if (!in) return 1;
    snprintf(temp, sizeof(temp), "%s.tmp", g_status_file);
    out = fopen(temp, "w");
    if (!out) {
        fclose(in);
        return 0;
    }
    block[0] = '\0';
    skip = 0;
    while (fgets(line, sizeof(line), in)) {
        char *colon;
        if (line[0] == '\n' || line[0] == '\r') {
            if (!skip) fputs(block, out);
            fputs(line, out);
            block[0] = '\0';
            block_name[0] = '\0';
            skip = 0;
            continue;
        }
        strncat(block, line, sizeof(block) - strlen(block) - 1);
        colon = strchr(line, ':');
        if (colon) {
            char key[128], value[128];
            *colon = '\0';
            trim(line);
            snprintf(key, sizeof(key), "%s", line);
            snprintf(value, sizeof(value), "%s", colon + 1);
            trim(value);
            if (!stricmp(key, "Package")) snprintf(block_name, sizeof(block_name), "%s", value);
        }
        if (block_name[0] && !stricmp(block_name, name)) skip = 1;
    }
    if (block[0] && !skip) fputs(block, out);
    fclose(in);
    fclose(out);
    remove_file(g_status_file);
    rename(temp, g_status_file);
    return 1;
}

static int remove_package(const char *name) {
    char info_dir[MAX_PATH], manifest[MAX_PATH], postrm[MAX_PATH];
    char root[MAX_PATH], line[MAX_PATH];
    PackageInfo info;
    FILE *f;
    if (!get_status_package(name, &info)) {
        fprintf(stderr, "error: package is not installed: %s\n", name);
        return 0;
    }
    path_join(info_dir, sizeof(info_dir), g_admin_dir, "info");
    snprintf(manifest, sizeof(manifest), "%s\\%s.list", info_dir, name);
    f = fopen(manifest, "r");
    snprintf(root, sizeof(root), "%s", install_root());
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char target[MAX_PATH];
            trim(line);
            if (!line[0]) continue;
            while (line[0] == '/') memmove(line, line + 1, strlen(line));
            path_join(target, sizeof(target), root, line);
            remove_file(target);
        }
        fclose(f);
    }
    snprintf(postrm, sizeof(postrm), "%s\\%s.postrm", info_dir, name);
    run_script(postrm, "remove", root);
    remove_status(name);
    remove_file(manifest);
    remove_file(postrm);
    snprintf(postrm, sizeof(postrm), "%s\\%s.postinst", info_dir, name);
    remove_file(postrm);
    printf("Removed %s\n", name);
    return 1;
}

static int list_packages(const char *pattern) {
    FILE *f = fopen(g_status_file, "r");
    char line[1024], name[128] = "", version[128] = "", status[256] = "", arch[64] = "";
    int found = 0;
    if (!f) return 1;
    printf("Desired  Status  Package  Version  Architecture\n");
    while (fgets(line, sizeof(line), f)) {
        char *colon;
        if (line[0] == '\n' || line[0] == '\r') {
            if (name[0] && (!pattern || strstr(name, pattern))) {
                printf("ii       %s  %s  %s\n", name, version, arch);
                found = 1;
            }
            name[0] = version[0] = status[0] = arch[0] = '\0';
            continue;
        }
        colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        trim(line);
        trim(colon + 1);
        if (!stricmp(line, "Package")) snprintf(name, sizeof(name), "%s", colon + 1);
        else if (!stricmp(line, "Version")) snprintf(version, sizeof(version), "%s", colon + 1);
        else if (!stricmp(line, "Status")) snprintf(status, sizeof(status), "%s", colon + 1);
        else if (!stricmp(line, "Architecture")) snprintf(arch, sizeof(arch), "%s", colon + 1);
    }
    if (name[0] && (!pattern || strstr(name, pattern)))
        printf("ii       %s  %s  %s\n", name, version, arch);
    fclose(f);
    return found || !pattern;
}

static int show_package(const char *name) {
    PackageInfo info;
    char manifest[MAX_PATH], line[1024];
    FILE *f;
    if (!get_status_package(name, &info)) {
        fprintf(stderr, "error: package is not installed: %s\n", name);
        return 0;
    }
    printf("Package: %s\nStatus: install ok installed\nArchitecture: %s\nVersion: %s\nDescription: %s\n",
           info.package, info.architecture, info.version, info.description);
    path_join(manifest, sizeof(manifest), g_admin_dir, "info");
    snprintf(line, sizeof(line), "%s\\%s.list", manifest, name);
    f = fopen(line, "r");
    if (f) {
        printf("Files:\n");
        while (fgets(line, sizeof(line), f)) {
            trim(line);
            printf(" %s\n", line);
        }
        fclose(f);
    }
    return 1;
}

static void print_help(void) {
    printf("Usage:\n");
    printf("  dpkg -i <package-directory-or-deb>\n");
    printf("  dpkg --install <package-directory-or-deb>\n");
    printf("  dpkg -r <package-name>\n");
    printf("  dpkg --remove <package-name>\n");
    printf("  dpkg -l [pattern]\n");
    printf("  dpkg --list [pattern]\n");
    printf("  dpkg -s <package-name>\n");
    printf("  dpkg --status <package-name>\n");
    printf("  dpkg --version\n");
    printf("Environment:\n");
    printf("  DPKG_ROOT      installation root (default C:\\dpkg-root)\n");
    printf("  DPKG_ADMINDIR  package database (default C:\\dpkg)\n");
}

int main(int argc, char **argv) {
    init_paths();
    if (argc < 2) {
        print_help();
        return 1;
    }
    if (!strcmp(argv[1], "-i") || !strcmp(argv[1], "--install")) {
        if (argc < 3) return fprintf(stderr, "error: package path required\n"), 1;
        return install_package(argv[2]) ? 0 : 1;
    }
    if (!strcmp(argv[1], "-r") || !strcmp(argv[1], "--remove")) {
        if (argc < 3) return fprintf(stderr, "error: package name required\n"), 1;
        return remove_package(argv[2]) ? 0 : 1;
    }
    if (!strcmp(argv[1], "-l") || !strcmp(argv[1], "--list")) {
        return list_packages(argc > 2 ? argv[2] : NULL) ? 0 : 1;
    }
    if (!strcmp(argv[1], "-s") || !strcmp(argv[1], "--status")) {
        if (argc < 3) return fprintf(stderr, "error: package name required\n"), 1;
        return show_package(argv[2]) ? 0 : 1;
    }
    if (!strcmp(argv[1], "--version")) {
        printf("dpkg-for-windows 1.0.0\n");
        return 0;
    }
    print_help();
    return 1;
}
