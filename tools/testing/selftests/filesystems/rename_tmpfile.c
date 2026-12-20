// SPDX-License-Identifier: GPL-2.0
/*
 * Test renameat2() with AT_SOURCE_EMPTY_PATH: give an O_TMPFILE file its
 * first name, atomically replacing a file that already has that name.
 *
 * The tests run in a temporary directory on the tmpfs in /dev/shm. Set
 * RENAME_TMPFILE_DIR to a directory on another filesystem to test that one
 * instead.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include "kselftest_harness.h"
#include "utils.h"
#include "wrappers.h"

#define NR_THREADS	8
#define NR_ROUNDS	200

/* Tells the file that is replaced apart from the files that replace it. */
#define TAG_XATTR	"user.rename_tmpfile"
#define TAG_BEFORE	"before"
#define TAG_AFTER	"after"

/* Open an unnamed file in the directory @dfd itself, through an empty path. */
static int openat_tmpfile(int dfd, int flags)
{
	struct open_how how = {
		.flags = O_TMPFILE | O_RDWR | O_EMPTYPATH | flags,
		.mode = 0644,
	};

	return sys_openat2(dfd, "", &how);
}

/* Give the tmpfile @fd the name @name in @dfd. */
static int linkat_tmpfile(int fd, int dfd, const char *name, unsigned int flags)
{
	return sys_renameat2(fd, "", dfd, name, AT_SOURCE_EMPTY_PATH | flags);
}

static int create_file_excl(int dfd, const char *name)
{
	return openat(dfd, name, O_CREAT | O_EXCL | O_RDWR, 0644);
}

static int tag_file(int fd, const char *tag)
{
	return fsetxattr(fd, TAG_XATTR, tag, strlen(tag), 0);
}

static bool has_tag(int fd, const char *tag)
{
	char buf[16];
	ssize_t len;

	len = fgetxattr(fd, TAG_XATTR, buf, sizeof(buf));
	return len == (ssize_t)strlen(tag) && !memcmp(buf, tag, len);
}

static bool is_same_file(int fd, int dfd, const char *name)
{
	struct stat st1, st2;

	if (fstat(fd, &st1) || fstatat(dfd, name, &st2, AT_SYMLINK_NOFOLLOW))
		return false;
	return st1.st_dev == st2.st_dev && st1.st_ino == st2.st_ino;
}

/* The directory the tests run in, set once in main(). */
static const char *base_dir;

FIXTURE(rename_tmpfile) {
	char dir[PATH_MAX];
	int dfd;
};

FIXTURE_SETUP(rename_tmpfile)
{
	self->dfd = -1;
	ASSERT_LT(snprintf(self->dir, sizeof(self->dir),
			   "%s/rename_tmpfile.XXXXXX", base_dir),
		  (int)sizeof(self->dir));
	ASSERT_NE(mkdtemp(self->dir), NULL);
	self->dfd = open(self->dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	ASSERT_GE(self->dfd, 0);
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
	int fd;

	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(nlink_count(fd), 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_EQ(nlink_count(fd), 1);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));

	EXPECT_EQ(close(fd), 0);
}

/* The file descriptor follows the tmpfile to its name. */
TEST_F(rename_tmpfile, fd_path)
{
	char path[PATH_MAX], link[64], target[PATH_MAX] = {};
	int fd;

	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);

	snprintf(path, sizeof(path), "%s/file", self->dir);
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	ASSERT_GT(readlink(link, target, sizeof(target) - 1), 0);
	EXPECT_STREQ(target, path);

	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, replace)
{
	int fd, old_fd;

	old_fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(old_fd, 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_EQ(nlink_count(fd), 1);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));

	/* The replaced file is gone. */
	EXPECT_EQ(nlink_count(old_fd), 0);

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, replace_hardlink)
{
	int fd, old_fd;

	old_fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(old_fd, 0);
	ASSERT_EQ(linkat(self->dfd, "file", self->dfd, "link", 0), 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_EQ(nlink_count(old_fd), 1);
	EXPECT_TRUE(is_same_file(old_fd, self->dfd, "link"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, replace_symlink)
{
	int fd, old_fd;

	old_fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(old_fd, 0);
	ASSERT_EQ(symlinkat("file", self->dfd, "symlink"), 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	/* The symlink itself is replaced, it is not followed. */
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "symlink", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "symlink"));

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, noreplace)
{
	int fd, old_fd;

	old_fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(old_fd, 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", RENAME_NOREPLACE), -1);
	EXPECT_EQ(errno, EEXIST);
	EXPECT_EQ(nlink_count(fd), 0);
	EXPECT_EQ(nlink_count(old_fd), 1);

	/* The tmpfile is still linkable. */
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "other", RENAME_NOREPLACE), 0);
	EXPECT_EQ(nlink_count(fd), 1);

	EXPECT_EQ(close(old_fd), 0);
	EXPECT_EQ(close(fd), 0);
}

/* A tmpfile can only be given its first name this way. */
TEST_F(rename_tmpfile, only_once)
{
	int fd;

	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(faccessat(self->dfd, "other", F_OK, 0), -1);
	EXPECT_EQ(close(fd), 0);

	/* The same goes for a tmpfile that linkat() gave a name. */
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat(fd, "", self->dfd, "linked", AT_EMPTY_PATH), 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "renamed", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(nlink_count(fd), 1);
	EXPECT_EQ(close(fd), 0);
}

/* As for linkat(), O_EXCL means that the tmpfile can never get a name. */
TEST_F(rename_tmpfile, excl)
{
	int fd;

	fd = openat_tmpfile(self->dfd, O_EXCL);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), -1);
	EXPECT_EQ(errno, ENOENT);
	EXPECT_EQ(faccessat(self->dfd, "file", F_OK, 0), -1);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, not_a_tmpfile)
{
	int fd;

	/* A file that has a name. */
	fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(close(fd), 0);

	/* Directories. */
	ASSERT_EQ(mkdirat(self->dfd, "dir", 0755), 0);
	fd = openat(self->dfd, "dir", O_RDONLY | O_DIRECTORY);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "other", 0), -1);
	EXPECT_EQ(errno, EINVAL);
	EXPECT_EQ(close(fd), 0);
}

TEST_F(rename_tmpfile, flags)
{
	int fd, old_fd;

	old_fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(old_fd, 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	/* An empty source path is only accepted with AT_SOURCE_EMPTY_PATH. */
	ASSERT_EQ(sys_renameat2(fd, "", self->dfd, "file", 0), -1);
	EXPECT_EQ(errno, ENOENT);

	/* There is nothing to exchange with and no place for a whiteout. */
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", RENAME_EXCHANGE), -1);
	EXPECT_EQ(errno, EINVAL);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", RENAME_WHITEOUT), -1);
	EXPECT_EQ(errno, EINVAL);

	EXPECT_EQ(nlink_count(fd), 0);
	EXPECT_EQ(close(fd), 0);
	EXPECT_EQ(close(old_fd), 0);
}

TEST_F(rename_tmpfile, bad_target)
{
	int fd;

	ASSERT_EQ(mkdirat(self->dfd, "dir", 0755), 0);
	fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "dir", 0), -1);
	EXPECT_EQ(errno, EISDIR);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "dir/", 0), -1);
	EXPECT_EQ(errno, ENOTDIR);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "dir/..", 0), -1);
	EXPECT_EQ(errno, EBUSY);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "", 0), -1);
	EXPECT_EQ(errno, ENOENT);

	/* The target has to be on the same mount. */
	ASSERT_EQ(linkat_tmpfile(fd, AT_FDCWD, "/proc/rename_tmpfile", 0), -1);
	EXPECT_EQ(errno, EXDEV);

	EXPECT_EQ(nlink_count(fd), 0);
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

	fd = create_file_excl(self->dfd, "b/file");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);
	fd = openat_tmpfile(dfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "b/file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "b/file"));
	EXPECT_EQ(close(fd), 0);

	EXPECT_EQ(close(subfd), 0);
	EXPECT_EQ(close(dfd), 0);
}

/* The directory that the tmpfile was created in is gone. */
TEST_F(rename_tmpfile, removed_directory)
{
	int fd, subfd;

	ASSERT_EQ(mkdirat(self->dfd, "sub", 0755), 0);
	subfd = openat(self->dfd, "sub", O_RDONLY | O_DIRECTORY);
	ASSERT_GE(subfd, 0);
	fd = openat_tmpfile(subfd, 0);
	ASSERT_GE(fd, 0);
	ASSERT_EQ(unlinkat(self->dfd, "sub", AT_REMOVEDIR), 0);

	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);
	EXPECT_TRUE(is_same_file(fd, self->dfd, "file"));

	EXPECT_EQ(close(fd), 0);
	EXPECT_EQ(close(subfd), 0);
}

/* Directory watchers see the same event as for a file that was moved in. */
TEST_F(rename_tmpfile, inotify)
{
	char buf[sizeof(struct inotify_event) + NAME_MAX + 1]
		__attribute__((aligned(__alignof__(struct inotify_event))));
	struct inotify_event *event = (struct inotify_event *)buf;
	int fd, ifd;
	ssize_t len;

	fd = create_file_excl(self->dfd, "file");
	ASSERT_GE(fd, 0);
	ASSERT_EQ(close(fd), 0);
	/* Opened before the watch is added, which leaves out its IN_OPEN. */
	fd = openat_tmpfile(self->dfd, 0);
	ASSERT_GE(fd, 0);

	ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	ASSERT_GE(ifd, 0);
	ASSERT_GE(inotify_add_watch(ifd, self->dir, IN_ALL_EVENTS), 0);

	/* There is exactly one event: all of them are queued by now. */
	ASSERT_EQ(linkat_tmpfile(fd, self->dfd, "file", 0), 0);
	len = read(ifd, buf, sizeof(buf));
	ASSERT_GT(len, 0);
	EXPECT_EQ(len, (ssize_t)(sizeof(*event) + event->len));
	EXPECT_EQ(event->mask, (uint32_t)IN_MOVED_TO);
	EXPECT_STREQ(event->name, "file");

	EXPECT_EQ(close(ifd), 0);
	EXPECT_EQ(close(fd), 0);
}

struct race_args {
	pthread_barrier_t *barrier;
	int dfd;
	int fd;
	int id;
	int err;
	atomic_bool *replaced;
};

static void *race_same_tmpfile(void *data)
{
	struct race_args *args = data;
	char name[16];

	snprintf(name, sizeof(name), "name%d", args->id);
	pthread_barrier_wait(args->barrier);
	args->err = linkat_tmpfile(args->fd, args->dfd, name, 0) ? errno : 0;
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

		fd = openat_tmpfile(self->dfd, 0);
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

	pthread_barrier_wait(args->barrier);
	if (linkat_tmpfile(args->fd, args->dfd, "file", 0))
		args->err = errno;
	atomic_store(args->replaced, true);
	return NULL;
}

static void *race_read(void *data)
{
	struct race_args *args = data;
	bool done, seen_after = false;
	int fd;

	pthread_barrier_wait(args->barrier);
	do {
		/* The last open starts after the replacement is done. */
		done = atomic_load(args->replaced);
		fd = openat(args->dfd, "file", O_RDONLY);
		if (fd < 0) {
			args->err = errno;
			break;
		}
		/* Once the replacement was seen, the old file is gone for good. */
		if (has_tag(fd, TAG_AFTER))
			seen_after = true;
		else if (seen_after || !has_tag(fd, TAG_BEFORE))
			args->err = EIO;
		close(fd);
	} while (!done && !args->err);

	if (!args->err && !seen_after)
		args->err = EIO;
	return NULL;
}

/*
 * The name never goes away while the file behind it is replaced, and once
 * the replacement is visible the old file never comes back.
 */
TEST_F(rename_tmpfile, race_replace)
{
	struct race_args args[NR_THREADS];
	pthread_t threads[NR_THREADS];
	pthread_barrier_t barrier;
	atomic_bool replaced;
	int fd, i, ret, round;

	ASSERT_EQ(pthread_barrier_init(&barrier, NULL, NR_THREADS), 0);

	for (round = 0; round < NR_ROUNDS; round++) {
		fd = create_file_excl(self->dfd, "file");
		ASSERT_GE(fd, 0);
		ret = tag_file(fd, TAG_BEFORE);
		if (ret && errno == EOPNOTSUPP) {
			close(fd);
			SKIP(return, "user xattrs are not supported in %s",
			     base_dir);
		}
		ASSERT_EQ(ret, 0);
		ASSERT_EQ(close(fd), 0);

		/* One thread replaces the file, the others read it. */
		atomic_store(&replaced, false);
		for (i = 0; i < NR_THREADS; i++) {
			args[i] = (struct race_args) {
				.barrier = &barrier,
				.dfd = self->dfd,
				.fd = -1,
				.replaced = &replaced,
			};
			if (i == 0) {
				args[i].fd = openat_tmpfile(self->dfd, 0);
				ASSERT_GE(args[i].fd, 0);
				ASSERT_EQ(tag_file(args[i].fd, TAG_AFTER), 0);
			}
		}
		for (i = 0; i < NR_THREADS; i++)
			ASSERT_EQ(pthread_create(&threads[i], NULL,
						 i ? race_read : race_replace,
						 &args[i]), 0);
		for (i = 0; i < NR_THREADS; i++)
			ASSERT_EQ(pthread_join(threads[i], NULL), 0);
		for (i = 0; i < NR_THREADS; i++) {
			ASSERT_EQ(args[i].err, 0);
			if (args[i].fd >= 0)
				ASSERT_EQ(close(args[i].fd), 0);
		}
		ASSERT_EQ(unlinkat(self->dfd, "file", 0), 0);
	}
}

/*
 * Check once, before any test runs, that the kernel and the filesystem in
 * base_dir support what the tests need, and skip all of them if not.
 */
static void check_support(void)
{
	struct open_how how = { .flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC };
	const char *skip = NULL;
	char dir[PATH_MAX];
	int dfd = -1, fd = -1, err = 0;

	snprintf(dir, sizeof(dir), "%s/rename_tmpfile.XXXXXX", base_dir);
	if (!mkdtemp(dir))
		ksft_exit_fail_msg("checking for support in %s: %s\n",
				   base_dir, strerror(errno));

	dfd = sys_openat2(AT_FDCWD, dir, &how);
	if (dfd < 0) {
		err = errno;
		if (err == ENOSYS)
			skip = "openat2() is not supported";
		goto out;
	}

	how.flags |= O_EMPTYPATH;
	fd = sys_openat2(dfd, "", &how);
	if (fd < 0) {
		err = errno;
		if (err == EINVAL)
			skip = "O_EMPTYPATH is not supported";
		goto out;
	}
	close(fd);

	fd = openat_tmpfile(dfd, 0);
	if (fd < 0) {
		err = errno;
		if (err == EOPNOTSUPP)
			skip = "O_TMPFILE is not supported by the filesystem";
		goto out;
	}

	if (linkat_tmpfile(fd, dfd, "probe", 0)) {
		err = errno;
		if (err == EINVAL)
			skip = "renameat2() with AT_SOURCE_EMPTY_PATH is not supported";
	}

out:
	if (fd >= 0)
		close(fd);
	if (dfd >= 0)
		close(dfd);
	remove_tree(dir);
	if (skip)
		ksft_exit_skip("%s in %s\n", skip, base_dir);
	if (err)
		ksft_exit_fail_msg("checking for support in %s: %s\n",
				   base_dir, strerror(err));
}

int main(int argc, char **argv)
{
	base_dir = getenv("RENAME_TMPFILE_DIR");
	if (!base_dir)
		base_dir = "/dev/shm";

	check_support();

	return test_harness_run(argc, argv);
}
