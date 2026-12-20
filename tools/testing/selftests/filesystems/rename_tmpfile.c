// SPDX-License-Identifier: GPL-2.0
/*
 * Test renameat2() with AT_SOURCE_EMPTY_PATH: give an O_TMPFILE file its
 * first name, atomically replacing a file that already has that name.
 *
 * The tests run on a private tmpfs. Set RENAME_TMPFILE_DIR to a directory
 * on another filesystem to test that one instead.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/inotify.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#include "kselftest_harness.h"
#include "utils.h"

#ifndef AT_SOURCE_EMPTY_PATH
#define AT_SOURCE_EMPTY_PATH	0x1000
#endif

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE	(1 << 0)
#endif
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE		(1 << 1)
#endif
#ifndef RENAME_WHITEOUT
#define RENAME_WHITEOUT		(1 << 2)
#endif

#define NR_THREADS	8
#define NR_ROUNDS	200

static int sys_renameat2(int olddfd, const char *oldpath, int newdfd,
			 const char *newpath, unsigned int flags)
{
	return syscall(__NR_renameat2, olddfd, oldpath, newdfd, newpath, flags);
}

/* Give the tmpfile @fd the name @name in @dfd. */
static int rename_tmpfile(int fd, int dfd, const char *name, unsigned int flags)
{
	return sys_renameat2(fd, "", dfd, name, AT_SOURCE_EMPTY_PATH | flags);
}

static int create_tmpfile(int dfd, int flags, const char *content)
{
	size_t len = strlen(content);
	int fd;

	fd = openat(dfd, ".", O_TMPFILE | O_RDWR | flags, 0644);
	if (fd < 0)
		return -1;
	if (write(fd, content, len) != (ssize_t)len) {
		close(fd);
		return -1;
	}
	return fd;
}

static int create_file(int dfd, const char *name, const char *content)
{
	size_t len = strlen(content);
	int fd;

	fd = openat(dfd, name, O_CREAT | O_EXCL | O_RDWR, 0644);
	if (fd < 0)
		return -1;
	if (write(fd, content, len) != (ssize_t)len) {
		close(fd);
		return -1;
	}
	return fd;
}

static bool fd_has_content(int fd, const char *content)
{
	char buf[64] = {};

	if (pread(fd, buf, sizeof(buf) - 1, 0) < 0)
		return false;
	return !strcmp(buf, content);
}

static bool file_has_content(int dfd, const char *name, const char *content)
{
	bool ret;
	int fd;

	fd = openat(dfd, name, O_RDONLY);
	if (fd < 0)
		return false;
	ret = fd_has_content(fd, content);
	close(fd);
	return ret;
}

static int fd_nlink(int fd)
{
	struct stat st;

	if (fstat(fd, &st))
		return -1;
	return st.st_nlink;
}

static bool is_same_file(int fd, int dfd, const char *name)
{
	struct stat st1, st2;

	if (fstat(fd, &st1) || fstatat(dfd, name, &st2, AT_SYMLINK_NOFOLLOW))
		return false;
	return st1.st_dev == st2.st_dev && st1.st_ino == st2.st_ino;
}

static int remove_entry(const char *path, const struct stat *st, int type,
			struct FTW *ftw)
{
	return remove(path);
}

static int remove_tree(const char *path)
{
	return nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

FIXTURE(rename_tmpfile) {
	char dir[PATH_MAX];
	int dfd;
};

FIXTURE_SETUP(rename_tmpfile)
{
	const char *base = getenv("RENAME_TMPFILE_DIR");
	int fd, ret;

	self->dfd = -1;
	if (!base) {
		base = "/tmp";
		ASSERT_EQ(setup_userns(), 0);
		ASSERT_EQ(mount("tmpfs", base, "tmpfs", 0, NULL), 0);
	}
	ASSERT_LT(snprintf(self->dir, sizeof(self->dir),
			   "%s/rename_tmpfile.XXXXXX", base),
		  (int)sizeof(self->dir));
	ASSERT_NE(mkdtemp(self->dir), NULL);
	self->dfd = open(self->dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	ASSERT_GE(self->dfd, 0);

	fd = openat(self->dfd, ".", O_TMPFILE | O_RDWR, 0644);
	if (fd < 0 && errno == EOPNOTSUPP) {
		remove_tree(self->dir);
		SKIP(return, "O_TMPFILE is not supported in %s", base);
	}
	ASSERT_GE(fd, 0);
	ret = rename_tmpfile(fd, self->dfd, "probe", 0);
	if (ret && errno == EINVAL) {
		remove_tree(self->dir);
		SKIP(return, "AT_SOURCE_EMPTY_PATH is not supported in %s",
		     base);
	}
	ASSERT_EQ(ret, 0);
	ASSERT_EQ(close(fd), 0);
	ASSERT_EQ(unlinkat(self->dfd, "probe", 0), 0);
}

FIXTURE_TEARDOWN(rename_tmpfile)
{
	if (self->dfd < 0)
		return;
	EXPECT_EQ(close(self->dfd), 0);
	EXPECT_EQ(remove_tree(self->dir), 0);
}

/* The name does not exist yet: this is what linkat() can do as well. */
TEST_F(rename_tmpfile, new_name)
{
	char path[PATH_MAX], link[64], target[PATH_MAX] = {};
	int fd;

	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(fd_nlink(fd), 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_EQ(fd_nlink(fd), 1);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));

	/* The file descriptor follows the file to its name. */
	snprintf(path, sizeof(path), "%s/file", self->dir);
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	ASSERT_GT(readlink(link, target, sizeof(target) - 1), 0);
	EXPECT_STREQ(target, path);

	EXPECT_EQ(close(fd), 0);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));
}

TEST_F(rename_tmpfile, replace)
{
	int fd, old_fd;

	old_fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(old_fd, 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_EQ(fd_nlink(fd), 1);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));

	/* The replaced file is gone, but can still be used. */
	EXPECT_EQ(fd_nlink(old_fd), 0);
	EXPECT_TRUE(fd_has_content(old_fd, "old"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));
}

TEST_F(rename_tmpfile, replace_hardlink)
{
	int fd, old_fd;

	old_fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(old_fd, 0);
	ASSERT_EQ(linkat(self->dfd, "file", self->dfd, "link", 0), 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));
	EXPECT_TRUE(file_has_content(self->dfd, "link", "old"));
	EXPECT_EQ(fd_nlink(old_fd), 1);
	EXPECT_TRUE(is_same_file(old_fd, self->dfd, "link"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, replace_symlink)
{
	int fd, old_fd;

	old_fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(old_fd, 0);
	ASSERT_EQ(symlinkat("file", self->dfd, "symlink"), 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	/* The symlink itself is replaced, it is not followed. */
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "symlink", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "symlink"));
	EXPECT_TRUE(file_has_content(self->dfd, "file", "old"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, noreplace)
{
	int fd, old_fd;

	old_fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(old_fd, 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", RENAME_NOREPLACE), -1);
	EXPECT_EQ(errno, EEXIST);
	EXPECT_EQ(fd_nlink(fd), 0);
	EXPECT_EQ(fd_nlink(old_fd), 1);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "old"));

	/* The tmpfile is still a tmpfile. */
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", RENAME_NOREPLACE), 0);
	EXPECT_EQ(fd_nlink(fd), 1);
	EXPECT_TRUE(file_has_content(self->dfd, "other", "new"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

/* A tmpfile can only be given its first name this way. */
TEST_F(rename_tmpfile, only_once)
{
	int fd;

	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(faccessat(self->dfd, "other", F_OK, 0), -1);
	EXPECT_EQ(fd_nlink(fd), 1);

	/* It is an ordinary file now and can be renamed and linked as such. */
	EXPECT_EQ(renameat(self->dfd, "file", self->dfd, "other"), 0);
	EXPECT_EQ(linkat(fd, "", self->dfd, "link", AT_EMPTY_PATH), 0);
	EXPECT_EQ(fd_nlink(fd), 2);
	EXPECT_EQ(close(fd), 0);

	/* The same goes for a tmpfile that linkat() gave a name. */
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat(fd, "", self->dfd, "linked", AT_EMPTY_PATH), 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "renamed", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "linked", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(fd_nlink(fd), 1);
	EXPECT_EQ(close(fd), 0);
}

/* As for linkat(), O_EXCL means that the tmpfile can never get a name. */
TEST_F(rename_tmpfile, excl)
{
	int fd;

	fd = create_tmpfile(self->dfd, O_EXCL, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	EXPECT_EQ(faccessat(self->dfd, "file", F_OK, 0), -1);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, not_a_tmpfile)
{
	int fd;

	/* A file that has a name. */
	fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);

	/* A file that lost its only name can't be resurrected. */
	ASSERT_EQ(unlinkat(self->dfd, "file", 0), 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	EXPECT_EQ(close(fd), 0);

	/* A file that lost the name it was opened by, but has another one. */
	fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat(self->dfd, "file", self->dfd, "link", 0), 0);
	ASSERT_EQ(unlinkat(self->dfd, "file", 0), 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(close(fd), 0);

	/* Directories. */
	ASSERT_EQ(mkdirat(self->dfd, "dir", 0755), 0);
	fd = openat(self->dfd, "dir", O_RDONLY | O_DIRECTORY);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(unlinkat(self->dfd, "dir", AT_REMOVEDIR), 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(close(fd), 0);
	ASSERT_EQ(rename_tmpfile(self->dfd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(fchdir(self->dfd), 0);
	ASSERT_EQ(rename_tmpfile(AT_FDCWD, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);

	ASSERT_EQ(rename_tmpfile(-1, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EBADF);

	EXPECT_EQ(faccessat(self->dfd, "other", F_OK, 0), -1);
}

TEST_F(rename_tmpfile, flags)
{
	int fd, old_fd;

	old_fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(old_fd, 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	/* An empty source path is only accepted with AT_SOURCE_EMPTY_PATH. */
	ASSERT_EQ(sys_renameat2(fd, "", self->dfd, "file", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	ASSERT_EQ(renameat(fd, "", self->dfd, "file"), -1);
	EXPECT_EQ(errno, ENOENT);

	/* There is nothing to exchange with and no place for a whiteout. */
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", RENAME_EXCHANGE), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", RENAME_WHITEOUT), -1);
	EXPECT_EQ(errno, EINVAL);

	EXPECT_EQ(fd_nlink(fd), 0);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "old"));
	EXPECT_EQ(close(fd), 0);

	/* The flag has no effect if the source path is not empty. */
	ASSERT_EQ(sys_renameat2(self->dfd, "file", self->dfd, "other",
				AT_SOURCE_EMPTY_PATH), 0);
	EXPECT_TRUE(is_same_file(old_fd, self->dfd, "other"));
	ASSERT_EQ(sys_renameat2(self->dfd, "other", self->dfd, "file",
				AT_SOURCE_EMPTY_PATH | RENAME_NOREPLACE), 0);
	EXPECT_TRUE(is_same_file(old_fd, self->dfd, "file"));
	EXPECT_EQ(close(old_fd), 0);
}

TEST_F(rename_tmpfile, bad_target)
{
	int fd;

	ASSERT_EQ(mkdirat(self->dfd, "dir", 0755), 0);
	fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);
	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "dir", 0), -1);
	EXPECT_EQ(errno, EISDIR);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "dir/", 0), -1);
	EXPECT_EQ(errno, ENOTDIR);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file/", 0), -1);
	EXPECT_EQ(errno, ENOTDIR);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "other/", 0), -1);
	EXPECT_EQ(errno, ENOTDIR);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "dir/..", 0), -1);
	EXPECT_EQ(errno, EBUSY);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, ".", RENAME_NOREPLACE), -1);
	EXPECT_EQ(errno, EEXIST);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "missing/file", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file/file", 0), -1);
	EXPECT_EQ(errno, ENOTDIR);

	/* The target has to be on the same mount. */
	ASSERT_EQ(rename_tmpfile(fd, AT_FDCWD, "/proc/rename_tmpfile", 0), -1);
	EXPECT_EQ(errno, EXDEV);

	EXPECT_EQ(fd_nlink(fd), 0);
	EXPECT_TRUE(file_has_content(self->dfd, "file", "old"));
	EXPECT_EQ(close(fd), 0);
}

/* The tmpfile does not have to be created in the directory it ends up in. */
TEST_F(rename_tmpfile, other_directory)
{
	int fd, dfd, subfd;

	ASSERT_EQ(mkdirat(self->dfd, "a", 0755), 0);
	ASSERT_EQ(mkdirat(self->dfd, "a/sub", 0755), 0);
	ASSERT_EQ(mkdirat(self->dfd, "b", 0755), 0);
	dfd = openat(self->dfd, "a", O_RDONLY | O_DIRECTORY);
	ASSERT_GE(dfd, 0);
	subfd = openat(self->dfd, "a/sub", O_RDONLY | O_DIRECTORY);
	ASSERT_GE(subfd, 0);

	/* An unrelated directory. */
	fd = create_file(self->dfd, "b/file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);
	fd = create_tmpfile(dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "b/file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "b/file"));
	EXPECT_EQ(close(fd), 0);

	/* A descendant. */
	fd = create_tmpfile(dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, subfd, "file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "a/sub/file"));
	EXPECT_EQ(close(fd), 0);

	/* An ancestor, which itself is not a valid target. */
	fd = create_tmpfile(subfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "a", 0), -1);
	EXPECT_EQ(errno, ENOTEMPTY);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));
	EXPECT_EQ(close(fd), 0);

	/* The directory that the tmpfile was created in is gone. */
	fd = create_tmpfile(subfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(unlinkat(self->dfd, "a/sub/file", 0), 0);
	ASSERT_EQ(unlinkat(self->dfd, "a/sub", AT_REMOVEDIR), 0);
	ASSERT_EQ(rename_tmpfile(fd, subfd, "file", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "b/file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "b/file"));
	EXPECT_TRUE(file_has_content(self->dfd, "b/file", "new"));
	EXPECT_EQ(close(fd), 0);

	EXPECT_EQ(close(subfd), 0);
	EXPECT_EQ(close(dfd), 0);
}

/* Directory watchers see the same event as for a file that was moved in. */
TEST_F(rename_tmpfile, inotify)
{
	char buf[sizeof(struct inotify_event) + NAME_MAX + 1];
	struct inotify_event *event = (struct inotify_event *)buf;
	int fd, ifd;

	fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);

	ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	ASSERT_GE(ifd, 0);
	ASSERT_GE(inotify_add_watch(ifd, self->dir, IN_CREATE | IN_DELETE |
				    IN_MOVED_FROM | IN_MOVED_TO), 0);

	fd = create_tmpfile(self->dfd, 0, "new");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(read(ifd, buf, sizeof(buf)), -1);
	ASSERT_EQ(errno, EAGAIN);

	ASSERT_EQ(rename_tmpfile(fd, self->dfd, "file", 0), 0);
	ASSERT_GT(read(ifd, buf, sizeof(buf)), 0);
	EXPECT_EQ(event->mask, (uint32_t)IN_MOVED_TO);
	EXPECT_STREQ(event->name, "file");
	ASSERT_EQ(read(ifd, buf, sizeof(buf)), -1);
	EXPECT_EQ(errno, EAGAIN);

	EXPECT_EQ(close(ifd), 0);
	EXPECT_EQ(close(fd), 0);
}

struct race_args {
	pthread_barrier_t *barrier;
	int dfd;
	int fd;
	int id;
	int err;
};

static void *race_same_tmpfile(void *data)
{
	struct race_args *args = data;
	char name[16];

	snprintf(name, sizeof(name), "name%d", args->id);
	pthread_barrier_wait(args->barrier);
	args->err = rename_tmpfile(args->fd, args->dfd, name, 0) ? errno : 0;
	return NULL;
}

/* Only one of several attempts to give the same tmpfile a name succeeds. */
TEST_F(rename_tmpfile, race_same_tmpfile)
{
	struct race_args args[NR_THREADS];
	pthread_t threads[NR_THREADS];
	pthread_barrier_t barrier;
	int fd, i, round;

	ASSERT_EQ(pthread_barrier_init(&barrier, NULL, NR_THREADS), 0);

	for (round = 0; round < NR_ROUNDS; round++) {
		int successes = 0, names = 0;

		fd = create_tmpfile(self->dfd, 0, "new");
		ASSERT_GE(fd, 0);

		for (i = 0; i < NR_THREADS; i++) {
			args[i] = (struct race_args) {
				.barrier = &barrier,
				.dfd = self->dfd,
				.fd = fd,
				.id = i,
			};
			ASSERT_EQ(pthread_create(&threads[i], NULL,
						 race_same_tmpfile, &args[i]), 0);
		}
		for (i = 0; i < NR_THREADS; i++)
			ASSERT_EQ(pthread_join(threads[i], NULL), 0);
		for (i = 0; i < NR_THREADS; i++) {
			char name[16];

			if (!args[i].err)
				successes++;
			else
				ASSERT_EQ(args[i].err, EINVAL);

			snprintf(name, sizeof(name), "name%d", i);
			if (!unlinkat(self->dfd, name, 0))
				names++;
		}
		ASSERT_EQ(successes, 1);
		ASSERT_EQ(names, 1);
		ASSERT_EQ(close(fd), 0);
	}
}

static void *race_replace(void *data)
{
	struct race_args *args = data;
	int fd, i;

	pthread_barrier_wait(args->barrier);
	for (i = 0; i < NR_ROUNDS && !args->err; i++) {
		fd = create_tmpfile(args->dfd, 0, "new");
		if (fd < 0) {
			args->err = errno;
			break;
		}
		if (rename_tmpfile(fd, args->dfd, "file", 0))
			args->err = errno;
		close(fd);
	}
	return NULL;
}

static void *race_read(void *data)
{
	struct race_args *args = data;
	int fd, i;

	pthread_barrier_wait(args->barrier);
	for (i = 0; i < 20 * NR_ROUNDS && !args->err; i++) {
		fd = openat(args->dfd, "file", O_RDONLY);
		if (fd < 0) {
			args->err = errno;
			break;
		}
		if (!fd_has_content(fd, "old") && !fd_has_content(fd, "new"))
			args->err = EIO;
		close(fd);
	}
	return NULL;
}

/* The name never goes away while the file behind it is replaced. */
TEST_F(rename_tmpfile, race_replace)
{
	struct race_args args[NR_THREADS];
	pthread_t threads[NR_THREADS];
	pthread_barrier_t barrier;
	int fd, i;

	fd = create_file(self->dfd, "file", "old");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);

	ASSERT_EQ(pthread_barrier_init(&barrier, NULL, NR_THREADS), 0);
	for (i = 0; i < NR_THREADS; i++) {
		args[i] = (struct race_args) {
			.barrier = &barrier,
			.dfd = self->dfd,
		};
		ASSERT_EQ(pthread_create(&threads[i], NULL,
					 i % 2 ? race_read : race_replace,
					 &args[i]), 0);
	}
	for (i = 0; i < NR_THREADS; i++) {
		ASSERT_EQ(pthread_join(threads[i], NULL), 0);
		EXPECT_EQ(args[i].err, 0);
	}
	EXPECT_TRUE(file_has_content(self->dfd, "file", "new"));
}

TEST_HARNESS_MAIN
