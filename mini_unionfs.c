#define FUSE_USE_VERSION 26

#include <fuse.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <libgen.h>

struct mini_unionfs_state {
    char *lower_dir;
    char *upper_dir;
};

#define UNIONFS_DATA ((struct mini_unionfs_state *) fuse_get_context()->private_data)

static void build_path(char *full, const char *base, const char *path) {
    snprintf(full, 4096, "%s%s", base, path);
}

static void build_whiteout_path(char *full, const char *path) {
    char dir_copy[4096], base_copy[4096];
    strncpy(dir_copy, path, 4096);
    strncpy(base_copy, path, 4096);
    char *d = dirname(dir_copy);
    char *b = basename(base_copy);
    snprintf(full, 4096, "%s%s/.wh.%s", UNIONFS_DATA->upper_dir, d, b);
}

static int is_whiteout(const char *path) {
    char wh_path[4096];
    build_whiteout_path(wh_path, path);
    return access(wh_path, F_OK) == 0;
}

static int resolve_path(const char *path, char *resolved) {
    if (is_whiteout(path)) return -ENOENT;

    build_path(resolved, UNIONFS_DATA->upper_dir, path);
    if (access(resolved, F_OK) == 0) return 1;

    build_path(resolved, UNIONFS_DATA->lower_dir, path);
    if (access(resolved, F_OK) == 0) return 2;

    return -ENOENT;
}

static int copy_to_upper(const char *path) {
    char lower_path[4096], upper_path[4096];
    build_path(lower_path, UNIONFS_DATA->lower_dir, path);
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);

    int src = open(lower_path, O_RDONLY);
    if (src < 0) return -errno;

    int dst = open(upper_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dst < 0) { close(src); return -errno; }

    char buf[4096];
    int n;
    while ((n = read(src, buf, sizeof(buf))) > 0)
        write(dst, buf, n);

    close(src);
    close(dst);
    return 0;
}

static int unionfs_getattr(const char *path, struct stat *stbuf) {
    char resolved[4096];
    int res = resolve_path(path, resolved);
    if (res < 0) return res;
    if (lstat(resolved, stbuf) < 0) return -errno;
    return 0;
}

static int unionfs_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                            off_t offset, struct fuse_file_info *fi) {
    filler(buf, ".", NULL, 0);
    filler(buf, "..", NULL, 0);

    char seen[1024][256];
    int seen_count = 0;

    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);
    DIR *dp = opendir(upper_path);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            if (strncmp(de->d_name, ".wh.", 4) == 0) continue;
            filler(buf, de->d_name, NULL, 0);
            strncpy(seen[seen_count++], de->d_name, 255);
        }
        closedir(dp);
    }

    char lower_path[4096];
    build_path(lower_path, UNIONFS_DATA->lower_dir, path);
    dp = opendir(lower_path);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;

            int found = 0;
            for (int i = 0; i < seen_count; i++)
                if (strcmp(seen[i], de->d_name) == 0) { found = 1; break; }
            if (found) continue;

            char entry_path[4096];
            snprintf(entry_path, 4096, "%s/%s", path, de->d_name);
            if (is_whiteout(entry_path)) continue;

            filler(buf, de->d_name, NULL, 0);
            strncpy(seen[seen_count++], de->d_name, 255);
        }
        closedir(dp);
    }

    return 0;
}

static int unionfs_open(const char *path, struct fuse_file_info *fi) {
    char resolved[4096];
    int location = resolve_path(path, resolved);
    if (location < 0) return location;

    if ((fi->flags & O_ACCMODE) != O_RDONLY && location == 2) {
        int res = copy_to_upper(path);
        if (res < 0) return res;
    }
    return 0;
}

static int unionfs_read(const char *path, char *buf, size_t size, off_t offset,
                         struct fuse_file_info *fi) {
    char resolved[4096];
    int res = resolve_path(path, resolved);
    if (res < 0) return res;

    int fd = open(resolved, O_RDONLY);
    if (fd < 0) return -errno;

    int n = pread(fd, buf, size, offset);
    if (n < 0) n = -errno;
    close(fd);
    return n;
}

static int unionfs_write(const char *path, const char *buf, size_t size,
                          off_t offset, struct fuse_file_info *fi) {
    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);

    int fd = open(upper_path, O_WRONLY);
    if (fd < 0) return -errno;

    int n = pwrite(fd, buf, size, offset);
    if (n < 0) n = -errno;
    close(fd);
    return n;
}

static int unionfs_create(const char *path, mode_t mode, struct fuse_file_info *fi) {
    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);

    int fd = open(upper_path, O_CREAT | O_WRONLY | O_TRUNC, mode);
    if (fd < 0) return -errno;
    close(fd);
    return 0;
}

static int unionfs_unlink(const char *path) {
    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);

    if (access(upper_path, F_OK) == 0)
        if (unlink(upper_path) < 0) return -errno;

    char lower_path[4096];
    build_path(lower_path, UNIONFS_DATA->lower_dir, path);
    if (access(lower_path, F_OK) == 0) {
        char wh_path[4096];
        build_whiteout_path(wh_path, path);
        int fd = open(wh_path, O_CREAT | O_WRONLY, 0644);
        if (fd < 0) return -errno;
        close(fd);
    }
    return 0;
}

static int unionfs_mkdir(const char *path, mode_t mode) {
    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);
    if (mkdir(upper_path, mode) < 0) return -errno;
    return 0;
}

static int unionfs_rmdir(const char *path) {
    char upper_path[4096];
    build_path(upper_path, UNIONFS_DATA->upper_dir, path);
    if (rmdir(upper_path) < 0) return -errno;
    return 0;
}

static struct fuse_operations unionfs_oper = {
    .getattr = unionfs_getattr,
    .readdir = unionfs_readdir,
    .open    = unionfs_open,
    .read    = unionfs_read,
    .write   = unionfs_write,
    .create  = unionfs_create,
    .unlink  = unionfs_unlink,
    .mkdir   = unionfs_mkdir,
    .rmdir   = unionfs_rmdir,
};

int main(int argc, char *argv[]) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <lower_dir> <upper_dir> <mount_point>\n", argv[0]);
        return 1;
    }

    struct mini_unionfs_state *state = malloc(sizeof(struct mini_unionfs_state));
    state->lower_dir = realpath(argv[1], NULL);
    state->upper_dir = realpath(argv[2], NULL);

    if (!state->lower_dir || !state->upper_dir) {
        fprintf(stderr, "Error: invalid lower or upper directory\n");
        return 1;
    }

    char *fuse_argv[] = { argv[0], argv[3], "-f", NULL };
    int fuse_argc = 3;

    return fuse_main(fuse_argc, fuse_argv, &unionfs_oper, state);
}
